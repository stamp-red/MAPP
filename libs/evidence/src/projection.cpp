#include "mapp/projection.hpp"
#include "mapp/har.hpp"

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
} // namespace mapp::evidence
