#include "explain.hpp"
#include "mapp/detail/classify.hpp"

#include <iostream>
#include <sstream>
#include <string_view>

namespace {
using namespace mapp;

ExactAlignment compare(std::string_view a, std::string_view b) {
    return align_lines(locate_lines(Side::left, a), locate_lines(Side::right, b)).value();
}

bool switching() {
    const auto a = locate_lines(Side::left, "a");
    const auto b = locate_lines(Side::right, "a\nA");
    const auto original = align_lines(a, b).value();
    // Test-only relation on this alphabet. Keep original text and ordinals.
    detail::Equality* folded = [](std::string_view x, std::string_view y) {
        return x == y || (x == "a" && y == "A") || (x == "A" && y == "a");
    };
    const auto loose = std::get<ExactAlignment>(detail::classify(a, b, *folded));
    const auto restored = align_lines(a, b).value();
    const Alignment first{{1, 1}}, second{{1, 2}};
    if (original.forced() != first || !original.optional_pairs().empty() ||
        original.choices.size() != 1 || loose.choices.size() != 1 || !loose.forced().empty() ||
        loose.optional_pairs() != Alignment{{1, 1}, {1, 2}} || loose.alternative() != second ||
        loose.explain({1, 1}).classification != Match::optional ||
        loose.explain({1, 1}).excluding != second || restored.choices != original.choices ||
        restored.explain({1, 1}).classification != Match::forced ||
        restored.explain({1, 2}).classification != Match::excluded || restored.alternative() ||
        b->at(1).text != "A")
        return false;
    // The suffix optimum must use the new rule too, even when it changes length.
    const auto x = locate_lines(Side::left, "b\na");
    const auto y = locate_lines(Side::right, "b\nA");
    const auto longer = std::get<ExactAlignment>(detail::classify(x, y, *folded));
    if (longer.forced() != Alignment{{1, 1}, {2, 2}} || !longer.optional_pairs().empty() ||
        align_lines(x, y).value().forced() != first)
        return false;
    std::cout << "Retained 1 throughout. Required (1,1) -> none -> (1,1). "
                 "Only folded equality allows both (1,1) and (1,2).\n";
    return true;
}

bool delivery() {
    const auto result = compare("standard\nstandard\nexpress\n", "standard\nexpress\n");
    const Alignment first{{1, 1}, {3, 2}}, second{{2, 1}, {3, 2}};
    const auto required = result.explain({3, 2});
    const auto one = result.explain({1, 1});
    const auto two = result.explain({2, 1});
    const auto excluded = result.explain({1, 2});
    if (result.choose() != first || result.alternative() != second ||
        result.alternative(Tie::last) != first || result.forced() != Alignment{{3, 2}} ||
        result.optional_pairs() != Alignment{{1, 1}, {2, 1}} ||
        required.classification != Match::forced || required.including != first ||
        required.excluding != Alignment{{1, 1}} || one.classification != Match::optional ||
        one.including != first || one.excluding != second ||
        two.classification != Match::optional || two.including != second ||
        two.excluding != first || excluded.classification != Match::excluded ||
        excluded.including || excluded.excluding != first) {
        return false;
    }
    std::ostringstream out;
    cli::write_explanation(out, result);
    std::cout << out.str();
    return out.str() == "Chosen (1,1) (3,2)\nRequired (3,2)\nOptional (1,1) (2,1)\n"
                        "Alternative (2,1) (3,2)\n"
                        "Forbidding any one required pair reduces the optimum from 2 to 1.\n";
}
} // namespace

int main() {
    using namespace mapp;
    if (!switching() || !delivery() || compare("", "").alternative() ||
        compare("a", "a").alternative()) {
        std::cerr << "Unexpected delivery, empty or unique explanation\n";
        return 1;
    }
    const auto repeated = compare("x\nx\nx\nx\nx", "x\nx\nx");
    const auto middle = repeated.explain({3, 2});
    if (middle.classification != Match::optional ||
        middle.including != Alignment{{1, 1}, {3, 2}, {4, 3}} ||
        middle.excluding != Alignment{{1, 1}, {2, 2}, {3, 3}} ||
        repeated.explain({5, 1}).classification != Match::excluded) {
        std::cerr << "An interior optional pair needs compatible neighbors on both sides\n";
        return 1;
    }
}
