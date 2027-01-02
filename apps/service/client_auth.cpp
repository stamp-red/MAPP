#include "client_auth.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/sha.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace mapp::service {
namespace {

constexpr char registry_name[] = "clients.v1";
constexpr char registry_next[] = ".clients.v1.next";
constexpr std::size_t max_registry_bytes = 256 * 1024;
constexpr std::size_t max_chain_bytes = 32 * 1024;
constexpr std::size_t max_clients = 256;

struct Fd {
    int value = -1;
    explicit Fd(int fd = -1) : value(fd) {}
    ~Fd() { if (value >= 0) (void)::close(value); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};

template <class T, auto Free> using Owned = std::unique_ptr<T, decltype(Free)>;

bool canonical_hex(std::string_view text, std::size_t size) {
    return text.size() == size && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool parse_unsigned(std::string_view text, std::uint64_t& value) {
    if (text.empty() || text.size() > 20 || (text.size() > 1 && text.front() == '0'))
        return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool private_file(int descriptor) {
    struct stat file{};
    return descriptor >= 0 && ::fstat(descriptor, &file) == 0 && S_ISREG(file.st_mode) &&
           file.st_uid == ::geteuid() && (file.st_mode & 07777) == 0600 && file.st_nlink == 1;
}

int private_directory(int parent, const char* name) {
    const int descriptor = ::openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat directory{};
    if (descriptor < 0 || ::fstat(descriptor, &directory) != 0 ||
        !S_ISDIR(directory.st_mode) || directory.st_uid != ::geteuid() ||
        (directory.st_mode & 07777) != 0700) {
        if (descriptor >= 0) (void)::close(descriptor);
        return -1;
    }
    return descriptor;
}

bool read_bounded(int descriptor, std::size_t limit, std::string& content) {
    content.clear();
    std::array<char, 4096> chunk{};
    for (;;) {
        const auto length = ::read(descriptor, chunk.data(), chunk.size());
        if (length < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (length == 0) return true;
        if (static_cast<std::size_t>(length) > limit - content.size()) return false;
        content.append(chunk.data(), static_cast<std::size_t>(length));
    }
}

bool write_all(int descriptor, std::string_view data) {
    while (!data.empty()) {
        const auto written = ::write(descriptor, data.data(), data.size());
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
        data.remove_prefix(static_cast<std::size_t>(written));
    }
    return true;
}

std::string hex_digest(const unsigned char* data, std::size_t length) {
    unsigned char digest[SHA256_DIGEST_LENGTH]{};
    SHA256(data, length, digest);
    constexpr char alphabet[] = "0123456789abcdef";
    std::string result;
    result.reserve(SHA256_DIGEST_LENGTH * 2);
    for (unsigned char byte : digest) {
        result.push_back(alphabet[byte >> 4]);
        result.push_back(alphabet[byte & 15]);
    }
    return result;
}

std::optional<std::string> public_key_hash(X509* certificate) {
    auto* key = certificate ? X509_get_X509_PUBKEY(certificate) : nullptr;
    const int length = key ? i2d_X509_PUBKEY(key, nullptr) : 0;
    if (length <= 0 || length > 8192) return std::nullopt;
    std::vector<unsigned char> bytes(static_cast<std::size_t>(length));
    auto* at = bytes.data();
    if (i2d_X509_PUBKEY(key, &at) != length) return std::nullopt;
    return hex_digest(bytes.data(), bytes.size());
}

struct CertificateIdentity {
    std::string issuer_hash;
    std::string serial_hex;
    std::string spki_hash;
    std::string client_id;
    std::int64_t not_before = 0;
    std::int64_t not_after = 0;
};

int extension_count(X509* certificate, int nid) {
    int count = 0;
    for (int index = 0; index < X509_get_ext_count(certificate); ++index)
        if (OBJ_obj2nid(X509_EXTENSION_get_object(X509_get_ext(certificate, index))) == nid)
            ++count;
    return count;
}

bool leaf_policy(X509* certificate) {
    if (extension_count(certificate, NID_basic_constraints) != 1 ||
        extension_count(certificate, NID_key_usage) != 1 ||
        extension_count(certificate, NID_ext_key_usage) != 1)
        return false;
    Owned<BASIC_CONSTRAINTS, BASIC_CONSTRAINTS_free> constraints(
        static_cast<BASIC_CONSTRAINTS*>(X509_get_ext_d2i(certificate,
            NID_basic_constraints, nullptr, nullptr)), BASIC_CONSTRAINTS_free);
    Owned<ASN1_BIT_STRING, ASN1_BIT_STRING_free> usage(
        static_cast<ASN1_BIT_STRING*>(X509_get_ext_d2i(certificate,
            NID_key_usage, nullptr, nullptr)), ASN1_BIT_STRING_free);
    Owned<EXTENDED_KEY_USAGE, EXTENDED_KEY_USAGE_free> extended(
        static_cast<EXTENDED_KEY_USAGE*>(X509_get_ext_d2i(certificate,
            NID_ext_key_usage, nullptr, nullptr)), EXTENDED_KEY_USAGE_free);
    if (!constraints || constraints->ca || !usage ||
        ASN1_BIT_STRING_get_bit(usage.get(), 0) != 1 || !extended)
        return false;
    for (int index = 0; index < sk_ASN1_OBJECT_num(extended.get()); ++index)
        if (OBJ_obj2nid(sk_ASN1_OBJECT_value(extended.get(), index)) == NID_client_auth)
            return true;
    return false;
}

bool anchor_policy(X509* certificate) {
    if (extension_count(certificate, NID_basic_constraints) != 1 ||
        extension_count(certificate, NID_key_usage) != 1)
        return false;
    Owned<BASIC_CONSTRAINTS, BASIC_CONSTRAINTS_free> constraints(
        static_cast<BASIC_CONSTRAINTS*>(X509_get_ext_d2i(certificate,
            NID_basic_constraints, nullptr, nullptr)), BASIC_CONSTRAINTS_free);
    Owned<ASN1_BIT_STRING, ASN1_BIT_STRING_free> usage(
        static_cast<ASN1_BIT_STRING*>(X509_get_ext_d2i(certificate,
            NID_key_usage, nullptr, nullptr)), ASN1_BIT_STRING_free);
    return constraints && constraints->ca && usage &&
           ASN1_BIT_STRING_get_bit(usage.get(), 5) == 1;
}

std::optional<CertificateIdentity> identity(X509* certificate, X509* issuing_certificate) {
    if (!certificate || !issuing_certificate || !leaf_policy(certificate))
        return std::nullopt;
    auto* public_key = X509_get_X509_PUBKEY(certificate);
    auto* serial = X509_get_serialNumber(certificate);
    if (!public_key || !serial) return std::nullopt;
    const int issuer_size = i2d_X509(issuing_certificate, nullptr);
    const int key_size = i2d_X509_PUBKEY(public_key, nullptr);
    if (issuer_size <= 0 || issuer_size > 8192 || key_size <= 0 || key_size > 8192)
        return std::nullopt;
    std::vector<unsigned char> issuer_der(static_cast<std::size_t>(issuer_size));
    std::vector<unsigned char> key_der(static_cast<std::size_t>(key_size));
    auto* issuer_at = issuer_der.data();
    auto* key_at = key_der.data();
    if (i2d_X509(issuing_certificate, &issuer_at) != issuer_size ||
        i2d_X509_PUBKEY(public_key, &key_at) != key_size)
        return std::nullopt;
    Owned<BIGNUM, BN_free> number(ASN1_INTEGER_to_BN(serial, nullptr), BN_free);
    if (!number || BN_is_negative(number.get())) return std::nullopt;
    char* encoded = BN_bn2hex(number.get());
    if (!encoded) return std::nullopt;
    std::string serial_hex(encoded);
    OPENSSL_free(encoded);
    if (serial_hex.empty() || serial_hex.size() > 64) return std::nullopt;
    std::transform(serial_hex.begin(), serial_hex.end(), serial_hex.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::tm begins{}, expires{};
    if (ASN1_TIME_to_tm(X509_get0_notBefore(certificate), &begins) != 1 ||
        ASN1_TIME_to_tm(X509_get0_notAfter(certificate), &expires) != 1)
        return std::nullopt;
    const auto first = ::timegm(&begins);
    const auto seconds = ::timegm(&expires);
    if (first <= 0 || seconds <= first) return std::nullopt;
    auto issuer_hash = hex_digest(issuer_der.data(), issuer_der.size());
    auto spki_hash = hex_digest(key_der.data(), key_der.size());
    const auto combined = "MAPP-CLIENT-ID/1:" + issuer_hash + ':' + serial_hex + ':' + spki_hash;
    return CertificateIdentity{std::move(issuer_hash), std::move(serial_hex),
                               std::move(spki_hash),
                               hex_digest(reinterpret_cast<const unsigned char*>(combined.data()),
                                          combined.size()),
                               static_cast<std::int64_t>(first),
                               static_cast<std::int64_t>(seconds)};
}

std::vector<Owned<X509, X509_free>> parse_public_chain(std::string_view pem) {
    std::vector<Owned<X509, X509_free>> chain;
    if (pem.empty() || pem.size() > max_chain_bytes || pem.find('\0') != std::string_view::npos)
        return chain;
    constexpr std::string_view begin = "-----BEGIN CERTIFICATE-----";
    constexpr std::string_view end = "-----END CERTIFICATE-----";
    while (!pem.empty()) {
        while (!pem.empty() && (pem.front() == '\n' || pem.front() == ' '))
            pem.remove_prefix(1);
        if (pem.empty()) break;
        if (!pem.starts_with(begin) || chain.size() >= 8) return {};
        const auto finish = pem.find(end, begin.size());
        if (finish == std::string_view::npos) return {};
        const auto block = pem.substr(0, finish + end.size());
        Owned<BIO, BIO_free> source(BIO_new_mem_buf(block.data(), static_cast<int>(block.size())),
                                    BIO_free);
        if (!source) return {};
        X509* parsed = PEM_read_bio_X509(source.get(), nullptr, nullptr, nullptr);
        if (!parsed) return {};
        chain.emplace_back(parsed, X509_free);
        pem.remove_prefix(block.size());
    }
    return chain;
}

// LocalCa's owned `ca-state.bin` is exactly one public PEM certificate and
// its matching unencrypted PKCS#8 private key. Inspect the public certificate
// for role separation while rejecting any malformed or extra tail. The key
// stays in this private read and is cleansed by the caller after inspection.
std::optional<Owned<X509, X509_free>> parse_inspection_state(std::string_view content) {
    constexpr std::string_view cert_end = "-----END CERTIFICATE-----";
    constexpr std::string_view key_begin = "-----BEGIN PRIVATE KEY-----";
    constexpr std::string_view key_end = "-----END PRIVATE KEY-----";
    const auto cert_at = content.find(cert_end);
    if (!content.starts_with("-----BEGIN CERTIFICATE-----") ||
        cert_at == std::string_view::npos) return std::nullopt;
    const auto certificates = parse_public_chain(content.substr(0, cert_at + cert_end.size()));
    if (certificates.size() != 1 || !anchor_policy(certificates[0].get()))
        return std::nullopt;
    content.remove_prefix(cert_at + cert_end.size());
    while (!content.empty() && std::isspace(static_cast<unsigned char>(content.front())))
        content.remove_prefix(1);
    if (!content.starts_with(key_begin)) return std::nullopt;
    const auto key_at = content.find(key_end, key_begin.size());
    if (key_at == std::string_view::npos) return std::nullopt;
    const auto pem = content.substr(0, key_at + key_end.size());
    content.remove_prefix(pem.size());
    if (!std::all_of(content.begin(), content.end(), [](unsigned char c) {
            return std::isspace(c) != 0;
        })) return std::nullopt;
    Owned<BIO, BIO_free> source(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())),
                               BIO_free);
    if (!source) return std::nullopt;
    Owned<EVP_PKEY, EVP_PKEY_free> key(
        PEM_read_bio_PrivateKey(source.get(), nullptr, nullptr, nullptr), EVP_PKEY_free);
    if (!key || X509_check_private_key(certificates[0].get(), key.get()) != 1 ||
        X509_verify(certificates[0].get(), key.get()) != 1)
        return std::nullopt;
    auto* copy = X509_dup(certificates[0].get());
    if (!copy) return std::nullopt;
    return Owned<X509, X509_free>(copy, X509_free);
}

std::optional<CertificateIdentity> validate_chain(
    const std::vector<Owned<X509, X509_free>>& chain, std::string_view ca_pem) {
    if (chain.empty() || ca_pem.empty() || ca_pem.size() > max_chain_bytes)
        return std::nullopt;
    const auto anchors = parse_public_chain(ca_pem);
    if (anchors.empty()) return std::nullopt;
    Owned<X509_STORE, X509_STORE_free> store(X509_STORE_new(), X509_STORE_free);
    Owned<X509_STORE_CTX, X509_STORE_CTX_free> context(X509_STORE_CTX_new(),
                                                       X509_STORE_CTX_free);
    if (!store || !context) return std::nullopt;
    for (const auto& anchor : anchors)
        if (!anchor_policy(anchor.get()) ||
            X509_STORE_add_cert(store.get(), anchor.get()) != 1)
            return std::nullopt;
    STACK_OF(X509)* untrusted = sk_X509_new_null();
    if (!untrusted) return std::nullopt;
    for (std::size_t index = 1; index < chain.size(); ++index)
        if (!sk_X509_push(untrusted, chain[index].get())) {
            sk_X509_free(untrusted);
            return std::nullopt;
        }
    const bool initialized = X509_STORE_CTX_init(context.get(), store.get(), chain[0].get(),
                                                  untrusted) == 1;
    const bool valid = initialized &&
                       X509_STORE_CTX_set_purpose(context.get(), X509_PURPOSE_SSL_CLIENT) == 1 &&
                       X509_verify_cert(context.get()) == 1;
    auto* verified = valid ? X509_STORE_CTX_get0_chain(context.get()) : nullptr;
    auto observed = verified && sk_X509_num(verified) >= 2 &&
                            X509_cmp(sk_X509_value(verified, 0), chain[0].get()) == 0
        ? identity(chain[0].get(), sk_X509_value(verified, 1)) : std::nullopt;
    sk_X509_free(untrusted);
    return observed;
}

} // namespace

class RegisteredClientPrincipal final : public proxy::RemoteClientPrincipal {
  public:
    RegisteredClientPrincipal(std::weak_ptr<const ClientAuthRegistry> registry,
                              ClientAuthRegistry::Entry entry)
        : registry_(std::move(registry)), entry_(std::move(entry)) {}
    std::string_view project_id() const noexcept override { return entry_.project_id; }
    std::string_view client_id() const noexcept override { return entry_.client_id; }
    bool current() const noexcept override {
        const auto registry = registry_.lock();
        return registry && registry->current(entry_);
    }
    std::chrono::system_clock::time_point expires_at() const noexcept override {
        return std::chrono::system_clock::time_point{std::chrono::seconds{entry_.not_after}};
    }

  private:
    std::weak_ptr<const ClientAuthRegistry> registry_;
    ClientAuthRegistry::Entry entry_;
};

ClientAuthRegistry::ClientAuthRegistry(int state_directory_fd, int prior_schema) {
    state_ = ::fcntl(state_directory_fd, F_DUPFD_CLOEXEC, 0);
    if (state_ < 0) return;
    Fd trust(private_directory(state_, "trust"));
    if (trust.value < 0) return;
    client_auth_ = private_directory(trust.value, "client-auth");
    if (client_auth_ < 0) return;
    ready_ = load(prior_schema);
}

ClientAuthRegistry::~ClientAuthRegistry() {
    if (client_auth_ >= 0) (void)::close(client_auth_);
    if (state_ >= 0) (void)::close(state_);
}

bool ClientAuthRegistry::ready() const noexcept {
    std::lock_guard guard(mutex_);
    return ready_;
}

bool ClientAuthRegistry::load(int prior_schema) {
    Fd stale(::openat(client_auth_, registry_next, O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (stale.value >= 0) {
        if (!private_file(stale.value) || ::unlinkat(client_auth_, registry_next, 0) != 0 ||
            ::fsync(client_auth_) != 0) return false;
    } else if (errno != ENOENT) return false;
    Fd source(::openat(client_auth_, registry_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (source.value < 0) {
        if (errno != ENOENT || prior_schema >= 4 || !save({}, 0)) return false;
        source.value = ::openat(client_auth_, registry_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    }
    if (!private_file(source.value)) return false;
    std::string data;
    if (!read_bounded(source.value, max_registry_bytes, data)) return false;
    const auto newline = data.find('\n');
    if (newline == std::string::npos || !data.starts_with("MAPP-CLIENT-AUTH/1 ")) return false;
    const std::string_view header(data.data() + 19, newline - 19);
    if (!parse_unsigned(header, revision_)) return false;
    std::vector<Entry> loaded;
    std::size_t at = newline + 1;
    while (at < data.size()) {
        const auto end = data.find('\n', at);
        if (end == std::string::npos || end == at) return false;
        std::string_view line(data.data() + at, end - at);
        std::array<std::string_view, 12> fields{};
        for (std::size_t index = 0; index < 11; ++index) {
            const auto split = line.find(' ');
            if (split == std::string_view::npos || split == 0) return false;
            fields[index] = line.substr(0, split);
            line.remove_prefix(split + 1);
        }
        fields[11] = line;
        if (fields[11].empty() || fields[11].find(' ') != std::string_view::npos ||
            !canonical_hex(fields[1], 32) || !canonical_hex(fields[2], 64) ||
            !canonical_hex(fields[4], 64) || !canonical_hex(fields[5], 64) ||
            !canonical_hex(fields[6], 64) || !canonical_hex(fields[9], 32) ||
            !canonical_hex(fields[10], 64) ||
            !(fields[11] == "-" || canonical_hex(fields[11], 32)) ||
            fields[3].empty() || fields[3].size() > 64 ||
            !std::all_of(fields[3].begin(), fields[3].end(), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            })) return false;
        std::uint64_t starts = 0, expiry = 0;
        if ((fields[0] != "A" && fields[0] != "R") ||
            !parse_unsigned(fields[7], starts) || !parse_unsigned(fields[8], expiry) ||
            starts >= expiry ||
            starts > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
            expiry > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            return false;
        Entry item{std::string(fields[1]), std::string(fields[2]), std::string(fields[3]),
                   std::string(fields[4]), std::string(fields[5]), std::string(fields[6]),
                   static_cast<std::int64_t>(starts), static_cast<std::int64_t>(expiry),
                   std::string(fields[9]), std::string(fields[10]),
                   fields[11] == "-" ? std::string{} : std::string(fields[11]),
                   fields[0] == "R"};
        if (item.revoked != !item.revoke_operation.empty()) return false;
        for (const auto& prior : loaded)
            if (prior.client_id == item.client_id || prior.spki_hash == item.spki_hash ||
                prior.enroll_operation == item.enroll_operation ||
                (!item.revoke_operation.empty() &&
                 (prior.enroll_operation == item.revoke_operation ||
                  prior.revoke_operation == item.revoke_operation)) ||
                (!prior.revoke_operation.empty() &&
                 prior.revoke_operation == item.enroll_operation) ||
                (prior.issuer_hash == item.issuer_hash && prior.serial_hex == item.serial_hex))
                return false;
        loaded.push_back(std::move(item));
        if (loaded.size() > max_clients) return false;
        at = end + 1;
    }
    entries_ = std::move(loaded);
    return true;
}

bool ClientAuthRegistry::save(const std::vector<Entry>& replacement,
                              std::uint64_t revision) {
    std::string data = "MAPP-CLIENT-AUTH/1 " + std::to_string(revision) + '\n';
    for (const auto& item : replacement) {
        data += item.revoked ? "R " : "A ";
        data += item.project_id + ' ' + item.issuer_hash + ' ' + item.serial_hex + ' ' +
                item.spki_hash + ' ' + item.client_id + ' ' + item.trust_hash + ' ' +
                std::to_string(item.not_before) + ' ' + std::to_string(item.not_after) + ' ' +
                item.enroll_operation + ' ' +
                item.chain_sha256 + ' ' +
                (item.revoke_operation.empty() ? "-" : item.revoke_operation) + '\n';
        if (data.size() > max_registry_bytes) return false;
    }
    Fd next(::openat(client_auth_, registry_next,
                     O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (next.value < 0) return false;
    const bool written = ::fchmod(next.value, 0600) == 0 &&
                         write_all(next.value, data) && ::fsync(next.value) == 0;
    if (!written) {
        (void)::unlinkat(client_auth_, registry_next, 0);
        return false;
    }
    if (::renameat(client_auth_, registry_next, client_auth_, registry_name) != 0) {
        (void)::unlinkat(client_auth_, registry_next, 0);
        return false;
    }
    if (::fsync(client_auth_) != 0) {
        ready_ = false; // Publication is uncertain: every admission now denies.
        return false;
    }
    return true;
}

std::optional<std::string> ClientAuthRegistry::role_file(std::string_view role,
                                                          std::string_view name) const {
    if (!((role == "client-auth" && name == "inbound-ca.pem") ||
          (role == "listener-server" && (name == "cert.pem" || name == "key.pem"))))
        return std::nullopt;
    Fd trust(private_directory(state_, "trust"));
    if (trust.value < 0) return std::nullopt;
    Fd directory(private_directory(trust.value, std::string(role).c_str()));
    if (directory.value < 0) return std::nullopt;
    Fd file(::openat(directory.value, std::string(name).c_str(),
                     O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (!private_file(file.value)) return std::nullopt;
    std::string data;
    if (!read_bounded(file.value, max_chain_bytes, data) || data.empty()) return std::nullopt;
    return data;
}

std::optional<std::string> ClientAuthRegistry::inbound_ca_pem() const {
    const auto inbound = role_file("client-auth", "inbound-ca.pem");
    if (!inbound) return std::nullopt;
    const auto anchors = parse_public_chain(*inbound);
    if (anchors.empty()) return std::nullopt;
    std::vector<std::string> anchor_keys;
    for (const auto& anchor : anchors) {
        if (!anchor_policy(anchor.get())) return std::nullopt;
        auto key = public_key_hash(anchor.get());
        if (!key) return std::nullopt;
        anchor_keys.push_back(std::move(*key));
    }
    Fd trust(private_directory(state_, "trust"));
    if (trust.value < 0) return std::nullopt;
    Fd inspection(private_directory(trust.value, "inspection-ca"));
    if (inspection.value < 0) return std::nullopt;
    std::vector<std::string> inspection_keys;
    const int duplicate = ::openat(inspection.value, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* directory = duplicate < 0 ? nullptr : ::fdopendir(duplicate);
    if (!directory) {
        if (duplicate >= 0) (void)::close(duplicate);
        return std::nullopt;
    }
    bool distinct = true;
    std::size_t seen = 0;
    for (;;) {
        errno = 0;
        const auto* item = ::readdir(directory);
        if (!item) { if (errno != 0) distinct = false; break; }
        const std::string_view name(item->d_name);
        if (name == "." || name == "..") continue;
        if (++seen > 32 || name.empty() || name.size() > 128 ||
            name.find('/') != std::string_view::npos) { distinct = false; break; }
        Fd file(::openat(inspection.value, item->d_name,
                         O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
        std::string content;
        struct CleanseContent {
            std::string& value;
            ~CleanseContent() {
                if (!value.empty()) OPENSSL_cleanse(value.data(), value.size());
            }
        } cleanse{content};
        if (!private_file(file.value) || !read_bounded(file.value, 64 * 1024, content)) {
            distinct = false;
            break;
        }
        if (name == "ca.lock") {
            if (content != "MAPP-CA-INITIALIZED-1\n") distinct = false;
            if (!distinct) break;
            continue;
        }
        if (name == "ca-state.bin") {
            const auto certificate = parse_inspection_state(content);
            const auto key = certificate ? public_key_hash(certificate->get()) : std::nullopt;
            if (!key || std::find(anchor_keys.begin(), anchor_keys.end(), *key) !=
                            anchor_keys.end()) distinct = false;
            else inspection_keys.push_back(*key);
            if (!distinct) break;
            continue;
        }
        if (content.find("-----BEGIN CERTIFICATE-----") == std::string::npos) {
            if (content.find("PRIVATE KEY") != std::string::npos) distinct = false;
            if (!distinct) break;
            continue;
        }
        const auto certificates = parse_public_chain(content);
        if (certificates.empty()) { distinct = false; break; }
        for (const auto& candidate : certificates) {
            const auto key = public_key_hash(candidate.get());
            if (!key || std::find(anchor_keys.begin(), anchor_keys.end(), *key) !=
                            anchor_keys.end()) distinct = false;
            else inspection_keys.push_back(*key);
        }
        if (!distinct) break;
    }
    (void)::closedir(directory);
    if (!distinct) return std::nullopt;
    if (const auto server = server_cert_pem()) {
        const auto certificates = parse_public_chain(*server);
        if (certificates.empty()) return std::nullopt;
        for (const auto& candidate : certificates) {
            const auto key = public_key_hash(candidate.get());
            if (!key || std::find(anchor_keys.begin(), anchor_keys.end(), *key) !=
                            anchor_keys.end() ||
                std::find(inspection_keys.begin(), inspection_keys.end(), *key) !=
                            inspection_keys.end()) return std::nullopt;
        }
        for (const auto& anchor : anchors)
            if (X509_check_issued(anchor.get(), certificates[0].get()) == X509_V_OK) {
                Owned<EVP_PKEY, EVP_PKEY_free> key(X509_get_pubkey(anchor.get()), EVP_PKEY_free);
                if (key && X509_verify(certificates[0].get(), key.get()) == 1)
                    return std::nullopt;
            }
    }
    return distinct ? inbound : std::nullopt;
}
std::optional<std::string> ClientAuthRegistry::server_cert_pem() const {
    return role_file("listener-server", "cert.pem");
}
std::optional<std::string> ClientAuthRegistry::server_key_pem() const {
    return role_file("listener-server", "key.pem");
}

ClientAuthRegistry::Result ClientAuthRegistry::enroll(
    std::string_view project_id, std::string_view public_pem_chain,
    std::string_view operation_id, std::string_view chain_sha256) {
    if (!canonical_hex(project_id, 32) ||
        project_id == "00000000000000000000000000000000" ||
        !canonical_hex(operation_id, 32) || !canonical_hex(chain_sha256, 64))
        return {Error::wrong_project, {}};
    const auto actual_digest = hex_digest(
        reinterpret_cast<const unsigned char*>(public_pem_chain.data()),
        public_pem_chain.size());
    if (actual_digest != chain_sha256) return {Error::malformed, {}};
    {
        std::lock_guard guard(mutex_);
        if (!ready_) return {Error::unavailable, {}};
        for (const auto& prior : entries_)
            if (prior.enroll_operation == operation_id || prior.revoke_operation == operation_id)
                return prior.enroll_operation == operation_id &&
                               prior.project_id == project_id &&
                               prior.chain_sha256 == chain_sha256
                    ? Result{Error::none, prior.client_id}
                    : Result{Error::command_conflict, {}};
    }
    const auto chain = parse_public_chain(public_pem_chain);
    if (chain.empty()) return {Error::malformed, {}};
    const auto ca = inbound_ca_pem();
    if (!ca) return {Error::unavailable, {}};
    const auto trust_hash = hex_digest(
        reinterpret_cast<const unsigned char*>(ca->data()), ca->size());
    const auto observed = validate_chain(chain, *ca);
    if (!observed) return {Error::untrusted, {}};
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    if (now < std::chrono::seconds{observed->not_before} ||
        now >= std::chrono::seconds{observed->not_after})
        return {Error::expired, {}};
    std::lock_guard guard(mutex_);
    if (!ready_) return {Error::unavailable, {}};
    if (inbound_ca_pem() != ca) return {Error::unavailable, {}};
    for (const auto& prior : entries_) {
        if (prior.enroll_operation == operation_id || prior.revoke_operation == operation_id)
            return prior.enroll_operation == operation_id &&
                           prior.project_id == project_id &&
                           prior.chain_sha256 == chain_sha256
                ? Result{Error::none, prior.client_id}
                : Result{Error::command_conflict, {}};
        if (prior.client_id == observed->client_id ||
            prior.spki_hash == observed->spki_hash ||
            (prior.issuer_hash == observed->issuer_hash &&
             prior.serial_hex == observed->serial_hex))
            return {Error::duplicate, {}};
    }
    if (entries_.size() >= max_clients || revision_ == std::numeric_limits<std::uint64_t>::max())
        return {Error::resource_limit, {}};
    auto replacement = entries_;
    replacement.push_back(Entry{std::string(project_id), observed->issuer_hash,
                                observed->serial_hex, observed->spki_hash,
                                observed->client_id, trust_hash, observed->not_before,
                                observed->not_after,
                                std::string(operation_id), std::string(chain_sha256), {}, false});
    if (!save(replacement, revision_ + 1)) return {Error::storage, {}};
    entries_ = std::move(replacement);
    ++revision_;
    return {Error::none, observed->client_id, true};
}

ClientAuthRegistry::Result ClientAuthRegistry::enrollment_receipt(
    std::string_view project_id, std::string_view operation_id,
    std::string_view chain_sha256) const {
    if (!canonical_hex(project_id, 32) || !canonical_hex(operation_id, 32) ||
        (!chain_sha256.empty() && !canonical_hex(chain_sha256, 64)))
        return {Error::malformed, {}};
    std::lock_guard guard(mutex_);
    if (!ready_) return {Error::unavailable, {}};
    for (const auto& item : entries_) {
        if (item.enroll_operation == operation_id)
            return item.project_id == project_id &&
                           (chain_sha256.empty() || item.chain_sha256 == chain_sha256)
                ? Result{Error::none, item.client_id}
                : Result{Error::command_conflict, {}};
        if (item.revoke_operation == operation_id)
            return {Error::command_conflict, {}};
    }
    return {Error::not_found, {}};
}

ClientAuthRegistry::Result ClientAuthRegistry::revoke(
    std::string_view project_id, std::string_view client_id,
    std::string_view operation_id) {
    if (!canonical_hex(project_id, 32) || !canonical_hex(client_id, 64) ||
        !canonical_hex(operation_id, 32))
        return {Error::malformed, {}};
    std::lock_guard guard(mutex_);
    if (!ready_) return {Error::unavailable, {}};
    for (const auto& item : entries_)
        if ((item.enroll_operation == operation_id || item.revoke_operation == operation_id) &&
            !(item.client_id == client_id && item.revoke_operation == operation_id))
            return {Error::command_conflict, {}};
    auto found = std::find_if(entries_.begin(), entries_.end(),
        [client_id](const Entry& item) { return item.client_id == client_id; });
    if (found == entries_.end()) return {Error::not_found, {}};
    if (found->project_id != project_id) return {Error::not_found, {}};
    if (found->revoked)
        return found->revoke_operation == operation_id
            ? Result{Error::none, std::string(client_id), false}
            : Result{Error::command_conflict, {}};
    if (revision_ == std::numeric_limits<std::uint64_t>::max())
        return {Error::resource_limit, {}};
    auto replacement = entries_;
    auto& changed = replacement[static_cast<std::size_t>(found - entries_.begin())];
    changed.revoked = true;
    changed.revoke_operation = operation_id;
    if (!save(replacement, revision_ + 1)) return {Error::storage, {}};
    entries_ = std::move(replacement);
    ++revision_;
    return {Error::none, std::string(client_id), true};
}

bool ClientAuthRegistry::current(const Entry& identity) const noexcept {
    try {
    const auto ca = inbound_ca_pem();
    if (!ca || hex_digest(reinterpret_cast<const unsigned char*>(ca->data()), ca->size()) !=
                   identity.trust_hash)
        return false;
    std::lock_guard guard(mutex_);
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    if (!ready_ || now < std::chrono::seconds{identity.not_before} ||
        now >= std::chrono::seconds{identity.not_after})
        return false;
    const auto found = std::find_if(entries_.begin(), entries_.end(),
        [&identity](const Entry& item) { return item.client_id == identity.client_id; });
    return found != entries_.end() && !found->revoked &&
           found->project_id == identity.project_id &&
           found->issuer_hash == identity.issuer_hash &&
           found->serial_hex == identity.serial_hex &&
           found->spki_hash == identity.spki_hash &&
           found->trust_hash == identity.trust_hash &&
           found->not_before == identity.not_before &&
           found->not_after == identity.not_after;
    } catch (...) { return false; }
}

std::shared_ptr<const proxy::RemoteClientPrincipal> ClientAuthRegistry::principal_for(
    X509* verified_leaf, const STACK_OF(X509)* verified_chain,
    std::string_view project_id) const {
    if (!verified_leaf || !verified_chain || sk_X509_num(verified_chain) < 2 ||
        X509_cmp(sk_X509_value(verified_chain, 0), verified_leaf) != 0)
        return {};
    const auto observed = identity(verified_leaf, sk_X509_value(verified_chain, 1));
    if (!observed || !canonical_hex(project_id, 32)) return {};
    const auto ca = inbound_ca_pem();
    if (!ca) return {};
    const auto trust_hash = hex_digest(
        reinterpret_cast<const unsigned char*>(ca->data()), ca->size());
    Entry candidate{std::string(project_id), observed->issuer_hash, observed->serial_hex,
                    observed->spki_hash, observed->client_id, trust_hash,
                    observed->not_before, observed->not_after,
                    {}, {}, {}, false};
    if (!current(candidate)) return {};
    return std::make_shared<RegisteredClientPrincipal>(weak_from_this(), std::move(candidate));
}

const char* client_auth_error_code(ClientAuthRegistry::Error error) noexcept {
    switch (error) {
    case ClientAuthRegistry::Error::none: return "OK";
    case ClientAuthRegistry::Error::unavailable: return "E_TRUST_UNAVAILABLE";
    case ClientAuthRegistry::Error::malformed: return "E_CERT_INVALID";
    case ClientAuthRegistry::Error::untrusted: return "E_CERT_UNTRUSTED";
    case ClientAuthRegistry::Error::expired: return "E_CERT_EXPIRED";
    case ClientAuthRegistry::Error::duplicate: return "E_CLIENT_DUPLICATE";
    case ClientAuthRegistry::Error::wrong_project: return "E_ACCESS_DENIED";
    case ClientAuthRegistry::Error::not_found: return "E_CLIENT_UNKNOWN";
    case ClientAuthRegistry::Error::resource_limit: return "E_RESOURCE_LIMIT";
    case ClientAuthRegistry::Error::command_conflict: return "E_COMMAND_CONFLICT";
    case ClientAuthRegistry::Error::storage: return "E_STORAGE";
    }
    return "E_TRUST_UNAVAILABLE";
}

} // namespace mapp::service
