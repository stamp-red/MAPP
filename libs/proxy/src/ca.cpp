#include "mapp/proxy/ca.hpp"

#include <openssl/bio.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <aclapi.h>
#include <dpapi.h>
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace mapp::proxy {
namespace {

using Clock = std::chrono::system_clock;
using TimePoint = Clock::time_point;
using Cert = std::unique_ptr<X509, decltype(&X509_free)>;
using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using Bio = std::unique_ptr<BIO, decltype(&BIO_free)>;
void free_sensitive_bio(BIO* bio) {
    if (!bio)
        return;
    BUF_MEM* content = nullptr;
    BIO_get_mem_ptr(bio, &content);
    if (content && content->data && content->length)
        OPENSSL_cleanse(content->data, content->length);
    BIO_free(bio);
}
using SensitiveBio = std::unique_ptr<BIO, decltype(&free_sensitive_bio)>;
using Extension = std::unique_ptr<X509_EXTENSION, decltype(&X509_EXTENSION_free)>;
using KeyContext = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;

constexpr auto ca_lifetime = std::chrono::hours{24 * 365};
constexpr auto backdate = std::chrono::minutes{5};
constexpr std::string_view state_name = "ca-state.bin";
constexpr std::string_view lock_name = "ca.lock";
constexpr std::string_view initialized_mark = "MAPP-CA-INITIALIZED-1\n";

struct Material {
    Cert cert{nullptr, X509_free};
    Key key{nullptr, EVP_PKEY_free};
};

struct CleanseOnExit {
    std::vector<unsigned char>& bytes;
    ~CleanseOnExit() {
        if (!bytes.empty())
            OPENSSL_cleanse(bytes.data(), bytes.size());
    }
};

[[noreturn]] void fail(const char* message) {
    throw std::runtime_error(message);
}

std::time_t as_time_t(TimePoint point) {
    const auto seconds = std::chrono::floor<std::chrono::seconds>(point);
    const auto count = seconds.time_since_epoch().count();
    if (!std::in_range<std::time_t>(count))
        fail("Certificate time is outside the supported range");
    return static_cast<std::time_t>(count);
}

bool certificate_valid_at(const X509* certificate, TimePoint when) noexcept {
    if (!certificate)
        return false;
    const auto seconds = std::chrono::floor<std::chrono::seconds>(when).time_since_epoch().count();
    if (!std::in_range<std::time_t>(seconds))
        return false;
    auto epoch = static_cast<std::time_t>(seconds);
    return X509_cmp_time(X509_get0_notBefore(certificate), &epoch) == -1 &&
           X509_cmp_time(X509_get0_notAfter(certificate), &epoch) == 1;
}

void set_validity(X509* certificate, TimePoint start, TimePoint end) {
    if (end <= start || !ASN1_TIME_set(X509_getm_notBefore(certificate), as_time_t(start)) ||
        !ASN1_TIME_set(X509_getm_notAfter(certificate), as_time_t(end)))
        fail("Could not set certificate validity");
}

Key generate_key() {
    KeyContext context{EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr), EVP_PKEY_CTX_free};
    if (!context || EVP_PKEY_keygen_init(context.get()) <= 0 ||
        EVP_PKEY_CTX_set_ec_paramgen_curve_nid(context.get(), NID_X9_62_prime256v1) <= 0)
        fail("Could not initialize certificate key generation");
    EVP_PKEY* raw = nullptr;
    if (EVP_PKEY_keygen(context.get(), &raw) <= 0 || !raw)
        fail("Could not generate certificate key");
    return Key{raw, EVP_PKEY_free};
}

void random_serial(X509* certificate) {
    std::array<unsigned char, 8> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1)
        fail("Could not generate certificate serial");
    bytes[0] &= 0x7f;
    std::uint64_t serial = 0;
    for (const auto byte : bytes)
        serial = (serial << 8) | byte;
    if (serial == 0)
        serial = 1;
    if (ASN1_INTEGER_set_uint64(X509_get_serialNumber(certificate), serial) != 1)
        fail("Could not set certificate serial");
}

