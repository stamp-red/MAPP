#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace mapp {

// Values visible in live history are policy projections. The network path
// supplies original messages; the capture writer removes proxy credentials
// and redacts application secrets before any journal or snapshot write.
struct LiveHeader {
    std::string name;
    std::string value;
    bool operator==(const LiveHeader&) const = default;
};

enum class LiveBodyAvailability {
    none,
    omitted_by_policy,
    truncated_by_limit,
    unavailable_passthrough,
    incomplete_transfer,
};

struct LiveOmittedRange {
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    bool operator==(const LiveOmittedRange&) const = default;
};

struct LiveBody {
    LiveBodyAvailability availability = LiveBodyAvailability::none;
    std::uint64_t observed_bytes = 0;
    std::uint64_t retained_bytes = 0;
    std::optional<std::uint64_t> known_total;
    std::vector<LiveOmittedRange> omitted_ranges;
    bool operator==(const LiveBody&) const = default;
};

struct LiveRequest {
    std::string method;
    std::string target;
    std::vector<LiveHeader> headers;
    LiveBody body;
    bool operator==(const LiveRequest&) const = default;
};

struct LiveResponse {
    int status = 0;
    std::vector<LiveHeader> headers;
    LiveBody body;
    bool operator==(const LiveResponse&) const = default;
};

enum class LiveOutcome { in_flight, complete, dropped, cancelled, incomplete, failed };
enum class LiveScheme { http, https };
enum class LiveHopProtocol { unknown, http_1_1, http_2 };
enum class LiveNormalization { unknown, none, h1_to_h2, h2_to_h1 };

constexpr const char* live_hop_protocol_name(LiveHopProtocol protocol) noexcept {
    switch (protocol) {
    case LiveHopProtocol::unknown: return "unknown";
    case LiveHopProtocol::http_1_1: return "HTTP/1.1";
    case LiveHopProtocol::http_2: return "HTTP/2";
    }
    return "unknown";
}

constexpr const char* live_normalization_name(LiveNormalization kind) noexcept {
    switch (kind) {
    case LiveNormalization::unknown: return "unknown";
    case LiveNormalization::none: return "none";
    case LiveNormalization::h1_to_h2: return "h1-to-h2";
    case LiveNormalization::h2_to_h1: return "h2-to-h1";
    }
    return "unknown";
}

struct LiveExchangeStart {
    std::string project_id;
    std::uint64_t generation = 0;
    std::uint64_t connection_id = 0;
    // Zero for HTTP/1.1 or a legacy row without stream identity. New HTTP/2
    // client streams have positive odd IDs.
    std::uint32_t client_stream_id = 0;
    std::string source_label = "proxy";
    // A manual replay is a new exchange linked to one existing project row.
    // The command ID is an opaque, non-secret idempotency key, never a proxy
    // credential. Both are zero/empty for ordinary client traffic.
    std::uint64_t replay_of = 0;
    std::string replay_command_id;
    std::string protocol = "HTTP/1.1";
    // The inspected origin TLS handshake selects ALPN before inner request
    // admission. A stream ID is allocated locally before any origin bytes.
    LiveHopProtocol origin_protocol = LiveHopProtocol::http_1_1;
    std::uint32_t origin_stream_id = 0;
    LiveNormalization normalization = LiveNormalization::none;
    LiveScheme scheme = LiveScheme::http;
    std::string destination;
    std::chrono::sys_time<std::chrono::milliseconds> started_at{};
    LiveRequest original_request;
    bool operator==(const LiveExchangeStart&) const = default;
};

struct LiveExchange {
    std::uint64_t id = 0; // Stable inside one project across restart and freeze.
    LiveExchangeStart start;
    std::optional<LiveRequest> transmitted_request;
    std::optional<LiveResponse> received_response;
    std::optional<LiveResponse> delivered_response;
    // Response-phase capture exclusion preserves paired status/timing while
    // withholding both origin and delivered response headers from the journal.
    bool response_capture_excluded = false;
    LiveOutcome outcome = LiveOutcome::in_flight;
    std::optional<double> duration_ms; // Unknown is distinct from zero.
    bool operator==(const LiveExchange&) const = default;
};

