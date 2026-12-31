#pragma once

#include "mapp/outcome.hpp"
#include "mapp/project.hpp"

namespace mapp {
struct SavedPosition {
    Revision revision;
    std::size_t ordinal;
};

struct SavedObservation {
    SavedPosition position;
    int status;
    har::BodyState body;
};

struct SavedComparison {
    SavedObservation left, right;
    Outcome status, body;
    Summary result;
};

// Both status and exact saved body text are required. No fallback to a neighboring row.
[[nodiscard]] std::optional<SavedComparison>
compare_saved(const Project& project, const SavedPosition& left, const SavedPosition& right);
} // namespace mapp