void add_extension(X509* certificate, X509* issuer, int nid, const std::string& value) {
    X509V3_CTX context{};
    X509V3_set_ctx_nodb(&context);
    X509V3_set_ctx(&context, issuer, certificate, nullptr, nullptr, 0);
    Extension extension{
        X509V3_EXT_conf_nid(nullptr, &context, nid, const_cast<char*>(value.c_str())),
        X509_EXTENSION_free};
    if (!extension || X509_add_ext(certificate, extension.get(), -1) != 1)
        fail("Could not add certificate extension");
}

Cert new_certificate(const Key& key, TimePoint start, TimePoint end, std::string_view common_name) {
    Cert certificate{X509_new(), X509_free};
    if (!certificate || X509_set_version(certificate.get(), 2) != 1 ||
        X509_set_pubkey(certificate.get(), key.get()) != 1)
        fail("Could not initialize certificate");
    random_serial(certificate.get());
    set_validity(certificate.get(), start, end);
    X509_NAME* subject = X509_get_subject_name(certificate.get());
    if (!subject ||
        X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>(common_name.data()),
                                   static_cast<int>(common_name.size()), -1, 0) != 1)
        fail("Could not set certificate name");
    return certificate;
}

void validate_ca_time(TimePoint now) {
    if (now < (TimePoint::min)() + backdate || now > (TimePoint::max)() - ca_lifetime)
        fail("Certificate time is outside the supported range");
    (void)as_time_t(now - backdate);
    (void)as_time_t(now + ca_lifetime);
}

Material create_ca(TimePoint now) {
    validate_ca_time(now);
    Material material;
    material.key = generate_key();
    material.cert =
        new_certificate(material.key, now - backdate, now + ca_lifetime, "MAPP local proxy CA");
    if (X509_set_issuer_name(material.cert.get(), X509_get_subject_name(material.cert.get())) != 1)
        fail("Could not set CA issuer");
    add_extension(material.cert.get(), material.cert.get(), NID_basic_constraints,
                  "critical,CA:TRUE,pathlen:0");
    add_extension(material.cert.get(), material.cert.get(), NID_key_usage,
                  "critical,keyCertSign,cRLSign");
    add_extension(material.cert.get(), material.cert.get(), NID_subject_key_identifier, "hash");
    if (X509_sign(material.cert.get(), material.key.get(), EVP_sha256()) <= 0)
        fail("Could not sign local CA");
    return material;
}

std::string checked_hostname(std::string_view hostname, bool& is_ip) {
    if (hostname.empty() || hostname.size() > 253 || hostname.find('\0') != std::string_view::npos)
        fail("Invalid certificate hostname");
    std::string host{hostname};
    std::unique_ptr<ASN1_OCTET_STRING, decltype(&ASN1_OCTET_STRING_free)> ip{
        a2i_IPADDRESS(host.c_str()), ASN1_OCTET_STRING_free};
    is_ip = static_cast<bool>(ip);
    if (is_ip)
        return host;
    ERR_clear_error();
    if (host.find(':') != std::string::npos ||
        host.find_first_not_of("0123456789.") == std::string::npos)
        fail("Invalid certificate hostname");
    std::size_t begin = 0;
    while (begin < host.size()) {
        const auto end = host.find('.', begin);
        const auto size = (end == std::string::npos ? host.size() : end) - begin;
        if (size == 0 || size > 63)
            fail("Invalid certificate hostname");
        for (std::size_t index = begin; index < begin + size; ++index) {
            const auto c = static_cast<unsigned char>(host[index]);
            const bool alpha = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
            const bool digit = c >= '0' && c <= '9';
            if (!alpha && !digit && !(c == '-' && index > begin && index + 1 < begin + size))
                fail("Invalid certificate hostname");
        }
        if (end == std::string::npos)
            break;
        begin = end + 1;
    }
    if (host.back() == '.')
        fail("Invalid certificate hostname");
    return host;
}

