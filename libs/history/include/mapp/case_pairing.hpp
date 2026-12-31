#pragma once

#include "mapp/project.hpp"

#include <map>
#include <span>
#include <string>
#include <vector>

namespace mapp {
struct CasePair {
    std::size_t left, right;
    bool operator==(const CasePair&) const = default;
};

struct CaseOrdinals {
    std::vector<std::size_t> left, right;
    bool operator==(const CaseOrdinals&) const = default;
};

// Ordinals always refer to the two pinned revisions, even after sorting a view.
struct CasePairing {
    Revision left, right;
    std::map<std::string, CasePair> paired{};
    std::map<std::string, CaseOrdinals> missing{}, duplicate{}, unexpected{};
    CaseOrdinals unidentified{};
    bool operator==(const CasePairing&) const = default;
};

// Only an expected ID occurring exactly once on each side can form a pair.
// Invalid or repeated expectations throw std::invalid_argument.
[[nodiscard]] CasePairing pair_saved_cases(const Project& project, const Revision& left,
                                           const Revision& right,
                                           std::span<const std::string> expected);
} // namespace mapp
