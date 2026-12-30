#include "mapp/history.hpp"

#include <utility>

namespace mapp {
History::History(History&& other) {
    *this = std::move(other);
}

History& History::operator=(History&& other) noexcept {
    // Keep counters and rows together, including on the moved-from object.
    std::swap(capacity, other.capacity);
    std::swap(used, other.used);
    std::swap(removed, other.removed);
    std::swap(invalid, other.invalid);
    rows.swap(other.rows);
    return *this;
}

bool History::append(const har::Record& record, std::size_t charge) {
    if (!charge || (capacity && charge > *capacity)) {
        ++invalid;
        return false;
    }

    // Copy first so a failed allocation cannot evict older arrivals.
    rows.push_back({record, charge});
    if (capacity) {
        const auto room = *capacity - charge;
        while (used > room) {
            used -= rows.front().charge;
            rows.pop_front();
            ++removed;
        }
        used += charge;
    }
    return true;
}

void History::append(std::span<const Arrival> chunk) {
    for (const auto& arrival : chunk) {
        append(arrival.record, arrival.charge);
    }
}

std::vector<std::size_t> History::view(const Filter& filter) const {
    std::vector<std::size_t> ordinals;
    for (const auto& row : rows) {
        if (!filter || filter(row.record)) {
            ordinals.push_back(row.record.ordinal);
        }
    }
    return ordinals;
}
} // namespace mapp
