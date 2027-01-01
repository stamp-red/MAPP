#pragma once

#include "mapp/delivery_options.hpp"
#include "mapp/outcome.hpp"
#include "mapp/project.hpp"

#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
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

struct DeliverySample {
    int status;
    har::DeliveryOptions options;
};

struct DeliveryCase {
    std::string id;
    // Missing and duplicate positions are in the pairing. A unique position with
    // no sample means the method or reviewed route falls outside this profile.
    std::optional<DeliverySample> left{}, right{};
    Outcome status = Incomplete::missing_input, options = Incomplete::missing_input;
    std::optional<std::size_t> first_changed{}; // One-based list position.
};

struct DeliveryResult {
    static constexpr std::string_view profile = "delivery-v1";
    CasePairing pairing;
    std::vector<DeliveryCase> cases; // In the caller's expected order.
    std::size_t equal_statuses = 0, equal_lists = 0;
    Summary summary; // Difference indices 2*i and 2*i+1 identify status and list for case i.
};

[[nodiscard]] DeliveryResult compare_delivery(const Project& project, const Revision& left,
                                              const Revision& right,
                                              std::span<const std::string> expected);
} // namespace mapp
