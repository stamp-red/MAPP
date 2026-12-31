#pragma once

#include "mapp/bytes.hpp"
#include "mapp/http_fields.hpp"
#include "mapp/input.hpp"
#include "mapp/profile.hpp"
#include "mapp/profiles.hpp"

namespace mapp {
// Text is an available saved value, including the empty string. Original bytes and
// field selections never acquire text semantics implicitly.
using ProfileInput = std::variant<std::string_view, PreservedInput, FieldSelection>;
using ProfileComparison = std::variant<ProfileProblem, InputFailure, AlignmentResult, ValueResult,
                                       ByteComparison, FieldComparison>;

// Resolve the contract on both sides before running any comparison.
[[nodiscard]] ProfileComparison compare_pinned(ProfilePin pin, ProfileInput left,
                                               ProfileInput right);
} // namespace mapp