Material create_leaf(const Material& ca, std::string_view hostname, TimePoint now,
                     std::chrono::seconds lifetime) {
    if (!certificate_valid_at(ca.cert.get(), now) || lifetime <= std::chrono::seconds{0} ||
        lifetime > std::chrono::hours{24 * 30})
        fail("Local CA is expired or leaf validity is invalid");
    if (now < (TimePoint::min)() + backdate || now > (TimePoint::max)() - lifetime)
        fail("Certificate time is outside the supported range");
    const auto end = now + lifetime;
    auto end_epoch = as_time_t(end);
    if (X509_cmp_time(X509_get0_notAfter(ca.cert.get()), &end_epoch) <= 0)
        fail("Leaf validity exceeds local CA validity");
    bool is_ip = false;
    const auto host = checked_hostname(hostname, is_ip);
    Material leaf;
    leaf.key = generate_key();
    // OpenSSL limits commonName to 64 bytes; DNS SANs support longer names.
    // Keep the complete identity in SAN rather than truncating the hostname.
    const std::string_view common_name =
        host.size() <= 64 ? std::string_view{host} : "MAPP local proxy server";
    leaf.cert = new_certificate(leaf.key, now - backdate, end, common_name);
    if (X509_set_issuer_name(leaf.cert.get(), X509_get_subject_name(ca.cert.get())) != 1)
        fail("Could not set leaf issuer");
    add_extension(leaf.cert.get(), ca.cert.get(), NID_basic_constraints, "critical,CA:FALSE");
    add_extension(leaf.cert.get(), ca.cert.get(), NID_key_usage, "critical,digitalSignature");
    add_extension(leaf.cert.get(), ca.cert.get(), NID_ext_key_usage, "serverAuth");
    add_extension(leaf.cert.get(), ca.cert.get(), NID_subject_alt_name,
                  std::string(is_ip ? "IP:" : "DNS:") + host);
    add_extension(leaf.cert.get(), ca.cert.get(), NID_subject_key_identifier, "hash");
    add_extension(leaf.cert.get(), ca.cert.get(), NID_authority_key_identifier, "keyid:always");
    if (X509_sign(leaf.cert.get(), ca.key.get(), EVP_sha256()) <= 0)
        fail("Could not sign server certificate");
    return leaf;
}

std::string pem_certificate(const X509* certificate) {
    Bio buffer{BIO_new(BIO_s_mem()), BIO_free};
    if (!buffer || PEM_write_bio_X509(buffer.get(), const_cast<X509*>(certificate)) != 1)
        fail("Could not encode public certificate");
    BUF_MEM* content = nullptr;
    BIO_get_mem_ptr(buffer.get(), &content);
    if (!content)
        fail("Could not read public certificate");
    return {content->data, content->length};
}

std::string fingerprint(const X509* certificate) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int length = 0;
    if (X509_digest(certificate, EVP_sha256(), digest.data(), &length) != 1 || length != 32)
        fail("Could not fingerprint public certificate");
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(length * 2);
    for (unsigned int index = 0; index < length; ++index) {
        result.push_back(hex[digest[index] >> 4]);
        result.push_back(hex[digest[index] & 0x0f]);
    }
    return result;
}

std::vector<unsigned char> serialize(const Material& material) {
    SensitiveBio buffer{BIO_new(BIO_s_mem()), free_sensitive_bio};
    if (!buffer || PEM_write_bio_X509(buffer.get(), material.cert.get()) != 1 ||
        PEM_write_bio_PrivateKey(buffer.get(), material.key.get(), nullptr, nullptr, 0, nullptr,
                                 nullptr) != 1)
        fail("Could not serialize local CA state");
    BUF_MEM* content = nullptr;
    BIO_get_mem_ptr(buffer.get(), &content);
    if (!content)
        fail("Could not serialize local CA state");
    std::vector<unsigned char> result{
        reinterpret_cast<unsigned char*>(content->data),
        reinterpret_cast<unsigned char*>(content->data + content->length)};
    return result;
}

