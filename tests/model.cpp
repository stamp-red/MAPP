#include "coordinates.hpp"
#include "mapp/result.hpp"

#include <cstddef>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace mapp;

bool matches(const Occurrence& line, const Occurrence& expected, std::size_t past_last) {
    const auto display = cli::display_range(line);
    return line == expected && display.line == expected.id.ordinal && display.first_column == 1 &&
           display.past_last_column == past_last;
}

bool rejects(const std::vector<Occurrence>& lines) {
    try {
        (void)restore_lines(Side::left, lines);
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}
} // namespace

int main() {
    using namespace mapp;
    using namespace std::string_view_literals;
    static_assert(ResultV1::version == 1);
    static_assert(ResultV1::profile == "lines-v1");

    ResultV1 missing;
    missing.left = locate_lines(Side::left, std::nullopt);
    missing.right = locate_lines(Side::right, ""sv);
    const auto blank = locate_lines(Side::left, "\n"sv);
    if (missing.left || !missing.right || !missing.right->empty() || missing.retained ||
        missing.completion != Completion::incomplete || missing.conclusion != Conclusion::unknown ||
        restore_lines(Side::left, missing.left) ||
        restore_lines(Side::right, missing.right) != "" || !blank || blank->size() != 1 ||
        !matches(blank->front(), {{Side::left, 1}, 0, 0, "", Ending::lf}, 1) ||
        restore_lines(Side::left, blank) != "\n") {
        std::cerr << "Missing input, an empty file and an empty line must stay distinct.\n";
        return 1;
    }

    constexpr auto bytes = "\u00e9\r\n\u00e9\ne\u0301\U0001F600"sv;
    const auto lines = locate_lines(Side::right, bytes);
    if (!lines || lines->size() != 3 ||
        !matches((*lines)[0], {{Side::right, 1}, 0, 2, "\u00e9", Ending::crlf}, 2) ||
        !matches((*lines)[1], {{Side::right, 2}, 4, 6, "\u00e9", Ending::lf}, 2) ||
        !matches((*lines)[2], {{Side::right, 3}, 7, 14, "e\u0301\U0001F600", Ending::none}, 4) ||
        restore_lines(Side::right, lines) != bytes) {
        std::cerr << "Expected original byte offsets, distinct IDs and Unicode scalar columns.\n";
        return 1;
    }

    constexpr auto content = "\uFEFFa\0\r\r\nb\r"sv;
    if (restore_lines(Side::left, locate_lines(Side::left, content)) != content) {
        std::cerr << "BOM, embedded NUL and lone CR must survive reconstruction.\n";
        return 1;
    }

    const OccurrenceId first{Side::left, 1};
    const OccurrenceId second{Side::left, 2};
    if (!rejects({{{Side::right, 1}, 0, 1, "a", Ending::lf}}) ||
        !rejects({{second, 0, 1, "a", Ending::lf}}) || !rejects({{first, 1, 2, "a", Ending::lf}}) ||
        !rejects({{first, 0, 2, "a", Ending::lf}}) ||
        !rejects({{first, 0, 1, "a", static_cast<Ending>(99)}}) ||
        !rejects({{first, 0, 1, "\n", Ending::none}}) ||
        !rejects({{first, 0, 1, "\r", Ending::lf}}) ||
        !rejects({{first, 0, 0, "", Ending::none}}) ||
        !rejects({{first, 0, 1, "a", Ending::none}, {second, 1, 2, "b", Ending::lf}})) {
        std::cerr << "Restoration accepted inconsistent line records.\n";
        return 1;
    }

    // DIFF-01 has a hand-checked optimum of two retained occurrences.
    constexpr auto before = "standard\nstandard\nexpress\n"sv;
    constexpr auto after = "standard\nexpress\n"sv;
    const ResultV1 delivery{locate_lines(Side::left, before), locate_lines(Side::right, after),
                            Completion::exact, Conclusion::different, 2};
    if (!delivery.left || delivery.left->size() != 3 || !delivery.right ||
        delivery.right->size() != 2 || delivery.completion != Completion::exact ||
        delivery.conclusion != Conclusion::different ||
        delivery.retained != delivery.right->size() ||
        delivery.left->front().id == delivery.right->front().id ||
        restore_lines(Side::left, delivery.left) != before ||
        restore_lines(Side::right, delivery.right) != after) {
        std::cerr << "DIFF-01 must preserve both sources and its exact result.\n";
        return 1;
    }
    return 0;
}
