#pragma once

#include "mapp/export_review.hpp"

namespace mapp::evidence {
enum class ObservationFormat { json, csv };

// Return a standalone copy of the selected Lines v1 occurrences. Only a
// currently approved reproducible export can supply their text. No file I/O.
[[nodiscard]] std::optional<std::string>
export_observations(ExportReview& review, const FrozenSelection& current, ObservationFormat format);
} // namespace mapp::evidence
