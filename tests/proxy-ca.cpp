#include "mapp/proxy/ca.hpp"

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>

#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <aclapi.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

using mapp::proxy::LocalCa;
using TimePoint = std::chrono::system_clock::time_point;
using namespace std::chrono_literals;

const TimePoint issued_at{std::chrono::seconds{1800000000}};

void require(bool value, std::string_view case_name) {
    if (!value)
        throw std::runtime_error("proxy CA test: " + std::string(case_name));
}

template <class Function> void rejects(Function&& operation, std::string_view case_name) {
    try {
        operation();
    } catch (const std::runtime_error& error) {
        require(std::strlen(error.what()) != 0, "failure needs a nonempty diagnostic");
        require(std::string_view(error.what()).find("PRIVATE KEY") == std::string_view::npos,
                "failure diagnostic must not contain private key material");
        return;
    }
    require(false, case_name);
}

struct TempStore {
    std::filesystem::path path;

    TempStore() {
        // macOS exposes its temporary root through /var -> /private/var.
        // Resolve only the test root; the product must still reject symlinks.
        const auto temporary_root =
            std::filesystem::canonical(std::filesystem::temp_directory_path());
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        for (int attempt = 0; attempt < 100; ++attempt) {
            path = temporary_root /
                   ("mapp-ca-test-" + std::to_string(nonce) + "-" + std::to_string(attempt));
            std::error_code error;
            if (std::filesystem::create_directory(path, error)) {
#ifndef _WIN32
                std::filesystem::permissions(path, std::filesystem::perms::owner_all,
                                             std::filesystem::perm_options::replace);
#endif
                return;
            }
            if (error)
                throw std::runtime_error("proxy CA test: cannot create temporary store");
        }
        throw std::runtime_error("proxy CA test: cannot reserve temporary store");
    }

    ~TempStore() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }

    TempStore(const TempStore&) = delete;
    TempStore& operator=(const TempStore&) = delete;
};

using Bio = std::unique_ptr<BIO, decltype(&BIO_free)>;
using Certificate = std::unique_ptr<X509, decltype(&X509_free)>;
using CertStore = std::unique_ptr<X509_STORE, decltype(&X509_STORE_free)>;
using CertStoreContext = std::unique_ptr<X509_STORE_CTX, decltype(&X509_STORE_CTX_free)>;
using TlsContext = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;

Certificate parse_certificate(const std::string& pem) {
    require(pem.find("-----BEGIN CERTIFICATE-----") != std::string::npos,
            "public export is a PEM certificate");
    require(pem.find("PRIVATE KEY") == std::string::npos,
            "public certificate export has no private key block");
    Bio input(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())), BIO_free);
    require(static_cast<bool>(input), "create PEM input");
    Certificate result(PEM_read_bio_X509(input.get(), nullptr, nullptr, nullptr), X509_free);
    require(static_cast<bool>(result), "parse public PEM certificate");
    return result;
}

std::string public_sha256(X509* certificate) {
    unsigned char digest[EVP_MAX_MD_SIZE]{};
    unsigned int length = 0;
    require(X509_digest(certificate, EVP_sha256(), digest, &length) == 1 && length == 32,
            "digest exported public certificate");
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(length * 2);
    for (unsigned int index = 0; index < length; ++index) {
        result.push_back(hex[digest[index] >> 4]);
        result.push_back(hex[digest[index] & 0x0f]);
    }
    return result;
}

bool verifies_at(X509* leaf, X509* root, std::string_view hostname, bool is_ip, TimePoint when) {
    CertStore trust(X509_STORE_new(), X509_STORE_free);
    CertStoreContext check(X509_STORE_CTX_new(), X509_STORE_CTX_free);
    require(static_cast<bool>(trust) && static_cast<bool>(check), "create isolated trust store");
    require(X509_STORE_add_cert(trust.get(), root) == 1, "load only exported CA certificate");
    require(X509_STORE_CTX_init(check.get(), trust.get(), leaf, nullptr) == 1,
            "initialize certificate verification");
    X509_STORE_CTX_set_time(check.get(), 0, std::chrono::system_clock::to_time_t(when));
    auto* parameter = X509_STORE_CTX_get0_param(check.get());
    const std::string name(hostname);
    if (is_ip)
        require(X509_VERIFY_PARAM_set1_ip_asc(parameter, name.c_str()) == 1,
                "set expected IP identity");
    else
        require(X509_VERIFY_PARAM_set1_host(parameter, name.c_str(), name.size()) == 1,
                "set expected DNS identity");
    return X509_verify_cert(check.get()) == 1;
}

