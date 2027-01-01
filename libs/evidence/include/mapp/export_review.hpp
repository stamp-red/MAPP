#pragma once

#include "mapp/projection.hpp"

#include <memory>

namespace mapp::evidence {
// Local review data must never be appended to the recipient document.
struct ExportPreview {
    Outcome local, projected;
    LineExport candidate;

    [[nodiscard]] bool changed() const noexcept {
        const auto a = describe(local), b = describe(projected);
        return a.completion != b.completion || a.conclusion != b.conclusion;
    }
    [[nodiscard]] std::string explanation() const;
    [[nodiscard]] std::optional<std::string_view> bytes() const& noexcept;
    std::optional<std::string_view> bytes() const&& = delete;
};

// One reviewer, one recipient. Refresh on each edit. A delayed confirmation
// can only approve the immutable preview it was issued for.
class ExportReview {
  public:
    using Preview = std::shared_ptr<const ExportPreview>;

    ExportReview() = default;
    ExportReview(const ExportReview&) = delete;
    ExportReview& operator=(const ExportReview&) = delete;

    [[nodiscard]] Preview prepare(const FrozenSelection& selection, ExportMode mode);
    void invalidate() noexcept;
    [[nodiscard]] bool approve(const Preview& seen) noexcept;
    // Recheck the caller's current selection immediately before publication.
    // The returned bytes outlive any subsequent edit to the review.
    [[nodiscard]] std::optional<std::string> approved_bytes(const FrozenSelection& current,
                                                            ExportMode mode) &;

  private:
    Preview preview;
    bool approved = false;
    ExportMode choice{};
    // Only bounded, explicitly disclosed inputs are retained. Even a summary
    // must lose approval if different inputs yield identical counts.
    struct Selected {
        Disclosure decision = Disclosure::omit;
        std::optional<std::string> text;
        [[nodiscard]] bool matches(const RecipientText& value) const noexcept {
            return decision == value.decision && text == value.approved();
        }
    };
    Selected left, right, commentary;
};
} // namespace mapp::evidence