Material parse(std::vector<unsigned char>& data) {
    CleanseOnExit cleanup{data};
    if (data.empty() || data.size() > 64 * 1024)
        fail("Invalid local CA state");
    Bio buffer{BIO_new_mem_buf(data.data(), static_cast<int>(data.size())), BIO_free};
    Material material;
    if (buffer) {
        material.cert.reset(PEM_read_bio_X509(buffer.get(), nullptr, nullptr, nullptr));
        material.key.reset(PEM_read_bio_PrivateKey(buffer.get(), nullptr, nullptr, nullptr));
    }
    if (!material.cert || !material.key ||
        X509_check_private_key(material.cert.get(), material.key.get()) != 1 ||
        X509_verify(material.cert.get(), material.key.get()) != 1)
        fail("Invalid local CA state");
    std::unique_ptr<BASIC_CONSTRAINTS, decltype(&BASIC_CONSTRAINTS_free)> constraints{
        static_cast<BASIC_CONSTRAINTS*>(
            X509_get_ext_d2i(material.cert.get(), NID_basic_constraints, nullptr, nullptr)),
        BASIC_CONSTRAINTS_free};
    if (!constraints || constraints->ca == 0)
        fail("Invalid local CA state");
    return material;
}

std::string random_suffix() {
    std::array<unsigned char, 8> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1)
        fail("Could not prepare local CA state");
    constexpr char hex[] = "0123456789abcdef";
    std::string value;
    for (const auto byte : bytes) {
        value.push_back(hex[byte >> 4]);
        value.push_back(hex[byte & 0x0f]);
    }
    return value;
}

void check_path_syntax(const std::filesystem::path& path) {
    if (!path.is_absolute())
        fail("Local CA directory must be absolute");
#ifdef _WIN32
    const auto root_name = path.root_name().native();
    if (root_name.size() < 2 || root_name[1] != L':' ||
        (root_name[0] < L'A' || root_name[0] > L'Z') &&
            (root_name[0] < L'a' || root_name[0] > L'z'))
        fail("Local CA directory must use a local drive");
#endif
    for (const auto& part : path) {
        if (part == "." || part == "..")
            fail("Local CA directory contains traversal");
    }
}

#ifdef _WIN32
struct LocalBlobOnExit {
    DATA_BLOB& value;
    bool secret;
    ~LocalBlobOnExit() {
        if (value.pbData) {
            if (secret)
                SecureZeroMemory(value.pbData, value.cbData);
            LocalFree(value.pbData);
        }
    }
};

void restrict_acl(const std::filesystem::path& path, bool directory) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        fail("Could not secure local CA storage");
    DWORD length = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &length);
    if (length == 0) {
        CloseHandle(token);
        fail("Could not secure local CA storage");
    }
    std::vector<unsigned char> information(length);
    const bool got_user =
        GetTokenInformation(token, TokenUser, information.data(), length, &length) != 0;
    CloseHandle(token);
    if (!got_user)
        fail("Could not secure local CA storage");
    auto* user = reinterpret_cast<TOKEN_USER*>(information.data());
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = GENERIC_ALL;
    entry.grfAccessMode = SET_ACCESS;
    entry.grfInheritance = directory ? SUB_CONTAINERS_AND_OBJECTS_INHERIT : NO_INHERITANCE;
    entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    entry.Trustee.TrusteeType = TRUSTEE_IS_USER;
    entry.Trustee.ptstrName = reinterpret_cast<LPWSTR>(user->User.Sid);
    PACL acl = nullptr;
    const auto built = SetEntriesInAclW(1, &entry, nullptr, &acl);
    if (built != ERROR_SUCCESS || !acl)
        fail("Could not secure local CA storage");
    const auto applied =
        SetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                              nullptr, nullptr, acl, nullptr);
    LocalFree(acl);
    if (applied != ERROR_SUCCESS)
        fail("Could not secure local CA storage");
}

void check_path_components(const std::filesystem::path& path) {
    check_path_syntax(path);
    auto prefix = path.root_path();
    for (const auto& part : path.relative_path()) {
        prefix /= part;
        const auto attributes = GetFileAttributesW(prefix.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const auto error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
                continue;
            fail("Could not inspect local CA directory path");
        }
        if (attributes & FILE_ATTRIBUTE_REPARSE_POINT)
            fail("Local CA directory uses a reparse point");
    }
}

void check_directory(const std::filesystem::path& path) {
    check_path_components(path);
    std::error_code error;
    std::filesystem::create_directories(path, error);
    if (error)
        fail("Could not create local CA directory");
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        fail("Unsafe local CA directory");
    restrict_acl(path, true);
    check_path_components(path);
}

