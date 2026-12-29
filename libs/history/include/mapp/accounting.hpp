#pragma once

#include "mapp/history.hpp"

#include <string>

namespace mapp {
struct Accounting {
    std::size_t total, invalid, oversize, excluded, admitted, evicted, retained, hidden, visible;
    bool operator==(const Accounting&) const = default;
};

// Unit charges, applied in source order. The returned snapshot owns only retained data.
[[nodiscard]] har::Snapshot freeze_bounded(const har::Snapshot& source, std::size_t capacity);
[[nodiscard]] Accounting account(const har::Snapshot& snapshot, const History::Filter& filter = {});
[[nodiscard]] std::string explain(const Accounting& view);
} // namespace mapp
