#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mapp::proxy {

// Direct HTTP origins and CONNECT pins are numeric loopback endpoints. The
// authorized address is also the address to dial: no DNS lookup is involved.
struct AllowedOrigin {
    std::string address;
    std::uint16_t port = 0;
};

// Matches only the observable outer CONNECT authority. The destination is an
// explicitly pinned numeric loopback address and port; no DNS or inspection of
// the encrypted stream is performed. A rule cannot enforce inner SNI/Host.
struct TlsPassthroughRule {
    std::string host;
    std::uint16_t port = 0;
    AllowedOrigin origin;
};

// Provisioning is outside this gate. A caller must supply a 256-bit session
// secret as exactly 64 lowercase hexadecimal characters, and deliver it only
// to the explicitly configured client. Never put it in status or history.
struct AccessConfig {
    std::string project_id;
    std::uint64_t generation = 0;
    std::string bearer_token;
    std::vector<AllowedOrigin> origins;
    std::vector<TlsPassthroughRule> tls_passthrough;
};

enum class AccessError {
    none,
    not_configured,
    wrong_session,
    missing_or_duplicate_credential,
    invalid_credential,
    malformed_target,
    authority_mismatch,
    destination_denied,
};

struct Authorization {
    AccessError error = AccessError::not_configured;
    std::string origin_target;
    AllowedOrigin origin;

    [[nodiscard]] explicit operator bool() const noexcept {
        return error == AccessError::none;
    }
};

// Immutable and cheaply copyable. A malformed configuration is always
// fail-closed. Both authorization methods expect every Proxy-Authorization
// field value and one Host field from a bounded HTTP/1 parser. The caller must
// reject duplicate Host fields and dial only the returned numeric endpoint.
// HTTP forwarding must strip proxy credentials; CONNECT must remain opaque.
class AccessGate {
  public:
    explicit AccessGate(const AccessConfig& config);

    [[nodiscard]] bool configured() const noexcept;
    [[nodiscard]] Authorization authorize_http(
        std::string_view project_id, std::uint64_t generation,
        std::span<const std::string_view> proxy_authorization_values,
        std::string_view absolute_target, std::string_view host_header) const;
    [[nodiscard]] Authorization authorize_connect(
        std::string_view project_id, std::uint64_t generation,
        std::span<const std::string_view> proxy_authorization_values,
        std::string_view connect_authority, std::string_view host_header) const;

  private:
    struct Impl;
    std::shared_ptr<const Impl> impl_;
};

} // namespace mapp::proxy
