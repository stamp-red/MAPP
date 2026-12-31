#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mapp {

// Stable logical IDs, not Qt header indices or user/project content.
enum class HistoryColumn : std::uint8_t { ordinal, route, text, method, status, start, duration };
inline constexpr int history_column_count = 7;
inline constexpr int min_history_width = 24;
inline constexpr int max_history_width = 1200;

std::string_view history_column_key(HistoryColumn column);
struct HistoryColumnLayout {
    HistoryColumn column;
    int width;
    bool visible;
    bool pinned;
    bool operator==(const HistoryColumnLayout&) const = default;
};
struct HistorySort {
    HistoryColumn column;
    bool descending;
    bool operator==(const HistorySort&) const = default;
};
struct HistoryLayout {
    std::vector<HistoryColumnLayout> columns;
    std::vector<HistorySort> sort;
    bool operator==(const HistoryLayout&) const = default;
};

HistoryLayout default_history_layout();
// The canonical, bounded v1 text contains only registry IDs and layout metadata.
std::optional<HistoryLayout> parse_history_layout(std::string_view text);
std::string encode_history_layout(const HistoryLayout& layout);
} // namespace mapp