HANDLE acquire_lock(const std::filesystem::path& dir, bool& created) {
    const auto path = dir / std::string(lock_name);
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES &&
        ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) || (attributes & FILE_ATTRIBUTE_DIRECTORY)))
        fail("Unsafe local CA lock file");
    HANDLE handle =
        CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    created = handle != INVALID_HANDLE_VALUE;
    if (!created && GetLastError() == ERROR_FILE_EXISTS)
        handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                             nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        fail("Local CA store is in use or unavailable");
    FILE_ATTRIBUTE_TAG_INFO tag{};
    if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag, sizeof(tag)) ||
        (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        (tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        CloseHandle(handle);
        fail("Unsafe local CA lock file");
    }
    try {
        restrict_acl(path, false);
    } catch (...) {
        CloseHandle(handle);
        throw;
    }
    OVERLAPPED overlap{};
    if (!LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0,
                    &overlap)) {
        CloseHandle(handle);
        fail("Local CA store is in use or unavailable");
    }
    return handle;
}

bool lock_initialized(HANDLE handle) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(handle, &size))
        fail("Could not inspect local CA initialization");
    if (size.QuadPart == 0)
        return false;
    if (size.QuadPart != static_cast<LONGLONG>(initialized_mark.size()))
        fail("Invalid local CA initialization marker");
    LARGE_INTEGER beginning{};
    if (!SetFilePointerEx(handle, beginning, nullptr, FILE_BEGIN))
        fail("Could not inspect local CA initialization");
    std::array<char, initialized_mark.size()> bytes{};
    DWORD count = 0;
    if (!ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ||
        count != bytes.size() || std::string_view(bytes.data(), bytes.size()) != initialized_mark)
        fail("Invalid local CA initialization marker");
    return true;
}

void mark_initialized(HANDLE handle) {
    LARGE_INTEGER beginning{};
    if (!SetFilePointerEx(handle, beginning, nullptr, FILE_BEGIN))
        fail("Could not persist local CA initialization");
    DWORD count = 0;
    if (!WriteFile(handle, initialized_mark.data(), static_cast<DWORD>(initialized_mark.size()),
                   &count, nullptr) ||
        count != initialized_mark.size() || !SetEndOfFile(handle) || !FlushFileBuffers(handle))
        fail("Could not persist local CA initialization");
}

std::vector<unsigned char> protect(std::vector<unsigned char>& plain) {
    if (plain.size() > (std::numeric_limits<DWORD>::max)())
        fail("Local CA state is too large");
    DATA_BLOB input{static_cast<DWORD>(plain.size()), plain.data()};
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"MAPP local CA", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output))
        fail("Could not protect local CA state");
    LocalBlobOnExit cleanup{output, false};
    std::vector<unsigned char> result{output.pbData, output.pbData + output.cbData};
    OPENSSL_cleanse(plain.data(), plain.size());
    return result;
}

std::vector<unsigned char> unprotect(std::vector<unsigned char>& protected_data) {
    if (protected_data.size() > (std::numeric_limits<DWORD>::max)())
        fail("Invalid local CA state");
    DATA_BLOB input{static_cast<DWORD>(protected_data.size()), protected_data.data()};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                            &output))
        fail("Could not open protected local CA state");
    LocalBlobOnExit cleanup{output, true};
    std::vector<unsigned char> result{output.pbData, output.pbData + output.cbData};
    return result;
}

std::vector<unsigned char> read_state(const std::filesystem::path& path) {
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || attributes & FILE_ATTRIBUTE_REPARSE_POINT ||
        attributes & FILE_ATTRIBUTE_DIRECTORY)
        fail("Unsafe local CA state file");
    restrict_acl(path, false);
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream || stream.tellg() <= 0 || stream.tellg() > 64 * 1024)
        fail("Invalid local CA state");
    std::vector<unsigned char> bytes(static_cast<std::size_t>(stream.tellg()));
    stream.seekg(0);
    if (!stream.read(reinterpret_cast<char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size())))
        fail("Could not read local CA state");
    return unprotect(bytes);
}

