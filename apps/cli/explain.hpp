#pragma once

#include "mapp/alignment.hpp"

#include <ostream>
#include <string_view>

namespace mapp::cli {
inline void write_explanation(std::ostream& out, const ExactAlignment& result,
                              Tie tie = Tie::first) {
    auto show = [&](std::string_view label, const Alignment& pairs) {
        out << label;
        if (pairs.empty()) {
            out << " (none)";
        }
        for (auto pair : pairs) {
            out << " (" << pair.left << ',' << pair.right << ')';
        }
        out << '\n';
    };
    const auto required = result.forced();
    show("Chosen", result.choose(tie));
    show("Required", required);
    show("Optional", result.optional_pairs());
    if (const auto other = result.alternative(tie)) {
        show("Alternative", *other);
    }
    if (!required.empty()) {
        out << "Forbidding any one required pair reduces the optimum from " << result.choices.size()
            << " to " << result.choices.size() - 1 << ".\n";
    }
}
} // namespace mapp::cli
