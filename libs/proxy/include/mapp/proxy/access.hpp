#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mapp::proxy {

// Direct HTTP origins and CONNECT pins are numeric loopback endpoints. The
// authorized address is also the address to dial: no DNS lookup is involved.
struct AllowedOrigin {
    std::string address;
    std::uint16_t port = 0;
};

// An explicit HTTP authority override. The requested Host remains the
// application authority, while the loopback pin is the only address dialed.
// The pin must already be listed in AccessConfig::origins. This is not an
// ambient DNS resolver or a wildcard destination grant.
struct HttpHostRule {
    std::string host;
    std::uint16_t port = 0;
    AllowedOrigin origin;
};

// Matches only the observable outer CONNECT authority. The destination is an
// explicitly pinned numeric loopback address and port; no DNS or inspection of
// the encrypted stream is performed. A rule cannot enforce inner SNI/Host.
struct TlsPassthroughRule {
    std::string host;
    std::uint16_t port = 0;
    AllowedOrigin origin;
};

// A distinct, explicitly trusted CONNECT route. The outer hostname is also
// the name used for origin SNI and certificate hostname verification; the
// numeric pin remains the only endpoint MAPP may dial.
struct TlsInspectionRule {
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
    std::vector<TlsInspectionRule> tls_inspection{};
    std::vector<HttpHostRule> http_hosts{};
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

enum class ConnectMode { none, passthrough, inspect };

struct Authorization {
    Authorization() = default;
    Authorization(AccessError error_value, std::string target_value, AllowedOrigin origin_value,
                  ConnectMode mode_value = ConnectMode::none, std::string hostname_value = {},
                  std::string logical_host_value = {})
        : error(error_value), origin_target(std::move(target_value)),
          origin(std::move(origin_value)), connect_mode(mode_value),
          tls_hostname(std::move(hostname_value)), logical_host(std::move(logical_host_value)) {}

    AccessError error = AccessError::not_configured;
    std::string origin_target;
    AllowedOrigin origin;
    ConnectMode connect_mode = ConnectMode::none;
    std::string tls_hostname{};
    // The authorized application authority; distinct from the pinned socket
    // address when an explicit HTTP host override is configured.
    std::string logical_host{};

    [[nodiscard]] explicit operator bool() const noexcept {
        return error == AccessError::none;
    }

  private:
    // A successful outer inspection grant cannot be synthesized by setting
    // the public result fields or copied from a different AccessGate.
    std::shared_ptr<const void> inspection_grant_;
    std::size_t inspection_rule_index_ = 0;
    friend class AccessGate;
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
    [[nodiscard]] Authorization
    authorize_http(std::string_view project_id, std::uint64_t generation,
                   std::span<const std::string_view> proxy_authorization_values,
                   std::string_view absolute_target, std::string_view host_header) const;
    [[nodiscard]] Authorization
    authorize_connect(std::string_view project_id, std::uint64_t generation,
                      std::span<const std::string_view> proxy_authorization_values,
                      std::string_view connect_authority, std::string_view host_header) const;
    // Call only after authorize_connect returned inspect for this connection.
    // The decrypted request needs no second proxy bearer. Any inner proxy
    // credential or authority change is denied before origin bytes are sent.
    [[nodiscard]] Authorization
    authorize_inspected_http(const Authorization& outer,
                             std::span<const std::string_view> inner_proxy_authorization_values,
                             std::string_view origin_form_target,
                             std::string_view host_header) const;

  private:
    struct Impl;
    std::shared_ptr<const Impl> impl_;
};

} // namespace mapp::proxy
