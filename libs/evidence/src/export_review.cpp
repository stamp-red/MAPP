#include "mapp/export_review.hpp"
#include "comparison.hpp"

#include <utility>

namespace mapp::evidence {
namespace {
Outcome verdict(std::optional<std::string_view> left, std::optional<std::string_view> right) {
    auto measured = detail::measure(left, right);
    if (const auto* counts = std::get_if<detail::Counts>(&measured))
        return lines_outcome(counts->left, counts->right, counts->retained);
    switch (std::get<SerializeError>(measured)) {
    case SerializeError::missing_input:
        return Incomplete::missing_input;
    case SerializeError::invalid_utf8:
        return InputError::invalid_utf8;
    case SerializeError::byte_limit:
        return Incomplete::byte_limit;
    case SerializeError::line_limit:
        return Incomplete::line_limit;
    default:
        return Failure::internal;
    }
}
} // namespace

std::string ExportPreview::explanation() const {
    std::string message = "Local comparison — ";
    message += describe(local).explanation;
    message += "\nRecipient comparison — ";
    message += describe(projected).explanation;
    if (const auto* blocked = std::get_if<SummaryOnly>(&candidate)) {
        message += "\n";
        message += blocked->reason;
    } else if (!bytes()) {
        message += "\nNo export is available.";
    } else if (changed()) {
        message += "\nThe conclusion changed. Review the recipient result before approving.";
    }
    return message;
}

std::optional<std::string_view> ExportPreview::bytes() const& noexcept {
    if (const auto* result = std::get_if<LineProjection>(&candidate))
        return result->bundle.bytes;
    if (const auto* summary = std::get_if<LineSummary>(&candidate))
        return summary->text;
    return {};
}

ExportReview::Preview ExportReview::prepare(const FrozenSelection& selection, ExportMode mode) {
    invalidate();
    const auto& a = selection.left;
    const auto& b = selection.right;
    const bool supported = selection.profile == profile_pin(SavedProfile::lines_v1);
    const auto projected = supported ? verdict(a.approved(), b.approved())
                                     : Outcome{InvalidRequest::unsupported_profile};
    // A redacted field is missing from the projection. Only the local
    // comparison is allowed to see its original value.
    const auto local =
        supported && (a.decision == Disclosure::omit || b.decision == Disclosure::omit)
            ? verdict(a.text, b.text)
            : projected;
    auto next = std::make_shared<const ExportPreview>(
        ExportPreview{local, projected, export_lines(selection, mode)});
    if (next->bytes()) {
        choice = mode;
        const auto retain = [](const RecipientText& input) {
            return Selected{input.decision, std::optional<std::string>(input.approved())};
        };
        left = retain(a);
        right = retain(b);
        commentary = retain(selection.commentary);
    }
    preview = std::move(next);
    return preview;
}

void ExportReview::invalidate() noexcept {
    approved = false;
    preview.reset();
    left = {};
    right = {};
    commentary = {};
}

bool ExportReview::approve(const Preview& seen) noexcept {
    if (!preview || preview != seen || !preview->bytes())
        return false;
    approved = true;
    return true;
}

std::optional<std::string> ExportReview::approved_bytes(const FrozenSelection& current,
                                                        ExportMode mode) & {
    if (!approved)
        return {};
    if (choice != mode || current.profile != profile_pin(SavedProfile::lines_v1) ||
        !left.matches(current.left) || !right.matches(current.right) ||
        !commentary.matches(current.commentary)) {
        invalidate();
        return {};
    }
    // Withheld inputs are never retained. If the private comparison changed
    // while reviewing an incomplete summary, the reviewer must see it again.
    if (left.decision == Disclosure::omit || right.decision == Disclosure::omit) {
        const auto local = verdict(current.left.text, current.right.text);
        if (local != preview->local) {
            invalidate();
            return {};
        }
    }
    return std::string(*preview->bytes());
}
} // namespace mapp::evidence
