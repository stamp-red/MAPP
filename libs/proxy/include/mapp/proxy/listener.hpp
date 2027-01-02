#pragma once

#include "mapp/live_exchange.hpp"
#include "mapp/proxy/access.hpp"
#include "mapp/proxy/resources.hpp"
#include "mapp/proxy/rewrite.hpp"
#include "mapp/proxy/ca.hpp"
#include "mapp/proxy/scope.hpp"
#include "mapp/proxy/upstream.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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
    invalid_upstream,
    upstream_loop,
    remote_auth_unavailable,
    already_running,
    worker_failed,
    port_in_use,
    bind_failed,
    resource_failure,
};

enum class StopOutcome { already_stopped, drained, forced };

// A service-issued identity for an already verified inbound mTLS peer. Only
// trusted in-process service code can inject a connected socket with this
// principal; client bytes never select a project or create one of these.
// `current` must inspect the live durable allowlist, including revocation and
// wall-clock expiry, rather than a handshake-time snapshot.
class RemoteClientPrincipal {
  public:
    virtual ~RemoteClientPrincipal() = default;
    [[nodiscard]] virtual std::string_view project_id() const noexcept = 0;
    [[nodiscard]] virtual std::string_view client_id() const noexcept = 0;
    [[nodiscard]] virtual bool current() const noexcept = 0;
    [[nodiscard]] virtual std::chrono::system_clock::time_point expires_at() const noexcept = 0;
};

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
    // Linux service mode has no persistent TCP acceptor. A separately
    // authenticated service component injects connected loopback sockets.
    // Ordinary local/desktop sessions keep this false.
    bool service_internal_only = false;
    std::size_t connection_limit = 128;
    std::chrono::milliseconds idle_timeout{5000};
    // Paused items consume a connection slot. A timeout cancels rather than
    // forwarding; turning interception off drops all currently paused items.
    std::size_t intercept_queue_limit = 16;
    std::chrono::milliseconds intercept_timeout{30000};
    std::optional<AccessConfig> forwarding_access;
    // Scope can only narrow the separately authorized destination set. The
    // project and generation must match this listener before it binds.
    std::optional<ScopeConfig> scope;
    std::optional<RewriteConfig> rewrite;
    // Outbound route selection cannot expand forwarding_access. The provider
    // resolves opaque references without writing secrets to project storage.
    std::optional<UpstreamConfig> upstream;
    std::shared_ptr<CredentialProvider> credential_provider;
    // Both values are required when an HTTPS inspection rule is configured.
    // The origin trust file is independent of the interception CA.
    std::shared_ptr<LocalCa> inspection_ca;
    std::filesystem::path inspection_origin_ca_pem;
    // Capture admission is durable before the first origin application byte.
    // The label is a bounded caller-provided source name, not a credential.
    std::shared_ptr<mapp::LiveCapture> capture;
    std::string capture_source_label = "proxy";
    // Explicit per-project session opt-in. Logical WS payload is otherwise
    // omitted from capture; each retained side is capped at 64 KiB.
    bool websocket_retain_payload = false;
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
    bool interception_enabled = false;
    std::size_t pending_intercepts = 0;
    std::size_t intercept_queue_limit = 0;
    std::chrono::milliseconds intercept_timeout{0};
    bool forwarding_enabled = false;
    bool tls_passthrough_enabled = false;
    std::size_t active_tunnels = 0;
    bool tls_inspection_enabled = false;
    std::size_t active_inspections = 0;
    std::size_t origin_tls_verification_failures = 0;
    std::size_t origin_tls_handshake_failures = 0;
    std::size_t client_tls_handshake_failures = 0;
    TlsDiagnostic last_tls_diagnostic = TlsDiagnostic::none;
    UpstreamError last_upstream_error = UpstreamError::none;
    bool capture_enabled = false;
    bool scope_enabled = false;
    std::size_t route_excluded = 0;
    std::size_t capture_excluded = 0;
    std::size_t response_capture_excluded = 0;
    std::size_t response_header_writes_started = 0;
    std::size_t response_header_writes_completed = 0;
    std::size_t response_header_writes_failed = 0;
    std::size_t opaque_passthrough = 0;
    std::size_t capture_failures = 0;
    std::size_t capture_admission_failures = 0;
    std::size_t active_streams = 0;
    std::size_t connection_refusals = 0;
    std::size_t stream_refusals = 0;
    std::size_t queue_refusals = 0;
    std::size_t header_refusals = 0;
    std::size_t body_refusals = 0;
    std::size_t idle_expiries = 0;
    std::size_t intercept_expiries = 0;
    std::size_t forced_drains = 0;
    std::size_t transfer_failures = 0;
    std::size_t capture_gaps = 0;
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

enum class InterceptDecision { forward, drop };
enum class InterceptEditKind { set_header, remove_header, set_status, replace_body, raw_header, revert };
struct InterceptEdit {
    InterceptEditKind kind = InterceptEditKind::revert;
    std::string name;
    std::string value; // Binary for replace_body and raw_header.
    std::uint16_t status = 0;
};
enum class InterceptEditError {
    none, not_running, stale_generation, not_found, stale_revision,
    unavailable, invalid_edit, resource_limit, worker_unavailable,
};
struct InterceptEditResult {
    InterceptEditError error = InterceptEditError::none;
    std::uint64_t revision = 0;
    bool body_ready = false;
    [[nodiscard]] explicit operator bool() const noexcept { return error == InterceptEditError::none; }
};
struct InterceptView {
    InterceptEditError error = InterceptEditError::none;
    std::uint64_t revision = 0;
    std::chrono::milliseconds display_ttl{0};
    // Both headers are parser-normalized; original wire header octets are unavailable.
    std::string source_header;
    std::string staged_header;
    bool body_ready = false;
    bool body_preparing = false;
    std::string source_body;
    std::string staged_body;
    bool websocket = false;
    InterceptView() = default;
    InterceptView(InterceptEditError value) : error(value) {}
    [[nodiscard]] explicit operator bool() const noexcept { return error == InterceptEditError::none; }
};
enum class InterceptError {
    none,
    not_running,
    stale_generation,
    not_found,
    body_preparing,
    worker_unavailable,
};

