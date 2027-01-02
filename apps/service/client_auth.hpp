#pragma once

#include "mapp/proxy/listener.hpp"
#include <openssl/x509.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace mapp::service {

// The private, service-owned registry contains public certificate identities
// and durable revocation tombstones. It never accepts a caller-supplied path or
// a client private key. Only the fixed inbound CA file is a trust anchor.
class ClientAuthRegistry : public std::enable_shared_from_this<ClientAuthRegistry> {
  public:
    enum class Error {
        none, unavailable, malformed, untrusted, expired, duplicate,
        wrong_project, not_found, resource_limit, command_conflict, storage,
    };
    struct Result {
        Error error = Error::unavailable;
        std::string client_id;
        bool changed = false;
        [[nodiscard]] explicit operator bool() const noexcept { return error == Error::none; }
    };

    // `prior_schema` is read under the service lock before admin ingress.
    // Schema 4 and later require a present, understood registry; schema 3
    // creates an empty durable registry before the schema upgrade is published.
    ClientAuthRegistry(int state_directory_fd, int prior_schema);
    ~ClientAuthRegistry();
    ClientAuthRegistry(const ClientAuthRegistry&) = delete;
    ClientAuthRegistry& operator=(const ClientAuthRegistry&) = delete;

    [[nodiscard]] bool ready() const noexcept;
    [[nodiscard]] Result enroll(std::string_view project_id, std::string_view public_pem_chain,
                                std::string_view operation_id, std::string_view chain_sha256);
    [[nodiscard]] Result enrollment_receipt(std::string_view project_id,
                                            std::string_view operation_id,
                                            std::string_view chain_sha256 = {}) const;
    [[nodiscard]] Result revoke(std::string_view project_id, std::string_view client_id,
                                std::string_view operation_id);
    // TLS has already verified the peer chain and key possession. This second
    // check binds its issuer/serial and SPKI to the current project allowlist.
    [[nodiscard]] std::shared_ptr<const proxy::RemoteClientPrincipal>
    principal_for(X509* verified_leaf, const STACK_OF(X509)* verified_chain,
                  std::string_view project_id) const;
    [[nodiscard]] std::optional<std::string> inbound_ca_pem() const;
    [[nodiscard]] std::optional<std::string> server_cert_pem() const;
    [[nodiscard]] std::optional<std::string> server_key_pem() const;

  private:
    struct Entry {
        std::string project_id;
        std::string issuer_hash;
        std::string serial_hex;
        std::string spki_hash;
        std::string client_id; // SHA-256 of issuer, serial and SPKI identity.
        std::string trust_hash; // Exact inbound CA bundle at enrollment.
        std::int64_t not_before = 0;
        std::int64_t not_after = 0;
        std::string enroll_operation;
        std::string chain_sha256;
        std::string revoke_operation;
        bool revoked = false;
    };
    [[nodiscard]] bool load(int prior_schema);
    [[nodiscard]] bool save(const std::vector<Entry>& replacement, std::uint64_t revision);
    [[nodiscard]] bool current(const Entry& identity) const noexcept;
    [[nodiscard]] std::optional<std::string> role_file(std::string_view role,
                                                        std::string_view name) const;
    mutable std::mutex mutex_;
    std::vector<Entry> entries_;
    std::uint64_t revision_ = 0;
    int state_ = -1;
    int client_auth_ = -1;
    bool ready_ = false;
    friend class RegisteredClientPrincipal;
};

[[nodiscard]] const char* client_auth_error_code(ClientAuthRegistry::Error error) noexcept;

} // namespace mapp::service