bool has_dns_san(X509* certificate, std::string_view expected) {
    auto* names = static_cast<GENERAL_NAMES*>(
        X509_get_ext_d2i(certificate, NID_subject_alt_name, nullptr, nullptr));
    require(names != nullptr, "leaf has subjectAltName extension");
    bool found = false;
    for (int index = 0; index < sk_GENERAL_NAME_num(names); ++index) {
        const auto* name = sk_GENERAL_NAME_value(names, index);
        if (name->type != GEN_DNS)
            continue;
        const auto* value = ASN1_STRING_get0_data(name->d.dNSName);
        const auto length = ASN1_STRING_length(name->d.dNSName);
        found |= length == static_cast<int>(expected.size()) &&
                 std::memcmp(value, expected.data(), expected.size()) == 0;
    }
    GENERAL_NAMES_free(names);
    return found;
}

bool has_loopback_ip_san(X509* certificate) {
    auto* names = static_cast<GENERAL_NAMES*>(
        X509_get_ext_d2i(certificate, NID_subject_alt_name, nullptr, nullptr));
    require(names != nullptr, "IP leaf has subjectAltName extension");
    constexpr unsigned char expected[4] = {127, 0, 0, 1};
    bool found = false;
    for (int index = 0; index < sk_GENERAL_NAME_num(names); ++index) {
        const auto* name = sk_GENERAL_NAME_value(names, index);
        if (name->type != GEN_IPADD)
            continue;
        const auto* value = ASN1_STRING_get0_data(name->d.iPAddress);
        found |= ASN1_STRING_length(name->d.iPAddress) == 4 &&
                 std::memcmp(value, expected, sizeof(expected)) == 0;
    }
    GENERAL_NAMES_free(names);
    return found;
}

std::filesystem::path state_file(const TempStore& store) {
    const auto state = store.path / "ca-state.bin";
    require(std::filesystem::is_regular_file(state), "persisted state file exists");
    return state;
}

#ifdef _WIN32
void require_current_user_acl(const std::filesystem::path& path) {
    HANDLE raw_token = nullptr;
    require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_token) != 0,
            "read current user token");
    std::unique_ptr<void, decltype(&CloseHandle)> token(raw_token, CloseHandle);
    DWORD length = 0;
    (void)GetTokenInformation(raw_token, TokenUser, nullptr, 0, &length);
    require(length >= sizeof(TOKEN_USER), "size current user SID");
    std::vector<unsigned char> token_bytes(length);
    require(GetTokenInformation(raw_token, TokenUser, token_bytes.data(), length, &length) != 0,
            "load current user SID");
    const auto* user = reinterpret_cast<const TOKEN_USER*>(token_bytes.data());

    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR raw_descriptor = nullptr;
    require(GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                                  nullptr, &dacl, nullptr, &raw_descriptor) == ERROR_SUCCESS,
            "read CA store ACL");
    std::unique_ptr<void, decltype(&LocalFree)> descriptor(raw_descriptor, LocalFree);
    require(dacl != nullptr && dacl->AceCount > 0, "CA store has a nonempty DACL");
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    require(GetSecurityDescriptorControl(raw_descriptor, &control, &revision) != 0 &&
                (control & SE_DACL_PROTECTED) != 0,
            "CA store DACL does not inherit broader permissions");
    bool user_can_read = false;
    for (DWORD index = 0; index < dacl->AceCount; ++index) {
        void* entry = nullptr;
        require(GetAce(dacl, index, &entry) != 0, "read CA store ACL entry");
        const auto* header = static_cast<const ACE_HEADER*>(entry);
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE)
            continue;
        const auto* allowed = static_cast<const ACCESS_ALLOWED_ACE*>(entry);
        auto* allowed_sid = static_cast<PSID>(const_cast<DWORD*>(&allowed->SidStart));
        require(EqualSid(user->User.Sid, allowed_sid) != 0,
                "CA store grants access only to the current user");
        user_can_read |= (allowed->Mask & (FILE_READ_DATA | GENERIC_READ | GENERIC_ALL)) != 0;
    }
    require(user_can_read, "current user can read own CA store");
}

