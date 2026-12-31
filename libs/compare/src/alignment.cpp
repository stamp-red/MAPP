#include "mapp/alignment.hpp"
#include "mapp/detail/classify.hpp"
#include "mapp/lines.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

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

Alignment ExactAlignment::optional_pairs() const {
    Alignment pairs;
    for (const auto& group : choices) {
        if (group.size() > 1) {
            pairs.insert(pairs.end(), group.begin(), group.end());
        }
    }
    return pairs;
}

std::optional<Alignment> ExactAlignment::alternative(Tie chosen) const {
    if (std::none_of(choices.begin(), choices.end(), [](const auto& g) { return g.size() > 1; })) {
        return std::nullopt;
    }
    return choose(chosen == Tie::first ? Tie::last : Tie::first);
}

namespace {
bool before(LinePair a, LinePair b) {
    return a.left < b.left && a.right < b.right;
}

template <typename Iterator, typename Predicate>
LinePair select_pair(Iterator first, Iterator last, Predicate compatible) {
    const auto found = std::find_if(first, last, compatible);
    if (found == last) {
        throw std::logic_error("No compatible pair at this rank");
    }
    return *found;
}
} // namespace

Alignment ExactAlignment::choose(Tie tie) const {
    Alignment result;
    result.reserve(choices.size());
    for (const auto& group : choices) {
        // Every possible next pair already has a full optimal suffix.
        auto compatible = [&](LinePair pair) {
            return result.empty() || before(result.back(), pair);
        };
        result.push_back(tie == Tie::first ? select_pair(group.begin(), group.end(), compatible)
                                           : select_pair(group.rbegin(), group.rend(), compatible));
    }
    return result;
}

PairEvidence ExactAlignment::explain(LinePair pair) const {
    for (std::size_t rank = 0; rank < choices.size(); ++rank) {
        const auto& group = choices[rank];
        if (!std::binary_search(group.begin(), group.end(), pair)) {
            continue;
        }
        if (group.size() == 1) {
            // Every optimum contains this pair. Erasing it attains the upper bound k-1.
            auto full = choose();
            auto shorter = full;
            shorter.erase(shorter.begin() + static_cast<Alignment::difference_type>(rank));
            return {Match::forced, std::move(full), std::move(shorter)};
        }

        // A pair in the middle may appear in neither extreme tie choice.
        // Anchor it at its rank and extend in both directions.
        auto through = [&](LinePair anchor) {
            Alignment path(choices.size());
            path[rank] = anchor;
            for (auto i = rank; i > 0; --i) {
                const auto& prev = choices[i - 1];
                path[i - 1] = select_pair(prev.begin(), prev.end(),
                                          [&](LinePair p) { return before(p, path[i]); });
            }
            for (auto i = rank + 1; i < path.size(); ++i) {
                const auto& next = choices[i];
                path[i] = select_pair(next.begin(), next.end(),
                                      [&](LinePair p) { return before(path[i - 1], p); });
            }
            return path;
        };
        auto other = group.front() == pair ? group.back() : group.front();
        return {Match::optional, through(pair), through(other)};
    }
    return {Match::excluded, std::nullopt, choose()};
}

namespace {
bool exceeds_bytes(const std::vector<Occurrence>& lines, std::size_t remaining) {
    for (const auto& line : lines) {
        const std::size_t ending = line.ending == Ending::none ? 0
                                   : line.ending == Ending::lf ? 1
                                                               : 2;
        if (line.text.size() > remaining || ending > remaining - line.text.size()) {
            return true;
        }
        remaining -= line.text.size() + ending;
    }
    return false;
}

constexpr bool fits_table(std::size_t m, std::size_t n, std::size_t limit) {
    // Both additions must be safe before division checks the product.
    return m < limit && n < limit && m + 1 <= limit / (n + 1);
}
constexpr auto largest = std::numeric_limits<std::size_t>::max();
static_assert(!fits_table(largest, 0, largest) && !fits_table(0, largest, largest));
static_assert(!fits_table(largest / 2, 1, largest) && fits_table(largest / 2 - 1, 1, largest));
} // namespace

AlignmentResult compare_lines(const Source& left, const Source& right, ComparisonLimits limits,
                              std::stop_token stop) {
    return detail::classify(left, right, equal_lines, limits, stop);
}

AlignmentResult detail::classify(const Source& left, const Source& right, Equality& relation,
                                 ComparisonLimits limits, std::stop_token stop) {
    if (stop.stop_requested()) {
        return Incomplete::cancelled;
    }
    if (!left || !right) {
        return Incomplete::missing_input;
    }
    const auto m = left->size(), n = right->size();
    if (m > limits.max_lines || n > limits.max_lines) {
        return Incomplete::line_limit;
    }
    if (exceeds_bytes(*left, limits.max_bytes) || exceeds_bytes(*right, limits.max_bytes)) {
        return Incomplete::byte_limit;
    }
    const auto capacity = std::vector<std::size_t>().max_size();
    if (!fits_table(m, n, std::min(capacity, limits.max_cells))) {
        return Incomplete::cell_limit;
    }
    if (stop.stop_requested()) {
        return Incomplete::cancelled;
    }

    // suffix[i,j] is the optimum after skipping i left and j right lines.
    const auto width = n + 1;
    std::vector<std::size_t> suffix((m + 1) * width);
    auto equal = [&](std::size_t i, std::size_t j) {
        return relation((*left)[i].text, (*right)[j].text);
    };
    for (auto i = m; i-- > 0;) {
        if (stop.stop_requested()) {
            return Incomplete::cancelled;
        }
        for (auto j = n; j-- > 0;) {
            if (j % 256 == 0 && stop.stop_requested()) {
                return Incomplete::cancelled;
            }
            const auto p = i * width + j;
            suffix[p] = equal(i, j) ? 1 + suffix[p + width + 1]
                                    : std::max(suffix[p + width], suffix[p + 1]);
        }
    }

    ExactAlignment result;
    result.choices.resize(suffix[0]);
    std::vector<std::size_t> prefix(width);
    for (std::size_t i = 0; i < m; ++i) {
        if (stop.stop_requested()) {
            return Incomplete::cancelled;
        }
        std::size_t diagonal = 0;
        for (std::size_t j = 0; j < n; ++j) {
            if (j % 256 == 0 && stop.stop_requested()) {
                return Incomplete::cancelled;
            }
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
    if (stop.stop_requested()) {
        return Incomplete::cancelled;
    }
    return result;
}

std::optional<ExactAlignment> align_lines(const Source& left, const Source& right) {
    auto result = compare_lines(left, right);
    if (auto* exact = std::get_if<ExactAlignment>(&result)) {
        return std::move(*exact);
    }
    return std::nullopt;
}
} // namespace mapp
