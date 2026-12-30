#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mapp::proxy {

// MAP-178 admits only explicitly granted numeric loopback origins. The
// authorized address is also the address to dial: no DNS lookup is involved.
struct AllowedOrigin {
    std::string address;
    std::uint16_t port = 0;
};

// Provisioning is outside this gate. A caller must supply a 256-bit session
// secret as exactly 64 lowercase hexadecimal characters, and deliver it only
// to the explicitly configured client. Never put it in status or history.
struct AccessConfig {
    std::string project_id;
    std::uint64_t generation = 0;
    std::string bearer_token;
    std::vector<AllowedOrigin> origins;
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
// fail-closed. authorize_http() expects every Proxy-Authorization field value
// and a single Host field value from a bounded HTTP/1 parser. The caller must
// reject duplicate Host fields, strip proxy credentials before forwarding,
// and dial only the returned numeric address and port.
class AccessGate {
  public:
    explicit AccessGate(const AccessConfig& config);

    [[nodiscard]] bool configured() const noexcept;
    [[nodiscard]] Authorization authorize_http(
        std::string_view project_id, std::uint64_t generation,
        std::span<const std::string_view> proxy_authorization_values,
        std::string_view absolute_target, std::string_view host_header) const;

  private:
    struct Impl;
    std::shared_ptr<const Impl> impl_;
};

} // namespace mapp::proxy
