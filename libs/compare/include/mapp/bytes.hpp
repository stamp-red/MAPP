#pragma once

#include "mapp/outcome.hpp"

#include <cstddef>
#include <optional>
#include <stop_token>
#include <string_view>
#include <vector>

namespace mapp {
// Borrow independently approved octets for this call only. Use Record::original_bytes()
// for saved bodies. An absent view is unavailable, even when display text exists.
struct PreservedInput {
    std::optional<std::string_view> bytes;
};

enum class ByteSpanKind {
    changed,
    left_only,
    right_only,
    left_unavailable,
    right_unavailable,
    both_unavailable,
    unexamined
};

struct ByteSpan {
    std::size_t begin;
    std::optional<std::size_t> end; // Exclusive. Unknown only for an unavailable source.
    ByteSpanKind kind;
    bool operator==(const ByteSpan&) const = default;
};

struct ByteComparison {
    static constexpr std::string_view profile = "preserved-bytes-v1";
    std::optional<std::size_t> left_size, right_size;
    Outcome outcome;
    std::vector<ByteSpan> spans;
};

// One work unit per offset in the longer input, including its one-sided tail.
// Only exact comparisons contain differences. No input data survives the call.
[[nodiscard]] ByteComparison compare_bytes(PreservedInput left, PreservedInput right,
                                           std::size_t max_offsets = 1'048'576,
                                           std::stop_token stop = {});
} // namespace mapp
