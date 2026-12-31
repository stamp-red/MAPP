#pragma once

#include "mapp/outcome.hpp"
#include "mapp/saved_field.hpp"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mapp {
struct FieldSelection {
    std::span<const har::Field> request, response;
};

enum class FieldSection { request, response };

struct FieldOrigin {
    std::size_t position; // One-based position in the original header array.
    har::FieldState state;
    bool operator==(const FieldOrigin&) const = default;
};

struct FieldRow {
    FieldSection section;
    std::string name;                       // ASCII lowercase.
    std::size_t occurrence;                 // One-based among selections of this name and section.
    std::optional<FieldOrigin> left, right; // Absent if there is no corresponding selection.
    Outcome outcome;
};

struct FieldComparison {
    static constexpr std::string_view profile = "http-fields-v1";
    std::vector<FieldRow> rows;
    Summary summary; // Differences index rows, even when the overall outcome is incomplete.
};

// Supply the approved saved sequences in increasing source position per section.
// Every selection is required. The result owns its names and never retains values.
[[nodiscard]] FieldComparison compare_fields(FieldSelection left, FieldSelection right);
} // namespace mapp