void require_protected_dpapi_blob(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    require(static_cast<bool>(input), "read DPAPI test state");
    const std::string bytes(std::istreambuf_iterator<char>{input},
                            std::istreambuf_iterator<char>{});
    require(!bytes.empty() && bytes.find("-----BEGIN") == std::string::npos &&
                bytes.find("PRIVATE KEY") == std::string::npos,
            "persisted DPAPI blob is not PEM private key material");
    Bio raw(BIO_new_mem_buf(bytes.data(), static_cast<int>(bytes.size())), BIO_free);
    require(static_cast<bool>(raw), "create DPAPI blob probe");
    EVP_PKEY* decoded = PEM_read_bio_PrivateKey(raw.get(), nullptr, nullptr, nullptr);
    if (decoded != nullptr)
        EVP_PKEY_free(decoded);
    ERR_clear_error();
    require(decoded == nullptr, "DPAPI blob cannot be decoded as a PEM private key");
}
#endif

void public_identity_and_hostname_verification() {
    TempStore first_store;
    TempStore second_store;
    auto first = LocalCa::open_or_create(first_store.path, issued_at);
    auto second = LocalCa::open_or_create(second_store.path, issued_at);
    const auto root_pem = first.public_certificate_pem();
    const auto fingerprint = first.public_fingerprint_sha256();
    require(!fingerprint.empty() && fingerprint.find("PRIVATE KEY") == std::string::npos,
            "fingerprint is public metadata only");
    require(root_pem != second.public_certificate_pem() &&
                fingerprint != second.public_fingerprint_sha256(),
            "distinct installation stores have distinct CA identities");
    auto root = parse_certificate(root_pem);
    require(fingerprint == public_sha256(root.get()),
            "published fingerprint matches exported public CA certificate");
    require(X509_check_ca(root.get()) > 0, "root has CA basic constraints");
    require(first.valid_at(issued_at + 1h), "new CA is valid");
    require(!first.valid_at(issued_at + 366 * 24h), "CA expires");

    auto dns_identity = first.issue_server_certificate("localhost", issued_at);
    const auto dns_pem = dns_identity.public_certificate_pem();
    auto dns = parse_certificate(dns_pem);
    require(X509_check_ca(dns.get()) == 0, "leaf cannot act as a CA");
    require(has_dns_san(dns.get(), "localhost"), "DNS hostname is in SAN");
    require(verifies_at(dns.get(), root.get(), "localhost", false, issued_at + 1h),
            "trusted leaf passes chain and DNS hostname verification");
    require(!verifies_at(dns.get(), root.get(), "wrong.invalid", false, issued_at + 1h),
            "wrong DNS hostname fails even with trusted CA");
    for (const auto& hostname : {std::string(62, 'a') + ".b", std::string(63, 'a') + ".b",
                                 std::string(63, 'a') + "." + std::string(63, 'b') + "." +
                                     std::string(63, 'c') + "." + std::string(61, 'd')}) {
        auto identity = first.issue_server_certificate(hostname, issued_at);
        auto certificate = parse_certificate(identity.public_certificate_pem());
        require(has_dns_san(certificate.get(), hostname),
                "full DNS hostname survives the common-name length boundary");
        require(verifies_at(certificate.get(), root.get(), hostname, false, issued_at + 1h),
                "long DNS hostname verifies against its full SAN");
        require(!verifies_at(certificate.get(), root.get(), "wrong.invalid", false, issued_at + 1h),
                "long DNS certificate still rejects a different hostname");
    }
    require(dns_identity.valid_at(issued_at + 1h) && !dns_identity.valid_at(issued_at + 25h),
            "issued leaf has a bounded lifetime");
    require(!verifies_at(dns.get(), root.get(), "localhost", false, issued_at + 25h),
            "expired leaf fails chain verification without sleeping");

    TlsContext server(SSL_CTX_new(TLS_server_method()), SSL_CTX_free);
    require(static_cast<bool>(server), "create server TLS context");
    require(!dns_identity.install_into(nullptr, issued_at + 1h),
            "cannot install into null TLS context");
    require(dns_identity.install_into(server.get(), issued_at + 1h) &&
                SSL_CTX_check_private_key(server.get()) == 1,
            "leaf installs a matching in-memory key for TLS");
    require(X509_cmp(SSL_CTX_get0_certificate(server.get()), dns.get()) == 0,
            "TLS context uses the issued public leaf");
    TlsContext too_early(SSL_CTX_new(TLS_server_method()), SSL_CTX_free);
    TlsContext too_late(SSL_CTX_new(TLS_server_method()), SSL_CTX_free);
    require(static_cast<bool>(too_early) && static_cast<bool>(too_late),
            "create isolated contexts for invalid leaf times");
    require(!dns_identity.install_into(too_early.get(), issued_at - 6min) &&
                SSL_CTX_get0_certificate(too_early.get()) == nullptr,
            "not-yet-valid leaf cannot enter a TLS context");
    require(!dns_identity.install_into(too_late.get(), issued_at + 25h) &&
                SSL_CTX_get0_certificate(too_late.get()) == nullptr,
            "expired leaf cannot enter a TLS context");

    auto ip_identity = first.issue_server_certificate("127.0.0.1", issued_at);
    auto ip = parse_certificate(ip_identity.public_certificate_pem());
    require(has_loopback_ip_san(ip.get()), "numeric host is an IP SAN");
    require(verifies_at(ip.get(), root.get(), "127.0.0.1", true, issued_at + 1h),
            "trusted IP leaf passes chain and IP SAN verification");
    require(!verifies_at(ip.get(), root.get(), "127.0.0.2", true, issued_at + 1h),
            "wrong IP address fails verification");
    require(!verifies_at(ip.get(), root.get(), "localhost", false, issued_at + 1h),
            "IP SAN cannot impersonate DNS localhost");

    for (std::string_view invalid : {"", "bad/name", "bad\nname", "*.invalid"}) {
        rejects([&] { (void)first.issue_server_certificate(invalid, issued_at); },
                "malformed host must not receive a certificate");
    }
    rejects([&] { (void)first.issue_server_certificate("localhost", issued_at, 0s); },
            "zero lifetime must not issue a certificate");
}

