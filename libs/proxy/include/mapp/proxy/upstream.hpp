#pragma once

#include "mapp/proxy/access.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mapp::proxy {

enum class UpstreamMode { direct, http_connect, socks5 };

// A route may only select a path to an already authorized numeric origin.
// logical_host narrows a route to an explicitly approved HTTP/CONNECT name;
// an empty value matches any approved name for this origin pin.
struct UpstreamRoute {
    AllowedOrigin origin;
    std::string logical_host;
    UpstreamMode mode = UpstreamMode::direct;
    AllowedOrigin proxy;
    std::string credential_id;
    std::string client_identity_id;
};

struct UpstreamConfig {
    std::string project_id;
    std::uint64_t generation = 0;
    std::vector<UpstreamRoute> routes;
    std::chrono::milliseconds connect_timeout{5000};
    std::chrono::milliseconds handshake_timeout{5000};
};

// These move-only values keep infrastructure secrets outside project settings,
// history and diagnostics. Destruction and move assignment wipe owned bytes.
struct UpstreamCredential {
    std::string username;
    std::string password;
    UpstreamCredential() = default;
    UpstreamCredential(std::string user, std::string pass);
    ~UpstreamCredential() noexcept;
    UpstreamCredential(const UpstreamCredential&) = delete;
    UpstreamCredential& operator=(const UpstreamCredential&) = delete;
    UpstreamCredential(UpstreamCredential&& other) noexcept;
    UpstreamCredential& operator=(UpstreamCredential&& other) noexcept;
};

struct OriginClientIdentity {
    std::string certificate_chain_pem;
    std::string private_key_pem;
    OriginClientIdentity() = default;
    OriginClientIdentity(std::string certificate_chain, std::string private_key);
    ~OriginClientIdentity() noexcept;
    OriginClientIdentity(const OriginClientIdentity&) = delete;
    OriginClientIdentity& operator=(const OriginClientIdentity&) = delete;
    OriginClientIdentity(OriginClientIdentity&& other) noexcept;
    OriginClientIdentity& operator=(OriginClientIdentity&& other) noexcept;
};

class CredentialProvider {
  public:
    virtual ~CredentialProvider() = default;
    [[nodiscard]] virtual std::optional<UpstreamCredential>
    upstream_credential(std::string_view project_id, std::string_view credential_id) const = 0;
    [[nodiscard]] virtual std::optional<OriginClientIdentity>
    origin_client_identity(std::string_view project_id, std::string_view identity_id) const = 0;
};

enum class UpstreamError {
    none,
    connect_failed,
    handshake_failed,
    authentication_failed,
    credential_unavailable,
    identity_unavailable,
    identity_invalid,
    timeout,
    loop_detected,
};

} // namespace mapp::proxy
