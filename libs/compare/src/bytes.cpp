#include "mapp/bytes.hpp"

#include <algorithm>

namespace mapp {
ByteComparison compare_bytes(PreservedInput left, PreservedInput right, std::size_t max_offsets,
                             std::stop_token stop) {
    using enum ByteSpanKind;
    const auto& a = left.bytes;
    const auto& b = right.bytes;
    ByteComparison result{std::nullopt, std::nullopt, Incomplete::missing_input, {}};
    if (a)
        result.left_size = a->size();
    if (b)
        result.right_size = b->size();
    if (!a || !b) {
        const auto kind = a ? right_unavailable : b ? left_unavailable : both_unavailable;
        result.spans.push_back({0, std::nullopt, kind});
        return result;
    }

    const auto width = std::max(a->size(), b->size());
    const auto common = std::min(a->size(), b->size());
    // Keep partial findings private. Neither a known length difference nor an
    // equal prefix is a completed comparison if the scan cannot finish.
    auto incomplete = [&](Incomplete reason) {
        ByteComparison skipped{a->size(), b->size(), reason, {}};
        if (width)
            skipped.spans.push_back({0, width, unexamined});
        return skipped;
    };
    if (width > max_offsets)
        return incomplete(Incomplete::byte_limit);

    auto& spans = result.spans;
    for (std::size_t i = 0; i < common; ++i) {
        if (stop.stop_requested())
            return incomplete(Incomplete::cancelled);
        if ((*a)[i] == (*b)[i])
            continue;
        if (!spans.empty() && spans.back().end == i)
            spans.back().end = i + 1;
        else
            spans.push_back({i, i + 1, changed});
    }
    if (common != width)
        spans.push_back({common, width, a->size() > b->size() ? left_only : right_only});
    if (stop.stop_requested())
        return incomplete(Incomplete::cancelled);
    result.outcome = spans.empty() ? Decision::agree : Decision::different;
    return result;
}
} // namespace mapp