struct LiveSnapshot {
    std::vector<LiveExchange> rows;
    std::size_t evicted = 0;
    bool operator==(const LiveSnapshot&) const = default;
};

struct LiveRevision {
    std::string project;
    std::int64_t number = 0;
    bool operator==(const LiveRevision&) const = default;
};

// WebSocket messages have their own bounded project journal. These are
// logical messages after Beast has reassembled fragments and (when negotiated)
// decompressed them; they are never represented as HTTP response bodies.
enum class LiveWsDirection { client_to_origin, origin_to_client };
enum class LiveWsOutcome { in_flight, forwarded, dropped, cancelled, incomplete };
enum class LiveWsAvailability { none, retained, omitted_by_policy, truncated_by_limit };

struct LiveWsMessage {
    std::uint64_t id = 0;
    std::string project_id;
    std::uint64_t generation = 0;
    std::uint64_t connection_id = 0;
    std::uint64_t exchange_id = 0;
    std::uint64_t ordinal = 0;
    LiveWsDirection direction = LiveWsDirection::client_to_origin;
    bool text = true;
    std::uint64_t original_size = 0;
    std::uint64_t transmitted_size = 0;
    LiveWsAvailability original_availability = LiveWsAvailability::omitted_by_policy;
    LiveWsAvailability transmitted_availability = LiveWsAvailability::none;
    // Binary-safe, policy-projected bytes. Empty with omitted_by_policy means
    // the original application payload was never written to the project.
    std::string original_content;
    std::string transmitted_content;
    LiveWsOutcome outcome = LiveWsOutcome::in_flight;
    std::chrono::sys_time<std::chrono::milliseconds> started_at{};
    std::optional<double> duration_ms;
    bool operator==(const LiveWsMessage&) const = default;
};

struct LiveWsSnapshot {
    std::vector<LiveWsMessage> messages;
    std::size_t evicted = 0;
    bool operator==(const LiveWsSnapshot&) const = default;
};

// start() acknowledges only after the project journal has committed the
// admitted request. A failure throws and the caller must not dial the origin.
// Later failures cannot retroactively cancel bytes already forwarded; the
// caller must expose an incomplete/gap outcome instead of inventing success.
class LiveCapture {
  public:
    virtual ~LiveCapture() = default;
    virtual std::uint64_t start(LiveExchangeStart request) = 0;
    // The H2 client stream is admitted before its separately authorized
    // origin dial. Commit one verified ALPN/stream refinement before sending
    // origin request bytes; an unfinished row keeps unknown hop metadata.
    virtual void origin_negotiated(std::uint64_t id, LiveHopProtocol protocol,
                                   std::uint32_t stream_id,
                                   LiveNormalization normalization) = 0;
    // Refine the admitted original request as body bytes arrive. The method,
    // target and headers are immutable; only monotonic body accounting moves.
    virtual void request_observed(std::uint64_t id, LiveBody body) = 0;
    virtual void request_transmitted(std::uint64_t id, LiveRequest request) = 0;
    virtual void response_received(std::uint64_t id, LiveResponse response) = 0;
    virtual void response_delivered(std::uint64_t id, LiveResponse response) = 0;
    virtual void mark_response_capture_excluded(std::uint64_t id) = 0;
    virtual void finish(std::uint64_t id, LiveOutcome outcome,
                        std::optional<double> duration_ms) = 0;
    // A capture implementation without WS support returns zero. The network
    // caller must then close before forwarding an admitted message.
    virtual std::uint64_t ws_begin(LiveWsMessage) { return 0; }
    virtual void ws_finish(std::uint64_t, LiveWsMessage) {}
};

} // namespace mapp
