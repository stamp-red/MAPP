#pragma once

#include "mapp/export_review.hpp"

#include <cstdint>
#include <vector>

namespace mapp {
struct Revision;
struct ComparisonNote;
} // namespace mapp

namespace mapp::evidence {
// Borrow only the records selected from one frozen revision. A and B are
// original source ordinals, independent of the current list order.
struct PacketSide {
    std::size_t ordinal;
    Disclosure decision = Disclosure::omit;
    bool operator==(const PacketSide&) const = default;
};

struct PacketSelection {
    std::string_view name, question;
    const Revision& source;
    const std::vector<har::Record>& rows;
    PacketSide a, b;
    const std::vector<ComparisonNote>& notes;
    std::optional<std::int64_t> reviewed_note{}; // Explicit notebook result ID.
};

enum class OmittedField {
    unrelated_record,
    withheld_text,
    unavailable_text,
    method,
    route,
    status,
    duration,
    request_fields,
    response_fields,
    timing,
    original_bytes,
    case_id
};

struct PacketOmission {
    std::size_t ordinal;
    OmittedField field;
    bool operator==(const PacketOmission&) const = default;
};

// Local review only. Never serialize the selection name, question or project IDs.
struct PacketInventory {
    std::string name, question, project;
    std::int64_t revision;
    PacketSide a, b;
    std::vector<std::size_t> included;
    std::vector<PacketOmission> omitted;
    std::vector<std::int64_t> relevant_notes;
    std::optional<std::int64_t> reviewed_note;
    bool operator==(const PacketInventory&) const = default;
};

struct PacketPreview {
    PacketInventory inventory;
    ExportReview::Preview comparison;
};

enum class PacketError { invalid_label, item_limit, invalid_pair, ambiguous_source, invalid_note };

class ReviewPacket {
  public:
    using Preview = std::shared_ptr<const PacketPreview>;

    [[nodiscard]] std::variant<Preview, PacketError> prepare(const PacketSelection& selection);
    void invalidate() noexcept;
    [[nodiscard]] bool approve(const Preview& seen) noexcept;
    [[nodiscard]] std::optional<std::string> approved_bytes(const PacketSelection& current) &;

  private:
    ExportReview review;
    Preview preview;
};
} // namespace mapp::evidence