void write_state(const std::filesystem::path& dir, std::vector<unsigned char>& data) {
    CleanseOnExit cleanup{data};
    auto protected_data = protect(data);
    const auto destination = dir / std::string(state_name);
    const auto temporary = dir / (std::string(state_name) + ".tmp." + random_suffix());
    HANDLE handle = CreateFileW(temporary.c_str(), GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        fail("Could not create protected local CA state");
    try {
        restrict_acl(temporary, false);
    } catch (...) {
        CloseHandle(handle);
        DeleteFileW(temporary.c_str());
        throw;
    }
    DWORD written = 0;
    const bool wrote = WriteFile(handle, protected_data.data(),
                                 static_cast<DWORD>(protected_data.size()), &written, nullptr) &&
                       written == protected_data.size();
    const bool synced = wrote && FlushFileBuffers(handle);
    const bool closed = CloseHandle(handle) != 0;
    if (!synced || !closed ||
        !MoveFileExW(temporary.c_str(), destination.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        fail("Could not persist protected local CA state");
    }
}
#else
void check_path_components(const std::filesystem::path& path) {
    check_path_syntax(path);
    auto prefix = path.root_path();
    for (const auto& part : path.relative_path()) {
        prefix /= part;
        std::error_code error;
        const auto status = std::filesystem::symlink_status(prefix, error);
        if (error == std::errc::no_such_file_or_directory)
            continue;
        if (error)
            fail("Could not inspect local CA directory path");
        if (std::filesystem::is_symlink(status))
            fail("Local CA directory uses a symlink");
    }
}

void check_directory(const std::filesystem::path& path) {
    check_path_components(path);
    std::error_code error;
    const bool created = std::filesystem::create_directories(path, error);
    if (error)
        fail("Could not create local CA directory");
    if (created && chmod(path.c_str(), 0700) != 0)
        fail("Could not secure local CA directory");
    struct stat info{};
    if (lstat(path.c_str(), &info) != 0 || !S_ISDIR(info.st_mode) || info.st_uid != geteuid() ||
        (info.st_mode & 077) != 0)
        fail("Unsafe local CA directory");
    check_path_components(path);
}

int acquire_lock(const std::filesystem::path& dir, bool& created) {
    const auto path = dir / std::string(lock_name);
    int descriptor = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    created = descriptor >= 0;
    if (!created && errno == EEXIST)
        descriptor = open(path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    if (descriptor < 0)
        fail("Local CA store is in use or unavailable");
    struct stat info{};
    if (fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode) || info.st_uid != geteuid() ||
        (info.st_mode & 077) != 0 || flock(descriptor, LOCK_EX | LOCK_NB) != 0) {
        close(descriptor);
        fail("Unsafe or busy local CA lock file");
    }
    return descriptor;
}

bool lock_initialized(int descriptor) {
    struct stat info{};
    if (fstat(descriptor, &info) != 0)
        fail("Could not inspect local CA initialization");
    if (info.st_size == 0)
        return false;
    if (info.st_size != static_cast<off_t>(initialized_mark.size()))
        fail("Invalid local CA initialization marker");
    std::array<char, initialized_mark.size()> bytes{};
    if (pread(descriptor, bytes.data(), bytes.size(), 0) != static_cast<ssize_t>(bytes.size()) ||
        std::string_view(bytes.data(), bytes.size()) != initialized_mark)
        fail("Invalid local CA initialization marker");
    return true;
}

void mark_initialized(int descriptor) {
    if (pwrite(descriptor, initialized_mark.data(), initialized_mark.size(), 0) !=
            static_cast<ssize_t>(initialized_mark.size()) ||
        ftruncate(descriptor, static_cast<off_t>(initialized_mark.size())) != 0 ||
        fsync(descriptor) != 0)
        fail("Could not persist local CA initialization");
}

std::vector<unsigned char> read_state(const std::filesystem::path& path) {
    const int descriptor = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (descriptor < 0)
        fail("Could not open local CA state");
    struct stat info{};
    if (fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode) || info.st_uid != geteuid() ||
        (info.st_mode & 077) != 0 || info.st_size <= 0 || info.st_size > 64 * 1024) {
        close(descriptor);
        fail("Unsafe local CA state file");
    }
    std::vector<unsigned char> bytes(static_cast<std::size_t>(info.st_size));
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto count = read(descriptor, bytes.data() + offset, bytes.size() - offset);
        if (count <= 0) {
            close(descriptor);
            fail("Could not read local CA state");
        }
        offset += static_cast<std::size_t>(count);
    }
    close(descriptor);
    return bytes;
}

