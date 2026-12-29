#include "mapp/alignment.hpp"

#include <iostream>
#include <limits>
#include <string_view>

namespace {
using namespace mapp;

bool stopped(const AlignmentResult& result, Incomplete reason) {
    auto error = std::get_if<Incomplete>(&result);
    return error && *error == reason;
}

bool both_orders(std::string_view input, std::string_view other, ComparisonLimits limits,
                 std::optional<Incomplete> reason = std::nullopt) {
    auto check = [&](auto a, auto b) {
        auto result =
            compare_lines(locate_lines(Side::left, a), locate_lines(Side::right, b), limits);
        return reason ? stopped(result, *reason) : std::holds_alternative<ExactAlignment>(result);
    };
    return check(input, other) && check(other, input);
}
} // namespace

int main() {
    using namespace mapp;
    ComparisonLimits bytes;
    bytes.max_bytes = 4;
    if (!both_orders("a\r\n", "", bytes) || !both_orders("\u00e9\r\n", "", bytes) ||
        !both_orders("\u00e9\r\nx", "", bytes, Incomplete::byte_limit) ||
        !both_orders("abc\r\n", "", bytes, Incomplete::byte_limit)) {
        std::cerr << "Count original UTF-8 bytes and full terminators per side\n";
        return 1;
    }
    ComparisonLimits lines;
    lines.max_lines = 2;
    if (!both_orders("\n", "", lines) || !both_orders("\n\n", "\n\n", lines) ||
        !both_orders("\n\nz", "", lines, Incomplete::line_limit)) {
        std::cerr << "Count every occurrence, including empty lines\n";
        return 1;
    }
    ComparisonLimits cells;
    cells.max_cells = 6;
    if (!both_orders("\n\n\n\n", "", cells) || !both_orders("a\nb", "b", cells) ||
        !both_orders("\n\n\n\n\n\n", "", cells, Incomplete::cell_limit) ||
        !both_orders("a\nb", "a\nb", cells, Incomplete::cell_limit) ||
        !both_orders("", "", {0, 0, 0}, Incomplete::cell_limit) ||
        !both_orders("", "", {0, 0, 1}) ||
        !both_orders("a", "a", {1, 1, std::numeric_limits<std::size_t>::max()})) {
        std::cerr << "Include the boundary row and column in the work limit\n";
        return 1;
    }

    auto left = locate_lines(Side::left, "a");
    auto right = locate_lines(Side::right, "a");
    auto result = compare_lines(left, right);
    if (std::get<ExactAlignment>(result).choose() != Alignment{{1, 1}}) {
        return 1;
    }
    std::stop_source cancel;
    cancel.request_stop();
    result = compare_lines(left, right, {}, cancel.get_token());
    if (!stopped(result, Incomplete::cancelled) ||
        !stopped(compare_lines(left, right, {0, 0, 0}, cancel.get_token()),
                 Incomplete::cancelled) ||
        !stopped(compare_lines(left, std::nullopt), Incomplete::missing_input) ||
        !std::holds_alternative<ExactAlignment>(compare_lines(left, right))) {
        std::cerr << "An interrupted comparison must replace all earlier evidence\n";
        return 1;
    }
}