void reopening_expiry_and_rotation() {
    TempStore store;
    std::string old_pem;
    std::string old_fingerprint;
    {
        auto created = LocalCa::open_or_create(store.path, issued_at);
        old_pem = created.public_certificate_pem();
        old_fingerprint = created.public_fingerprint_sha256();
        rejects([&] { (void)LocalCa::open_or_create(store.path, issued_at); },
                "concurrent open of one installation fails closed");
    }
    auto old_root = parse_certificate(old_pem);
    Certificate old_cert(nullptr, X509_free);
    const auto after_expiry = issued_at + 366 * 24h;
    {
        auto reopened = LocalCa::open_or_create(store.path, issued_at + 1h);
        require(reopened.public_certificate_pem() == old_pem &&
                    reopened.public_fingerprint_sha256() == old_fingerprint,
                "reopening keeps the same installation identity");
        auto old_leaf = reopened.issue_server_certificate("localhost", issued_at + 1h);
        old_cert = parse_certificate(old_leaf.public_certificate_pem());
        require(!reopened.valid_at(after_expiry), "expired CA is not valid");
        rejects([&] { (void)reopened.issue_server_certificate("localhost", after_expiry); },
                "expired CA refuses issuance");
    }
    // Reopening must not silently replace an expired trusted identity.
    std::string new_fingerprint;
    {
        auto expired = LocalCa::open_or_create(store.path, after_expiry);
        require(expired.public_fingerprint_sha256() == old_fingerprint &&
                    !expired.valid_at(after_expiry),
                "expired reopen preserves identity until explicit rotation");
        expired.rotate(after_expiry);
        const auto new_pem = expired.public_certificate_pem();
        new_fingerprint = expired.public_fingerprint_sha256();
        require(new_pem != old_pem && new_fingerprint != old_fingerprint &&
                    expired.valid_at(after_expiry + 1h),
                "rotation replaces the installation CA and validity window");
        auto new_root = parse_certificate(new_pem);
        require(new_fingerprint == public_sha256(new_root.get()),
                "rotated fingerprint matches exported public CA certificate");
        auto new_leaf = expired.issue_server_certificate("localhost", after_expiry);
        auto new_cert = parse_certificate(new_leaf.public_certificate_pem());
        require(verifies_at(new_cert.get(), new_root.get(), "localhost", false, after_expiry + 1h),
                "new leaf verifies with rotated public CA");
        require(!verifies_at(new_cert.get(), old_root.get(), "localhost", false, after_expiry + 1h),
                "old trust anchor cannot verify new leaf");
        require(!verifies_at(old_cert.get(), new_root.get(), "localhost", false, issued_at + 2h),
                "new trust anchor cannot verify old leaf");
    }
    auto reopened_new = LocalCa::open_or_create(store.path, after_expiry + 1h);
    require(reopened_new.public_fingerprint_sha256() == new_fingerprint,
            "rotated identity persists across process reopen");
}

