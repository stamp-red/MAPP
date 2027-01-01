#include "mapp/projection.hpp"
#include "mapp/har.hpp"

#include <algorithm>
#include <utility>

namespace mapp::evidence {
RecipientText RecipientText::saved(const har::Record& row, Disclosure decision) {
    if (row.representation() == har::BodyRepresentation::unavailable)
        return {std::nullopt, decision};
    // Lines v1 uses saved text. Never fall back to original bytes, route or other metadata.
    return {row.text, decision};
}

std::optional<std::string_view> RecipientText::approved() const noexcept {
    return decision == Disclosure::include ? text : std::nullopt;
}

const Occurrence* LineProjection::resolve(OccurrenceId id) const& noexcept {
    if (id.side != Side::left && id.side != Side::right)
        return nullptr;
    const auto& lines = id.side == Side::left ? left : right;
    if (!id.ordinal || id.ordinal > lines.size())
        return nullptr;
    const auto& line = lines[id.ordinal - 1];
    return line.id == id ? &line : nullptr;
}

std::variant<LineProjection, SerializeError> project_lines(const FrozenSelection& selection) {
    const ApprovedLines approved{selection.left.approved(), selection.right.approved(),
                                 selection.commentary.approved(), selection.profile};
    if (selection.commentary.decision == Disclosure::include && !approved.reviewed_commentary)
        return SerializeError::missing_input;
    auto serialized = serialize(approved);
    if (const auto* error = std::get_if<SerializeError>(&serialized))
        return *error;

    // Serialization already checked the complete UTF-8 sequences and their bounds.
    // Rebuild local coordinates without copying project ordinals or revision numbers.
    return LineProjection{std::get<SerializedBundle>(std::move(serialized)),
                          *locate_lines(Side::left, approved.left),
                          *locate_lines(Side::right, approved.right)};
}

LineExport export_lines(const FrozenSelection& selection, ExportMode mode) {
    if (mode != ExportMode::reproducible && mode != ExportMode::summary)
        return SerializeError::unsupported_mode;
    auto projection = project_lines(selection);
    const auto commentary = selection.commentary.approved();
    std::string text = "MAPP summary · Lines v1\n";
    if (const auto* error = std::get_if<SerializeError>(&projection)) {
        // A requested but unavailable note is an error in both modes.
        if (*error != SerializeError::missing_input ||
            (selection.commentary.decision == Disclosure::include && !commentary))
            return *error;
        const bool left = selection.left.approved().has_value();
        const bool right = selection.right.approved().has_value();
        const SummaryOnly limitation{
            left    ? "Only a summary is available. The approved right sequence is missing."
            : right ? "Only a summary is available. The approved left sequence is missing."
                    : "Only a summary is available. Both approved sequences are missing."};
        if (mode == ExportMode::reproducible)
            return limitation;
        text += limitation.reason;
        text += "\nIndependent recomputation requires both complete sequences.\n"
                "completion incomplete\nconclusion unknown\n";
    } else {
        auto& projected = std::get<LineProjection>(projection);
        if (mode == ExportMode::reproducible)
            return std::move(projected);
        // Reuse the result calculated from approved inputs. No caller-supplied
        // verdict, private counts or sequence bytes enter the summary.
        const auto& bundle = projected.bundle;
        const auto result = std::ranges::find(bundle.members, "result.txt", &BundleMember::name);
        if (result == bundle.members.end())
            return SerializeError::incomplete_comparison;
        text += "Independent recomputation is unavailable. This summary excludes both sequences.\n";
        text.append(bundle.bytes, result->offset, result->size);
    }
    if (commentary) {
        text += "\nReviewed commentary\n";
        text += *commentary;
    }
    return LineSummary{std::move(text)};
}
} // namespace mapp::evidence