void write_state(const std::filesystem::path& dir, std::vector<unsigned char>& bytes) {
    CleanseOnExit cleanup{bytes};
    const auto destination = dir / std::string(state_name);
    const auto temporary = dir / (std::string(state_name) + ".tmp." + random_suffix());
    const int descriptor =
        open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (descriptor < 0)
        fail("Could not create local CA state");
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto count = write(descriptor, bytes.data() + offset, bytes.size() - offset);
        if (count <= 0) {
            close(descriptor);
            unlink(temporary.c_str());
            fail("Could not write local CA state");
        }
        offset += static_cast<std::size_t>(count);
    }
    const bool synced = fsync(descriptor) == 0;
    const bool closed = close(descriptor) == 0;
    if (!synced || !closed || rename(temporary.c_str(), destination.c_str()) != 0) {
        unlink(temporary.c_str());
        fail("Could not persist local CA state");
    }
    const int directory_descriptor = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory_descriptor < 0)
        fail("Could not sync local CA directory");
    const bool directory_synced = fsync(directory_descriptor) == 0;
    const bool directory_closed = close(directory_descriptor) == 0;
    if (!directory_synced || !directory_closed)
        fail("Could not sync local CA directory");
}
#endif

} // namespace

struct ServerCertificate::Impl {
    Material material;
};

struct LocalCa::ListenerUseState {
    std::mutex mutex;
    std::size_t count = 0;
};

struct LocalCa::Impl {
    std::filesystem::path directory;
    Material material;
    mutable std::mutex mutex;
    std::shared_ptr<ListenerUseState> listener_use = std::make_shared<ListenerUseState>();
    bool faulted = false;
#ifdef _WIN32
    HANDLE lock_handle = INVALID_HANDLE_VALUE;
#else
    int lock_descriptor = -1;
#endif
    ~Impl() {
#ifdef _WIN32
        if (lock_handle != INVALID_HANDLE_VALUE)
            CloseHandle(lock_handle);
#else
        if (lock_descriptor >= 0)
            close(lock_descriptor);
#endif
    }
};

ServerCertificate::ServerCertificate(std::unique_ptr<Impl> impl) noexcept
    : impl_(std::move(impl)) {}
ServerCertificate::ServerCertificate(ServerCertificate&&) noexcept = default;
ServerCertificate& ServerCertificate::operator=(ServerCertificate&&) noexcept = default;
ServerCertificate::~ServerCertificate() = default;

std::string ServerCertificate::public_certificate_pem() const {
    return pem_certificate(impl_->material.cert.get());
}

bool ServerCertificate::valid_at(TimePoint when) const noexcept {
    return impl_ && certificate_valid_at(impl_->material.cert.get(), when);
}

bool ServerCertificate::install_into(SSL_CTX* context, TimePoint when) const noexcept {
    return context && impl_ && valid_at(when) &&
           SSL_CTX_use_certificate(context, impl_->material.cert.get()) == 1 &&
           SSL_CTX_use_PrivateKey(context, impl_->material.key.get()) == 1 &&
           SSL_CTX_check_private_key(context) == 1;
}

