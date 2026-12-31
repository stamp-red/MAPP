#include "mapp/history_layout.hpp"

#include <array>
#include <charconv>

namespace mapp {
namespace {
constexpr std::array<std::string_view, history_column_count> keys{
    "ordinal", "route", "text", "method", "status", "start", "duration"};

std::optional<HistoryColumn> column_from_key(std::string_view key) {
    for (int i = 0; i < history_column_count; ++i)
        if (key == keys[i])
            return static_cast<HistoryColumn>(i);
    return {};
}
std::vector<std::string_view> split(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    do {
        auto next = text.find(separator);
        parts.push_back(text.substr(0, next));
        if (next == std::string_view::npos)
            break;
        text.remove_prefix(next + 1);
    } while (true);
    return parts;
}
std::optional<int> width(std::string_view field) {
    if (field.empty() || (field.size() > 1 && field.front() == '0'))
        return {};
    int n = 0;
    auto end = field.data() + field.size();
    auto converted = std::from_chars(field.data(), end, n);
    if (converted.ec != std::errc{} || converted.ptr != end || n < min_history_width ||
        n > max_history_width)
        return {};
    return n;
}
} // namespace

std::string_view history_column_key(HistoryColumn column) {
    const auto i = static_cast<unsigned>(column);
    return i < keys.size() ? keys[i] : "";
}
HistoryLayout default_history_layout() {
    using C = HistoryColumn;
    return {{{C::ordinal, 74, true, false},
             {C::route, 180, true, false},
             {C::text, 100, true, false},
             {C::method, 90, false, false},
             {C::status, 80, false, false},
             {C::start, 220, false, false},
             {C::duration, 110, false, false}},
            {}};
}
std::optional<HistoryLayout> parse_history_layout(std::string_view text) {
    if (text.size() > 2048)
        return {};
    auto parts = split(text, ';');
    if (parts.size() != 3 || parts[0] != "v1")
        return {};
    auto columns = split(parts[1], ',');
    if (columns.size() != history_column_count)
        return {};
    std::array<bool, history_column_count> seen{};
    HistoryLayout result;
    bool visible_main = false, ordinal_visible = false;
    for (auto column : columns) {
        auto fields = split(column, ':');
        if (fields.size() != 4)
            return {};
        auto id = column_from_key(fields[0]);
        auto px = width(fields[1]);
        if (!id || !px || seen[static_cast<unsigned>(*id)] ||
            (fields[2] != "0" && fields[2] != "1") || (fields[3] != "0" && fields[3] != "1"))
            return {};
        const bool visible = fields[2] == "1", pinned = fields[3] == "1";
        if (pinned && !visible)
            return {};
        if (visible && !pinned)
            visible_main = true;
        if (*id == HistoryColumn::ordinal)
            ordinal_visible = visible;
        seen[static_cast<unsigned>(*id)] = true;
        result.columns.push_back({*id, *px, visible, pinned});
    }
    if (!visible_main || !ordinal_visible)
        return {};
    if (!parts[2].empty()) {
        auto sort = split(parts[2], ',');
        if (sort.size() > history_column_count)
            return {};
        seen.fill(false);
        for (auto key : sort) {
            auto fields = split(key, ':');
            if (fields.size() != 2)
                return {};
            auto id = column_from_key(fields[0]);
            if (!id || seen[static_cast<unsigned>(*id)] ||
                (fields[1] != "asc" && fields[1] != "desc"))
                return {};
            seen[static_cast<unsigned>(*id)] = true;
            result.sort.push_back({*id, fields[1] == "desc"});
        }
    }
    return result;
}
std::string encode_history_layout(const HistoryLayout& layout) {
    std::string result = "v1;";
    for (const auto& column : layout.columns) {
        if (result.back() != ';')
            result += ',';
        result += history_column_key(column.column);
        result += ':' + std::to_string(column.width);
        result += column.visible ? ":1" : ":0";
        result += column.pinned ? ":1" : ":0";
    }
    result += ';';
    for (const auto& sort : layout.sort) {
        if (result.back() != ';')
            result += ',';
        result += history_column_key(sort.column);
        result += sort.descending ? ":desc" : ":asc";
    }
    return result;
}
} // namespace mapp
