#include "mapp/bytes.hpp"
#include "mapp/har.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
using namespace mapp;
using enum ByteSpanKind;
using namespace std::string_view_literals;

void check(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void exact(std::string_view left, std::string_view right, std::vector<ByteSpan> expected) {
    auto result = compare_bytes({left}, {right});
    const auto decision = expected.empty() ? Decision::agree : Decision::different;
    check(result.left_size == left.size() && result.right_size == right.size(), "input sizes");
    check(result.outcome == Outcome{decision}, "exact decision");
    check(result.spans == expected, "wrong offset, extent or side");
}

void budgets() {
    for (auto right : {"abc"sv, "abX"sv, "Xbc"sv, "a"sv}) {
        auto shortfall = compare_bytes({"abc"sv}, {right}, 2);
        check(shortfall.outcome == Outcome{Incomplete::byte_limit} &&
                  shortfall.spans == std::vector<ByteSpan>{{0, 3, unexamined}} &&
                  describe(shortfall.outcome).conclusion == Conclusion::unknown,
              "insufficient work cannot decide");
        for (auto budget :
             {std::size_t{3}, std::size_t{4}, std::numeric_limits<std::size_t>::max()}) {
            auto decision = right == "abc" ? Decision::agree : Decision::different;
            check(compare_bytes({"abc"sv}, {right}, budget).outcome == Outcome{decision},
                  "inclusive budget");
        }
    }
    check(compare_bytes({""sv}, {""sv}, 0).outcome == Outcome{Decision::agree}, "empty at zero");
    check(compare_bytes({""sv}, {"x"sv}, 0).outcome == Outcome{Incomplete::byte_limit},
          "charge a one-sided tail");
    std::string full(1'048'576, 'x');
    check(compare_bytes({full}, {full}).outcome == Outcome{Decision::agree}, "default boundary");
    full.push_back('x');
    check(compare_bytes({full}, {full}).outcome == Outcome{Incomplete::byte_limit},
          "default budget exhausted");
    std::stop_source stop;
    stop.request_stop();
    auto cancelled = compare_bytes({"abc"sv}, {"abc"sv}, 3, stop.get_token());
    check(cancelled.outcome == Outcome{Incomplete::cancelled} &&
              cancelled.spans == std::vector<ByteSpan>{{0, 3, unexamined}},
          "cancelled comparison is incomplete");
}

void saved() {
    using namespace har;
    Record text{1, "GET", "delivery", 200, 1, MediaType::text_plain, BodyState::present, "Hi"};
    Record a = text, b = text;
    a.evidence = PreservedBytes{std::string("H\0i\0", 4)};
    b.evidence = PreservedBytes{std::string("H\0i\1", 4)};
    auto compare = [](const Record& l, const Record& r) {
        return compare_bytes({l.original_bytes()}, {r.original_bytes()});
    };
    auto result = compare(a, b);
    check(result.outcome == Outcome{Decision::different} &&
              result.spans == std::vector<ByteSpan>{{3, 4, changed}},
          "same printed text, different approved octets");
    check(compare(a, a).outcome == Outcome{Decision::agree}, "preserved equality");
    Record empty = text;
    empty.text.clear();
    empty.evidence = PreservedBytes{""};
    auto missing = [&](const Record& other) {
        auto left = compare(other, empty), right = compare(a, other), both = compare(other, other);
        check(!left.left_size && left.right_size == 0 &&
                  left.spans == std::vector<ByteSpan>{{0, std::nullopt, left_unavailable}},
              "unknown left extent versus present empty");
        check(right.left_size == 4 && !right.right_size &&
                  right.spans == std::vector<ByteSpan>{{0, std::nullopt, right_unavailable}},
              "unknown right extent");
        check(!both.left_size && !both.right_size &&
                  both.spans == std::vector<ByteSpan>{{0, std::nullopt, both_unavailable}},
              "both extents unknown");
        for (auto* r : {&left, &right, &both})
            check(r->outcome == Outcome{Incomplete::missing_input} &&
                      describe(r->outcome).conclusion == Conclusion::unknown,
                  "missing evidence");
    };
    missing(text);
    text.evidence = DerivedDisplay{};
    missing(text);
    for (auto state : {BodyState::unavailable, BodyState::removed, BodyState::truncated,
                       BodyState::unsupported}) {
        b.body = state;
        missing(b);
    }
    check(compare(empty, empty).outcome == Outcome{Decision::agree}, "two preserved empties");
}
} // namespace

int main() {
    exact("abc", "xbc", {{0, 1, changed}});
    exact("abc", "abx", {{2, 3, changed}});
    exact("abc", "abc", {});
    exact("", "", {});
    exact("ab", "abcd", {{2, 4, right_only}});
    exact("abcd", "ab", {{2, 4, left_only}});
    exact("abc", "ax", {{1, 2, changed}, {2, 3, left_only}});
    exact("a\0\xff"sv, "x\0\xfe"sv, {{0, 1, changed}, {2, 3, changed}});
    exact("abcdef", "aXYdeZ", {{1, 3, changed}, {5, 6, changed}});
    budgets();
    saved();
    std::cout << "Preserved bytes v1: offsets, tails, absent evidence, exact limits and "
                 "cancellation passed\n";
}