LocalCa::LocalCa(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
LocalCa::LocalCa(LocalCa&&) noexcept = default;
LocalCa& LocalCa::operator=(LocalCa&&) noexcept = default;
LocalCa::~LocalCa() = default;

LocalCa::ListenerLease::ListenerLease(std::shared_ptr<ListenerUseState> state) noexcept
    : state_(std::move(state)) {}

LocalCa::ListenerLease::~ListenerLease() {
    if (!state_)
        return;
    std::lock_guard guard{state_->mutex};
    --state_->count;
}

LocalCa LocalCa::open_or_create(const std::filesystem::path& store_dir, TimePoint now) {
    if (store_dir.empty())
        fail("Local CA directory is required");
    validate_ca_time(now); // Reject invalid input before creating the lock file.
    check_directory(store_dir);
    auto impl = std::make_unique<Impl>();
    impl->directory = store_dir;
    bool created_lock = false;
#ifdef _WIN32
    impl->lock_handle = acquire_lock(store_dir, created_lock);
    const bool initialized = lock_initialized(impl->lock_handle);
#else
    impl->lock_descriptor = acquire_lock(store_dir, created_lock);
    const bool initialized = lock_initialized(impl->lock_descriptor);
#endif
    const auto file = store_dir / std::string(state_name);
    std::error_code error;
    const auto status = std::filesystem::symlink_status(file, error);
    if (error && error != std::errc::no_such_file_or_directory)
        fail("Could not inspect local CA state");
    if (!error && status.type() != std::filesystem::file_type::not_found) {
        if (!std::filesystem::is_regular_file(status))
            fail("Unsafe local CA state file");
        if (created_lock)
            fail("Local CA lock is missing for existing state; restore installation storage");
        auto bytes = read_state(file);
        impl->material = parse(bytes);
        if (!initialized) {
#ifdef _WIN32
            mark_initialized(impl->lock_handle);
#else
            mark_initialized(impl->lock_descriptor);
#endif
        }
    } else {
        if (initialized || !created_lock)
            fail("Local CA state is missing after initialization; restore installation storage");
        impl->material = create_ca(now);
        auto bytes = serialize(impl->material);
        // Record intent durably before writing the private key. A crash after
        // this point requires explicit recovery rather than minting a new
        // trust anchor on the next open.
#ifdef _WIN32
        mark_initialized(impl->lock_handle);
#else
        mark_initialized(impl->lock_descriptor);
#endif
        write_state(store_dir, bytes);
    }
    return LocalCa{std::move(impl)};
}

std::string LocalCa::public_certificate_pem() const {
    std::lock_guard guard{impl_->mutex};
    if (impl_->faulted)
        fail("Local CA state requires recovery");
    return pem_certificate(impl_->material.cert.get());
}

std::string LocalCa::public_fingerprint_sha256() const {
    std::lock_guard guard{impl_->mutex};
    if (impl_->faulted)
        fail("Local CA state requires recovery");
    return fingerprint(impl_->material.cert.get());
}

bool LocalCa::valid_at(TimePoint when) const noexcept {
    if (!impl_)
        return false;
    try {
        std::lock_guard guard{impl_->mutex};
        return !impl_->faulted && certificate_valid_at(impl_->material.cert.get(), when);
    } catch (...) {
        return false;
    }
}

LocalCa::ListenerLease LocalCa::acquire_listener_lease() const {
    if (!impl_)
        fail("Local CA is unavailable");
    std::lock_guard guard{impl_->mutex};
    if (impl_->faulted || !certificate_valid_at(impl_->material.cert.get(), Clock::now()))
        fail("Local CA is unavailable for TLS");
    std::lock_guard use_guard{impl_->listener_use->mutex};
    ++impl_->listener_use->count;
    return ListenerLease{impl_->listener_use};
}

void LocalCa::rotate(TimePoint now) {
    std::lock_guard guard{impl_->mutex};
    if (impl_->faulted)
        fail("Local CA state requires recovery");
    {
        std::lock_guard use_guard{impl_->listener_use->mutex};
        if (impl_->listener_use->count != 0)
            fail("Stop active listeners before rotating the local CA");
    }
    auto replacement = create_ca(now);
    auto bytes = serialize(replacement);
    try {
        write_state(impl_->directory, bytes);
    } catch (...) {
        // Once persistence starts, a late directory-sync error leaves the
        // on-disk identity ambiguous. Never issue with the old in-memory CA.
        impl_->faulted = true;
        throw;
    }
    impl_->material = std::move(replacement);
}

ServerCertificate LocalCa::issue_server_certificate(std::string_view hostname, TimePoint now,
                                                    std::chrono::seconds lifetime) const {
    std::lock_guard guard{impl_->mutex};
    if (impl_->faulted)
        fail("Local CA state requires recovery");
    auto impl = std::make_unique<ServerCertificate::Impl>();
    impl->material = create_leaf(impl_->material, hostname, now, lifetime);
    return ServerCertificate{std::move(impl)};
}

} // namespace mapp::proxy
