#include "mapp/accounting.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace mapp {
namespace {
std::size_t sum(std::size_t a, std::size_t b) {
    if (b > std::numeric_limits<std::size_t>::max() - a)
        throw std::overflow_error("History count overflow");
    return a + b;
}
} // namespace

har::Snapshot freeze_bounded(const har::Snapshot& source, std::size_t capacity) {
    History queue(capacity);
    har::Snapshot frozen;
    frozen.policy = source.policy;
    frozen.skipped = source.skipped;
    for (const auto& row : source.rows) {
        if (!queue.append(row))
            frozen.skipped.push_back({row.ordinal, har::Reason::oversize});
    }
    if (queue.rejected())
        std::ranges::sort(frozen.skipped, {}, &har::Rejection::ordinal);
    frozen.evicted = sum(source.evicted, queue.evicted());
    for (const auto& item : queue.retained()) {
        frozen.rows.push_back(item.record);
        frozen.route_ordinals[item.record.route].push_back(item.record.ordinal);
    }
    return frozen;
}

Accounting account(const har::Snapshot& snapshot, const History::Filter& filter) {
    Accounting result{};
    for (auto skipped : snapshot.skipped) {
        switch (skipped.reason) {
        case har::Reason::invalid:
            ++result.invalid;
            break;
        case har::Reason::oversize:
            ++result.oversize;
            break;
        case har::Reason::excluded:
            ++result.excluded;
            break;
        }
    }
    result.evicted = snapshot.evicted;
    result.retained = snapshot.rows.size();
    result.admitted = sum(result.evicted, result.retained);
    result.total = sum(result.admitted, snapshot.skipped.size());
    for (const auto& row : snapshot.rows) {
        if (!filter || filter(row))
            ++result.visible;
    }
    result.hidden = result.retained - result.visible;
    return result;
}

std::string explain(const Accounting& view) {
    using std::to_string;
    return "total " + to_string(view.total) + " | invalid " + to_string(view.invalid) +
           " | oversize " + to_string(view.oversize) + " | excluded " + to_string(view.excluded) +
           " | admitted " + to_string(view.admitted) + " | evicted " + to_string(view.evicted) +
           " | retained " + to_string(view.retained) + " | hidden " + to_string(view.hidden) +
           " | visible " + to_string(view.visible);
}
} // namespace mapp