void store_boundary_rejections() {
    TempStore invalid_first_time;
    rejects([&] { (void)LocalCa::open_or_create(invalid_first_time.path, (TimePoint::max)()); },
            "out-of-range first CA time is rejected");
    require(!std::filesystem::exists(invalid_first_time.path / "ca-state.bin"),
            "invalid first create never exposes persisted CA state");
    {
        auto recovered = LocalCa::open_or_create(invalid_first_time.path, issued_at);
        require(recovered.valid_at(issued_at + 1h),
                "valid retry after pre-persistence failure creates first CA");
    }

    TempStore missing_state;
    {
        auto created = LocalCa::open_or_create(missing_state.path, issued_at);
        require(!created.public_fingerprint_sha256().empty(),
                "persist an installation before missing-state test");
    }
    const auto lock = missing_state.path / "ca.lock";
    require(std::filesystem::is_regular_file(lock), "lifetime lock remains after CA closes");
    const auto removed_state = state_file(missing_state);
    require(std::filesystem::remove(removed_state), "remove only persisted CA state");
    rejects([&] { (void)LocalCa::open_or_create(missing_state.path, issued_at); },
            "existing installation lock without state fails closed");
    require(std::filesystem::is_regular_file(lock) && !std::filesystem::exists(removed_state),
            "failed reopen does not silently create a replacement CA");

    TempStore interrupted;
    {
        auto created = LocalCa::open_or_create(interrupted.path, issued_at);
        require(!created.public_fingerprint_sha256().empty(),
                "persist a CA before interrupted-initialization test");
    }
    const auto empty_lock = interrupted.path / "ca.lock";
    {
        std::ofstream output(empty_lock, std::ios::binary | std::ios::trunc);
        require(static_cast<bool>(output), "truncate protected lock marker");
    }
    require(std::filesystem::file_size(empty_lock) == 0, "pre-existing lock marker is empty");
    const auto interrupted_state = state_file(interrupted);
    require(std::filesystem::remove(interrupted_state),
            "remove state after truncating lock marker");
    rejects([&] { (void)LocalCa::open_or_create(interrupted.path, issued_at); },
            "pre-existing empty lock with missing state fails closed");
    require(!std::filesystem::exists(interrupted_state),
            "interrupted initialization does not mint a replacement CA");

    TempStore corrupted;
    {
        auto created = LocalCa::open_or_create(corrupted.path, issued_at);
        require(!created.public_certificate_pem().empty(), "persist a CA for corruption test");
    }
    const auto state = state_file(corrupted);
#ifdef _WIN32
    require_current_user_acl(corrupted.path);
    require_current_user_acl(state);
    require_current_user_acl(corrupted.path / "ca.lock");
    require_protected_dpapi_blob(state);
#endif
    {
        std::ofstream output(state, std::ios::binary | std::ios::trunc);
        require(static_cast<bool>(output), "open isolated state for corruption");
        output << "corrupt synthetic CA state";
        require(static_cast<bool>(output), "write corrupted test state");
    }
#ifndef _WIN32
    std::filesystem::permissions(
        state, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        std::filesystem::perm_options::replace);
#endif
    rejects([&] { (void)LocalCa::open_or_create(corrupted.path, issued_at); },
            "malformed persisted CA state fails closed");

#ifndef _WIN32
    TempStore directory_link;
    TempStore directory_target;
    const auto alias = directory_link.path / "alias";
    std::filesystem::create_directory_symlink(directory_target.path, alias);
    rejects([&] { (void)LocalCa::open_or_create(alias / "installation", issued_at); },
            "symlinked CA directory ancestor is rejected");
    require(!std::filesystem::exists(directory_target.path / "installation"),
            "rejected directory symlink creates no installation state");

    TempStore open_directory;
    std::filesystem::permissions(
        open_directory.path,
        std::filesystem::perms::owner_all | std::filesystem::perms::group_read |
            std::filesystem::perms::group_exec | std::filesystem::perms::others_read |
            std::filesystem::perms::others_exec,
        std::filesystem::perm_options::replace);
    rejects([&] { (void)LocalCa::open_or_create(open_directory.path, issued_at); },
            "pre-existing mode-0755 CA directory is rejected");

    TempStore dangling_link;
    const auto dangling_state = dangling_link.path / "ca-state.bin";
    std::filesystem::create_symlink(dangling_link.path / "missing-target", dangling_state);
    rejects([&] { (void)LocalCa::open_or_create(dangling_link.path, issued_at); },
            "dangling state symlink must not be treated as missing");
    require(std::filesystem::is_symlink(dangling_state),
            "failed open never replaces a dangling symlink");

    TempStore open_file;
    {
        auto created = LocalCa::open_or_create(open_file.path, issued_at);
        require(!created.public_certificate_pem().empty(), "persist CA for permission test");
    }
    const auto file = state_file(open_file);
    struct stat attributes{};
    require(::stat(open_file.path.c_str(), &attributes) == 0 && (attributes.st_mode & 077) == 0,
            "CA directory is owner-only");
    require(::stat(file.c_str(), &attributes) == 0 && (attributes.st_mode & 077) == 0,
            "persisted CA state is owner-only");
    TempStore existing_link;
    std::filesystem::create_symlink(file, existing_link.path / "ca-state.bin");
    rejects([&] { (void)LocalCa::open_or_create(existing_link.path, issued_at); },
            "state symlink to another installation is rejected");
    std::filesystem::permissions(file,
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write |
                                     std::filesystem::perms::group_read,
                                 std::filesystem::perm_options::replace);
    rejects([&] { (void)LocalCa::open_or_create(open_file.path, issued_at); },
            "group-readable CA state is rejected");
#endif
}