struct InterceptResult {
    InterceptError error = InterceptError::none;
    std::size_t affected = 0;
    [[nodiscard]] explicit operator bool() const noexcept { return error == InterceptError::none; }
};

// Metadata is derived from the redacted capture projection. No credentials,
// request/response headers, bodies, or query values are exposed by the queue.
struct InterceptItem {
    std::uint64_t id = 0;
    std::uint64_t revision = 1;
    std::uint64_t generation = 0;
    std::uint64_t connection_id = 0;
    // Zero for HTTP/1.1; the positive odd client stream ID for HTTP/2.
    std::uint32_t client_stream_id = 0;
    // Zero when capture policy excluded this message; otherwise this is the
    // exact paired history ID, including on a reused client connection.
    std::uint64_t exchange_id = 0;
    ScopePhase phase = ScopePhase::request;
    std::string destination;
    std::string target;
    std::string method;
    std::optional<std::uint16_t> status;
    bool websocket = false;
    std::uint64_t ws_message_id = 0;
    std::uint64_t ws_ordinal = 0;
    bool ws_text = true;
};

enum class QueuedRawRepresentation { original, staged };
enum class QueuedRawError {
    none, not_running, stale_generation, not_found, stale_revision,
    unavailable, invalid_range, worker_unavailable,
};

// One transient read of a paused HTTP header. Original wire octets are not
// retained by Beast's parser, so that representation is explicitly unavailable.
// Staged bytes are serialized from the same normalized message later sent by
// the listener. No body or retained history data is returned here.
struct QueuedRawResult {
    QueuedRawError error = QueuedRawError::none;
    std::string bytes;
    std::uint64_t revision = 0;
    std::size_t total_size = 0;
    std::chrono::milliseconds display_ttl{0};
    QueuedRawResult() = default;
    QueuedRawResult(QueuedRawError value) : error(value) {}
    [[nodiscard]] explicit operator bool() const noexcept { return error == QueuedRawError::none; }
};

struct InterceptSnapshot {
    bool available = false;
    bool enabled = false;
    std::size_t queue_limit = 0;
    std::chrono::milliseconds timeout{0};
    std::vector<InterceptItem> pending;
};

// Socket control and teardown are serialized. emergency_stop() interrupts an
// ongoing graceful drain. status() may be read concurrently with incoming
// connections and stop(). Destruction closes all owned sockets.
class Listener {
  public:
    Listener();
    explicit Listener(std::shared_ptr<ServiceBudget> service);
    [[nodiscard]] std::shared_ptr<ServiceBudget> service_budget() const;
    ~Listener() noexcept;
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    [[nodiscard]] StartResult start(const ListenerConfig& config);
#ifdef __linux__
    // Consumes connected_fd on both success and failure. Only available for
    // service_internal_only listeners; no client-controlled preface exists.
    [[nodiscard]] bool admit_authenticated(
        int connected_fd, std::shared_ptr<const RemoteClientPrincipal> principal);
    // Returns after matching backend sessions have closed. A failed barrier
    // must never be reported as a successful client revocation.
    [[nodiscard]] bool close_authenticated(std::string_view client_id);
#endif
    [[nodiscard]] ListenerStatus status() const;
    [[nodiscard]] InterceptSnapshot interceptions() const;
    [[nodiscard]] QueuedRawResult read_queued_raw(const std::string& project_id,
                                                   std::uint64_t generation,
                                                   std::uint64_t item_id,
                                                   std::uint64_t expected_revision,
                                                   QueuedRawRepresentation representation,
                                                   std::size_t offset, std::size_t length) const;
    [[nodiscard]] InterceptView view_interception(const std::string& project_id,
                                                   std::uint64_t generation,
                                                   std::uint64_t item_id,
                                                   std::uint64_t expected_revision) const;
    [[nodiscard]] InterceptEditResult prepare_intercept_body(const std::string& project_id,
                                                              std::uint64_t generation,
                                                              std::uint64_t item_id,
                                                              std::uint64_t expected_revision);
    [[nodiscard]] InterceptEditResult edit_interception(const std::string& project_id,
                                                        std::uint64_t generation,
                                                        std::uint64_t item_id,
                                                        std::uint64_t expected_revision,
                                                        const InterceptEdit& edit);
    [[nodiscard]] InterceptResult set_interception(std::uint64_t generation, bool enabled);
    // Replaces the policy for new exchanges on the listener worker. Existing
    // exchanges retain their admitted immutable revision.
    [[nodiscard]] bool set_rewrite(const RewriteConfig& config);
    [[nodiscard]] InterceptResult decide_interception(std::uint64_t generation,
                                                       std::uint64_t id,
                                                       InterceptDecision decision);
    [[nodiscard]] InterceptResult decide_all_interceptions(std::uint64_t generation,
                                                            InterceptDecision decision);
    [[nodiscard]] StopOutcome stop(std::chrono::milliseconds grace = std::chrono::milliseconds{
                                       1000});
    void emergency_stop();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace mapp::proxy
