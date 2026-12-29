#pragma once

#include "mapp/result.hpp"

#include <compare>
#include <cstddef>
#include <optional>
#include <vector>

namespace mapp {
struct LinePair {
    std::size_t left, right; // One-based ordinals.
    auto operator<=>(const LinePair&) const = default;
};
using Alignment = std::vector<LinePair>;

enum class Tie { first, last };

struct ExactAlignment {
    // All possible pairs grouped by their position in an optimum, in lexical order.
    // A singleton group is forced. Pairs absent from every group are excluded.
    std::vector<Alignment> choices;

    [[nodiscard]] Alignment forced() const;
    [[nodiscard]] Alignment choose(Tie tie = Tie::first) const;
};

// Requires canonical Lines v1 sources. Missing input or an over-budget table
// returns nullopt. A present result with no groups is an exact zero optimum.
[[nodiscard]] std::optional<ExactAlignment> align_lines(const Source& left, const Source& right);
} // namespace mapp
