#include "mapp/alignment.hpp"
#include "mapp/lines.hpp"

#include <algorithm>
#include <stdexcept>

namespace mapp {
Alignment ExactAlignment::forced() const {
    Alignment required;
    for (const auto& group : choices) {
        if (group.size() == 1) {
            required.push_back(group.front());
        }
    }
    return required;
}

Alignment ExactAlignment::choose(Tie tie) const {
    Alignment result;
    result.reserve(choices.size());
    for (const auto& group : choices) {
        // Every possible next pair already has a full optimal suffix.
        auto compatible = [&](LinePair pair) {
            return result.empty() ||
                   (pair.left > result.back().left && pair.right > result.back().right);
        };
        auto append = [&](auto first, auto last) {
            auto found = std::find_if(first, last, compatible);
            if (found == last) {
                throw std::logic_error("No compatible pair at this rank");
            }
            result.push_back(*found);
        };
        if (tie == Tie::first) {
            append(group.begin(), group.end());
        } else {
            append(group.rbegin(), group.rend());
        }
    }
    return result;
}

std::optional<ExactAlignment> align_lines(const Source& left, const Source& right) {
    if (!left || !right) {
        return std::nullopt;
    }
    constexpr std::size_t max_cells = 1'048'576;
    const auto m = left->size(), n = right->size();
    if (m >= max_cells || n >= max_cells || m + 1 > max_cells / (n + 1)) {
        return std::nullopt;
    }

    // suffix[i,j] is the optimum after skipping i left and j right lines.
    const auto width = n + 1;
    std::vector<std::size_t> suffix((m + 1) * width);
    auto equal = [&](std::size_t i, std::size_t j) {
        return equal_lines((*left)[i].text, (*right)[j].text);
    };
    for (auto i = m; i-- > 0;) {
        for (auto j = n; j-- > 0;) {
            const auto p = i * width + j;
            suffix[p] = equal(i, j) ? 1 + suffix[p + width + 1]
                                    : std::max(suffix[p + width], suffix[p + 1]);
        }
    }

    ExactAlignment result;
    result.choices.resize(suffix[0]);
    std::vector<std::size_t> prefix(width);
    for (std::size_t i = 0; i < m; ++i) {
        std::size_t diagonal = 0;
        for (std::size_t j = 0; j < n; ++j) {
            const auto above = prefix[j + 1];
            if (equal(i, j)) {
                // A match is possible iff optimal prefixes and suffixes joined
                // through it reach the global optimum. Its rank is then fixed.
                if (diagonal + 1 + suffix[(i + 1) * width + j + 1] == suffix[0]) {
                    result.choices[diagonal].push_back({i + 1, j + 1});
                }
                prefix[j + 1] = diagonal + 1;
            } else {
                prefix[j + 1] = std::max(prefix[j], above);
            }
            diagonal = above;
        }
    }
    return result;
}
} // namespace mapp
