#pragma once

#include "mapp/live_exchange.hpp"
#include "mapp/proxy/access.hpp"
#include "mapp/proxy/ca.hpp"
#include "mapp/proxy/scope.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace mapp::proxy {

// A faulted listener has closed ingress; stop() clears remaining session state.
enum class ListenerState { stopped, running, draining, faulted };

enum class StartError {
    none,
    invalid_project_id,
    invalid_generation,
    invalid_address,
    invalid_limits,
    invalid_access,
    remote_auth_unavailable,
    already_running,
    worker_failed,
    port_in_use,
    bind_failed,
    resource_failure,
};

enum class StopOutcome { already_stopped, drained, forced };

// A diagnostic is scoped to the current listener generation. A failed client
// handshake cannot always prove why the client rejected the local certificate.
enum class TlsDiagnostic {
    none,
    origin_untrusted,
    origin_expired,
    origin_name_mismatch,
    origin_handshake_failed,
    client_handshake_failed,
    local_certificate_unavailable,
};

// Only a numeric loopback address is accepted. HTTP forwarding is enabled only
// when an explicit, valid project-bound access gate is configured; the
// lifecycle-only default remains fail-closed on incoming data.
struct ListenerConfig {
    std::string project_id;
    std::uint64_t generation = 0;
    std::string bind_address = "127.0.0.1";
    std::uint16_t port = 0;
    std::size_t connection_limit = 128;
    std::chrono::milliseconds idle_timeout{5000};
    std::optional<AccessConfig> forwarding_access;
    // Scope can only narrow the separately authorized destination set. The
    // project and generation must match this listener before it binds.
    std::optional<ScopeConfig> scope;
    // Both values are required when an HTTPS inspection rule is configured.
    // The origin trust file is independent of the interception CA.
    std::shared_ptr<LocalCa> inspection_ca;
    std::filesystem::path inspection_origin_ca_pem;
    // Capture admission is durable before the first origin application byte.
    // The label is a bounded caller-provided source name, not a credential.
    std::shared_ptr<mapp::LiveCapture> capture;
    std::string capture_source_label = "proxy";
};

struct ListenerStatus {
    ListenerState state = ListenerState::stopped;
    std::string project_id;
    std::uint64_t generation = 0;
    std::string bind_address;
    std::uint16_t requested_port = 0;
    std::uint16_t port = 0;
    std::size_t active_connections = 0;
    std::size_t connection_limit = 0;
    std::chrono::milliseconds idle_timeout{0};
    bool forwarding_enabled = false;
    bool tls_passthrough_enabled = false;
    std::size_t active_tunnels = 0;
    bool tls_inspection_enabled = false;
    std::size_t active_inspections = 0;
    std::size_t origin_tls_verification_failures = 0;
    std::size_t origin_tls_handshake_failures = 0;
    std::size_t client_tls_handshake_failures = 0;
    TlsDiagnostic last_tls_diagnostic = TlsDiagnostic::none;
    bool capture_enabled = false;
    bool scope_enabled = false;
    std::size_t route_excluded = 0;
    std::size_t capture_excluded = 0;
    std::size_t response_capture_excluded = 0;
    std::size_t opaque_passthrough = 0;
    std::size_t capture_failures = 0;
    std::size_t capture_admission_failures = 0;
    // Opaque CONNECT never exposes an application's encrypted payload.
    bool tunnel_payload_available = false;
};

struct StartResult {
    StartError error = StartError::none;
    ListenerStatus status;
    [[nodiscard]] explicit operator bool() const noexcept {
        return error == StartError::none;
    }
};

// Socket control and teardown are serialized. emergency_stop() interrupts an
// ongoing graceful drain. status() may be read concurrently with incoming
// connections and stop(). Destruction closes all owned sockets.
class Listener {
  public:
    Listener();
    ~Listener() noexcept;
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    [[nodiscard]] StartResult start(const ListenerConfig& config);
    [[nodiscard]] ListenerStatus status() const;
    [[nodiscard]] StopOutcome stop(std::chrono::milliseconds grace = std::chrono::milliseconds{
                                       1000});
    void emergency_stop();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace mapp::proxy
