#pragma once

#include "mapp/bundle.hpp"
#include "mapp/result.hpp"

namespace mapp::har {
struct Record;
}

namespace mapp::evidence {
// Decisions apply to these exact bytes for one recipient. Local retention is
// independent. Omission is the default even for a complete saved observation.
enum class Disclosure { omit, include };

struct RecipientText {
    std::optional<std::string_view> text;
    Disclosure decision = Disclosure::omit;

    [[nodiscard]] static RecipientText saved(const har::Record& row, Disclosure decision);
    [[nodiscard]] std::optional<std::string_view> approved() const noexcept;
};

struct FrozenSelection {
    RecipientText left, right, commentary{};
    ProfilePin profile = profile_pin(SavedProfile::lines_v1);
};

// The emitted members own all bytes. Line IDs are scoped to this projection.
// Resolve only a sender's own projected output here, never a received frame.
struct LineProjection {
    SerializedBundle bundle;
    std::vector<Occurrence> left, right;
    [[nodiscard]] const Occurrence* resolve(OccurrenceId id) const& noexcept;
    const Occurrence* resolve(OccurrenceId) const&& = delete;
};

// Only the synchronous call borrows input. The projection retains no project references.
[[nodiscard]] std::variant<LineProjection, SerializeError>
project_lines(const FrozenSelection& selection);

enum class ExportMode { reproducible, summary };

// A summary owns a standalone plain-text document. SummaryOnly is a sender
// diagnostic, never permission to switch modes or write a partial bundle.
struct LineSummary {
    std::string text;
};
struct SummaryOnly {
    std::string_view reason;
};
using LineExport = std::variant<LineProjection, LineSummary, SummaryOnly, SerializeError>;

[[nodiscard]] LineExport export_lines(const FrozenSelection& selection, ExportMode mode);
} // namespace mapp::evidence
