#pragma once

#include "mapp/alignment.hpp"

#include <string_view>

namespace mapp::detail {
// Internal engine seam. Both passes use the same fixed relation on original
// occurrences. Public Lines v1 always selects equal_lines.
using Equality = bool(std::string_view, std::string_view);
[[nodiscard]] AlignmentResult classify(const Source& left, const Source& right, Equality& equal,
                                       ComparisonLimits limits = {}, std::stop_token stop = {});
} // namespace mapp::detail
