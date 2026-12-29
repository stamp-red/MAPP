#pragma once

#include "mapp/result.hpp"

#include <compare>
#include <cstddef>
#include <optional>
#include <stop_token>
#include <variant>
#include <vector>

namespace mapp {
struct LinePair {
    std::size_t left, right; // One-based ordinals.
    auto operator<=>(const LinePair&) const = default;
};
using Alignment = std::vector<LinePair>;

enum class Tie { first, last };
enum class Match { forced, optional, excluded };

struct PairEvidence {
    Match classification;
    std::optional<Alignment> including; // An optimum using the pair, if possible.
    Alignment excluding;                // Best attainable when the pair is forbidden.
};

struct ExactAlignment {
    // All possible pairs grouped by their position in an optimum, in lexical order.
    // A singleton group is forced. Pairs absent from every group are excluded.
    std::vector<Alignment> choices;

    [[nodiscard]] Alignment forced() const;
    [[nodiscard]] Alignment optional_pairs() const;
    [[nodiscard]] Alignment choose(Tie tie = Tie::first) const;
    [[nodiscard]] std::optional<Alignment> alternative(Tie chosen = Tie::first) const;
    [[nodiscard]] PairEvidence explain(LinePair pair) const;
};

struct ComparisonLimits {
    std::size_t max_bytes = 16 * 1024 * 1024; // Per input, including terminators.
    std::size_t max_lines = 100'000;          // Per input.
    std::size_t max_cells = 1'048'576;        // Includes the empty prefix and suffix boundaries.
};

enum class Incomplete { missing_input, byte_limit, line_limit, cell_limit, cancelled };
using AlignmentResult = std::variant<Incomplete, ExactAlignment>;

// Requires canonical Lines v1 sources. An incomplete result carries no matches.
[[nodiscard]] AlignmentResult compare_lines(const Source& left, const Source& right,
                                            ComparisonLimits limits = {},
                                            std::stop_token stop = {});

// Convenience for callers that only need an exact result under the default limits.
[[nodiscard]] std::optional<ExactAlignment> align_lines(const Source& left, const Source& right);
} // namespace mapp