#ifndef _WIN32
void rotation_write_failure_faults_handle() {
    // Root can bypass directory mode bits, so this permission fault requires
    // an ordinary unprivileged POSIX process.
    if (::geteuid() == 0)
        return;
    TempStore store;
    std::string original_fingerprint;
    {
        auto ca = LocalCa::open_or_create(store.path, issued_at);
        original_fingerprint = ca.public_fingerprint_sha256();
        struct RestorePermissions {
            std::filesystem::path path;
            ~RestorePermissions() {
                std::error_code ignored;
                std::filesystem::permissions(path, std::filesystem::perms::owner_all,
                                             std::filesystem::perm_options::replace, ignored);
            }
        } restore{store.path};
        std::filesystem::permissions(
            store.path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec,
            std::filesystem::perm_options::replace);
        rejects([&] { ca.rotate(issued_at + 24h); },
                "read-only store rejects rotation persistence");
        require(!ca.valid_at(issued_at + 25h), "failed rotation faults the live CA handle");
        rejects([&] { (void)ca.public_certificate_pem(); },
                "faulted CA cannot export a possibly divergent certificate");
        rejects([&] { (void)ca.public_fingerprint_sha256(); },
                "faulted CA cannot export a possibly divergent fingerprint");
        rejects([&] { (void)ca.issue_server_certificate("localhost", issued_at + 25h); },
                "faulted CA cannot issue leaves");
        std::filesystem::permissions(store.path, std::filesystem::perms::owner_all,
                                     std::filesystem::perm_options::replace);
        rejects([&] { ca.rotate(issued_at + 48h); },
                "faulted CA cannot rotate even after permissions recover");
    }
    auto reopened = LocalCa::open_or_create(store.path, issued_at + 25h);
    require(reopened.public_fingerprint_sha256() == original_fingerprint &&
                reopened.valid_at(issued_at + 25h),
            "reopening recovers the original durable CA identity");
}
#endif

} // namespace

int main() {
    try {
        public_identity_and_hostname_verification();
        reopening_expiry_and_rotation();
        store_boundary_rejections();
#ifndef _WIN32
        rotation_write_failure_faults_handle();
#endif
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
