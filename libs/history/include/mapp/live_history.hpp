#pragma once

#include "mapp/live_exchange.hpp"
#include "mapp/project.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>

namespace mapp {
class Project;
struct ProxyRuleState;

// One project-owned, generation-bound capture writer. Every method serializes
// Project access across the listener worker and the product control thread.
class LiveHistory final : public LiveCapture {
  public:
    using Filter = std::function<bool(const LiveExchange&)>;

    LiveHistory(Project& project, std::uint64_t generation,
                std::size_t capacity = 1024);
    std::uint64_t start(LiveExchangeStart request) override;
    void origin_negotiated(std::uint64_t id, LiveHopProtocol protocol,
                           std::uint32_t stream_id,
                           LiveNormalization normalization) override;
    void request_observed(std::uint64_t id, LiveBody body) override;
    void request_transmitted(std::uint64_t id, LiveRequest request) override;
    void response_received(std::uint64_t id, LiveResponse response) override;
    void response_delivered(std::uint64_t id, LiveResponse response) override;
    void mark_response_capture_excluded(std::uint64_t id) override;
    void finish(std::uint64_t id, LiveOutcome outcome,
                std::optional<double> duration_ms) override;
    std::uint64_t ws_begin(LiveWsMessage message) override;
    void ws_finish(std::uint64_t id, LiveWsMessage message) override;
    [[nodiscard]] LiveWsSnapshot ws_snapshot() const;
    // Rule revisions share the project SQLite connection with capture writes.
    // Release this lock before publishing the new immutable listener policy.
    [[nodiscard]] ProxyRuleState proxy_rules() const;
    [[nodiscard]] bool set_proxy_rules(ProxyRuleState& state, std::string encoded);
    [[nodiscard]] bool undo_proxy_rules(ProxyRuleState& state);
    [[nodiscard]] bool redo_proxy_rules(ProxyRuleState& state);

    // Filtering never mutates the retained source. A no-argument call clears
    // the filter and restores all rows currently retained in this project.
    [[nodiscard]] LiveSnapshot snapshot(const Filter& filter = {}) const;
    // Call only after the listener has stopped. Terminalize any row whose
    // final capture callback failed before saving a frozen revision.
    void recover_inflight();
    // Freeze all retained rows, independent of any prior filtered view.
    // In-flight exchanges make freezing fail rather than imply completion.
    [[nodiscard]] LiveRevision freeze();
    [[nodiscard]] Project::ReplayIntentResult reserve_replay_intent(
        std::string_view command_id, std::uint64_t source_id);
    [[nodiscard]] std::optional<Project::ReplayIntentReceipt> replay_intent(
        std::string_view command_id) const;

  private:
    Project& project_;
    std::uint64_t generation_;
    std::size_t capacity_;
    mutable std::mutex mutex_;
    LiveSnapshot retained_;
    LiveWsSnapshot retained_ws_;
    static constexpr std::size_t ws_capacity_ = 512;

    LiveExchange& find_open(std::uint64_t id);
};
} // namespace mapp
