#include "explain.hpp"

#include <iostream>
#include <sstream>
#include <string_view>

namespace {
using namespace mapp;

ExactAlignment compare(std::string_view a, std::string_view b) {
    return align_lines(locate_lines(Side::left, a), locate_lines(Side::right, b)).value();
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
    if (!delivery() || compare("", "").alternative() || compare("a", "a").alternative()) {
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
