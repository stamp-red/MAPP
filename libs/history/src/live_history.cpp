#include "mapp/live_history.hpp"

#include "mapp/project.hpp"

#include <algorithm>
#include <type_traits>
#include <utility>

namespace mapp {

LiveHistory::LiveHistory(Project& project, std::uint64_t generation, std::size_t capacity)
    : project_(project), generation_(generation), capacity_(capacity),
      retained_(project.live_journal()), retained_ws_(project.live_ws_journal()) {
    if (generation_ == 0 || capacity_ == 0 || capacity_ > 10'000 ||
        retained_.rows.size() > capacity_ || retained_ws_.messages.size() > ws_capacity_)
        throw ProjectError{};
    static_assert(std::is_nothrow_move_constructible_v<LiveExchange> &&
                  std::is_nothrow_move_assignable_v<LiveExchange>);
    static_assert(std::is_nothrow_move_constructible_v<LiveWsMessage> &&
                  std::is_nothrow_move_assignable_v<LiveWsMessage>);
    // Admission commits to SQLite before this in-memory view is updated. Make
    // that update allocation-free so a successful admission cannot be orphaned
    // by a later full-journal reload or vector growth failure.
    retained_.rows.reserve(capacity_);
    retained_ws_.messages.reserve(ws_capacity_);
    for (auto& message : retained_ws_.messages) {
        if (message.outcome == LiveWsOutcome::in_flight) {
            auto proposed = message;
            proposed.outcome = LiveWsOutcome::incomplete;
            message = project_.update_live_ws(proposed);
        }
    }
    // A new capture owner has no live callbacks from an earlier generation.
    // Recover a crashed or stopped writer's unfinished rows explicitly.
    for (auto& row : retained_.rows) {
        if (row.outcome == LiveOutcome::in_flight) {
            row.outcome = LiveOutcome::incomplete;
            row = project_.update_live(row);
        }
    }
}

std::uint64_t LiveHistory::ws_begin(LiveWsMessage message) {
    std::lock_guard guard{mutex_};
    if (message.project_id != project_.id() || message.generation != generation_)
        throw ProjectError{};
    auto committed = project_.begin_live_ws(std::move(message), ws_capacity_);
    if (retained_ws_.messages.size() == ws_capacity_) {
        const auto first_terminal = std::find_if(retained_ws_.messages.begin(),
            retained_ws_.messages.end(), [](const LiveWsMessage& row) {
                return row.outcome != LiveWsOutcome::in_flight;
            });
        if (first_terminal == retained_ws_.messages.end())
            throw ProjectError{};
        retained_ws_.messages.erase(first_terminal);
        ++retained_ws_.evicted;
    }
    const auto id = committed.id;
    retained_ws_.messages.push_back(std::move(committed));
    return id;
}

void LiveHistory::ws_finish(std::uint64_t id, LiveWsMessage message) {
    std::lock_guard guard{mutex_};
    const auto found = std::find_if(retained_ws_.messages.begin(),
        retained_ws_.messages.end(), [id](const LiveWsMessage& row) {
            return row.id == id;
        });
    if (found == retained_ws_.messages.end() ||
        found->outcome != LiveWsOutcome::in_flight || message.id != id)
        throw ProjectError{};
    *found = project_.update_live_ws(message);
}

LiveWsSnapshot LiveHistory::ws_snapshot() const {
    std::lock_guard guard{mutex_};
    return retained_ws_;
}

ProxyRuleState LiveHistory::proxy_rules() const {
    std::lock_guard guard{mutex_};
    return project_.proxy_rules();
}

bool LiveHistory::set_proxy_rules(ProxyRuleState& state, std::string encoded) {
    std::lock_guard guard{mutex_};
    return project_.set_proxy_rules(state, std::move(encoded));
}

bool LiveHistory::undo_proxy_rules(ProxyRuleState& state) {
    std::lock_guard guard{mutex_};
    return project_.undo_proxy_rules(state);
}

bool LiveHistory::redo_proxy_rules(ProxyRuleState& state) {
    std::lock_guard guard{mutex_};
    return project_.redo_proxy_rules(state);
}

LiveExchange& LiveHistory::find_open(std::uint64_t id) {
    const auto row = std::find_if(retained_.rows.begin(), retained_.rows.end(),
                                  [id](const LiveExchange& item) { return item.id == id; });
    if (row == retained_.rows.end() || row->outcome != LiveOutcome::in_flight)
        throw ProjectError{};
    return *row;
}

std::uint64_t LiveHistory::start(LiveExchangeStart request) {
    std::lock_guard guard{mutex_};
    if (request.project_id != project_.id() || request.generation != generation_)
        throw ProjectError{};
    auto admitted = project_.begin_live(std::move(request), capacity_);
    for (const auto evicted_id : admitted.evicted_ids) {
        const auto prior = std::find_if(retained_.rows.begin(), retained_.rows.end(),
                                        [evicted_id](const LiveExchange& row) {
                                            return row.id == evicted_id;
                                        });
        if (prior != retained_.rows.end())
            retained_.rows.erase(prior);
        const auto first_ws = std::remove_if(retained_ws_.messages.begin(),
            retained_ws_.messages.end(), [evicted_id](const LiveWsMessage& row) {
                return row.exchange_id == evicted_id;
            });
        retained_ws_.evicted += static_cast<std::size_t>(
            retained_ws_.messages.end() - first_ws);
        retained_ws_.messages.erase(first_ws, retained_ws_.messages.end());
    }
    retained_.evicted = admitted.evicted_total;
    const auto id = admitted.row.id;
    retained_.rows.push_back(std::move(admitted.row));
    return id;
}

void LiveHistory::origin_negotiated(std::uint64_t id, LiveHopProtocol protocol,
                                    std::uint32_t stream_id,
                                    LiveNormalization normalization) {
    std::lock_guard guard{mutex_};
    auto& row = find_open(id);
    if (row.start.protocol != "HTTP/2" ||
        protocol == LiveHopProtocol::unknown ||
        row.start.origin_protocol != LiveHopProtocol::unknown ||
        row.transmitted_request || row.received_response || row.delivered_response)
        throw ProjectError{};
    auto proposed = row;
    proposed.start.origin_protocol = protocol;
    proposed.start.origin_stream_id = stream_id;
    proposed.start.normalization = normalization;
    row = project_.update_live(proposed);
}

void LiveHistory::request_transmitted(std::uint64_t id, LiveRequest request) {
    std::lock_guard guard{mutex_};
    auto& row = find_open(id);
    auto proposed = row;
    proposed.transmitted_request = std::move(request);
    row = project_.update_live(proposed);
}

void LiveHistory::request_observed(std::uint64_t id, LiveBody body) {
    std::lock_guard guard{mutex_};
    auto& row = find_open(id);
    auto proposed = row;
    proposed.start.original_request.body = std::move(body);
    row = project_.update_live(proposed);
}

void LiveHistory::response_received(std::uint64_t id, LiveResponse response) {
    std::lock_guard guard{mutex_};
    auto& row = find_open(id);
    auto proposed = row;
    proposed.received_response = std::move(response);
    row = project_.update_live(proposed);
}

void LiveHistory::response_delivered(std::uint64_t id, LiveResponse response) {
    std::lock_guard guard{mutex_};
    auto& row = find_open(id);
    auto proposed = row;
    proposed.delivered_response = std::move(response);
    row = project_.update_live(proposed);
}

void LiveHistory::mark_response_capture_excluded(std::uint64_t id) {
    std::lock_guard guard{mutex_};
    auto& row = find_open(id);
    auto proposed = row;
    proposed.response_capture_excluded = true;
    row = project_.update_live(proposed);
}

void LiveHistory::finish(std::uint64_t id, LiveOutcome outcome,
                         std::optional<double> duration_ms) {
    std::lock_guard guard{mutex_};
    if (outcome == LiveOutcome::in_flight)
        throw ProjectError{};
    auto& row = find_open(id);
    auto proposed = row;
    proposed.outcome = outcome;
    proposed.duration_ms = duration_ms;
    row = project_.update_live(proposed);
}

LiveSnapshot LiveHistory::snapshot(const Filter& filter) const {
    std::lock_guard guard{mutex_};
    if (!filter)
        return retained_;
    LiveSnapshot selected;
    selected.evicted = retained_.evicted;
    for (const auto& row : retained_.rows) {
        if (filter(row))
            selected.rows.push_back(row);
    }
    return selected;
}

void LiveHistory::recover_inflight() {
    std::lock_guard guard{mutex_};
    for (auto& message : retained_ws_.messages) {
        if (message.outcome == LiveWsOutcome::in_flight) {
            auto proposed = message;
            proposed.outcome = LiveWsOutcome::incomplete;
            message = project_.update_live_ws(proposed);
        }
    }
    for (auto& row : retained_.rows) {
        if (row.outcome == LiveOutcome::in_flight) {
            auto proposed = row;
            proposed.outcome = LiveOutcome::incomplete;
            row = project_.update_live(proposed);
        }
    }
}

LiveRevision LiveHistory::freeze() {
    std::lock_guard guard{mutex_};
    if (std::any_of(retained_.rows.begin(), retained_.rows.end(),
                    [](const LiveExchange& row) {
                        return row.outcome == LiveOutcome::in_flight;
                    }))
        throw ProjectError{};
    return project_.save_live(retained_);
}

Project::ReplayIntentResult LiveHistory::reserve_replay_intent(
    std::string_view command_id, std::uint64_t source_id) {
    std::lock_guard guard{mutex_};
    return project_.reserve_replay_intent(command_id, source_id);
}

std::optional<Project::ReplayIntentReceipt> LiveHistory::replay_intent(
    std::string_view command_id) const {
    std::lock_guard guard{mutex_};
    return project_.replay_intent(command_id);
}

} // namespace mapp
