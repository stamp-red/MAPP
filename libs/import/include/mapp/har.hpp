#pragma once

#include "mapp/saved_field.hpp"
#include "mapp/timing.hpp"

#include <cstddef>
#include <functional>
#include <iosfwd>
#include <map>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace mapp::har {
struct Limits {
    std::size_t archive_bytes = 128 * 1024 * 1024;
    std::size_t entries = 100'000;
    std::size_t entry_bytes = 1024 * 1024;
};

enum class Permission { omit, approve, redacted, truncated };
struct Approval {
    std::string method;
    std::string route;
    Permission body = Permission::omit;
};
// Caller supplies decisions bound to this exact input, keyed by one-based source ordinal.
using Review = std::function<std::optional<Approval>(std::size_t)>;

// Only independently approved, byte-preserving sources can supply original octets.
struct PreservedBytes {
    std::string octets;
    bool operator==(const PreservedBytes&) const = default;
};
struct DerivedDisplay {
    bool operator==(const DerivedDisplay&) const = default;
};
using BodyEvidence = std::variant<std::monostate, PreservedBytes, DerivedDisplay>;
enum class BodyRepresentation { unavailable, exported_text, preserved_bytes, derived_display };

// Optional local decisions bound to an archive and source row.
enum class FieldPermission { redact, keep };
struct FieldChoice {
    std::string name;
    FieldPermission permission = FieldPermission::redact;
};
using FieldChoices = std::map<std::size_t, FieldChoice>;
struct DetailApproval {
    FieldChoices request{}, response{};
    BodyEvidence evidence{};
    bool timing = false;
    bool case_id = false;
};
using DetailReview = std::map<std::size_t, DetailApproval>;

[[nodiscard]] bool may_save_field_value(std::string_view name);
[[nodiscard]] bool valid_label(std::string_view value) noexcept;

// Correspondence evidence only. Revision and ordinal still identify the occurrence.
struct CaseId {
    std::string value, field, policy;
    [[nodiscard]] static bool valid_value(std::string_view value) noexcept;
    [[nodiscard]] bool valid() const noexcept;
    bool operator==(const CaseId&) const = default;
};

enum class BodyState { unavailable, removed, unsupported, truncated, present };
enum class MediaType { unavailable, unsupported, text_plain, application_json };
struct Record {
    std::size_t ordinal;
    std::string method, route;
    int status;
    double duration_ms;
    MediaType media_type;
    BodyState body;
    std::string text; // Populated only for present text.
    std::vector<Field> request_fields{}, response_fields{};
    BodyEvidence evidence{};
    std::optional<Timing> timing{};
    std::optional<CaseId> case_id{};
    [[nodiscard]] BodyRepresentation representation() const noexcept;
    [[nodiscard]] std::optional<std::string_view> original_bytes() const noexcept;
    bool operator==(const Record&) const = default;
};

enum class Reason { invalid, oversize, excluded };
struct Rejection {
    std::size_t ordinal;
    Reason reason;
    bool operator==(const Rejection&) const = default;
};

struct Snapshot {
    std::string policy = "review-v1";
    std::vector<Record> rows;
    std::map<std::string, std::vector<std::size_t>> route_ordinals;
    std::vector<Rejection> skipped;
    std::size_t evicted = 0; // Earlier admissions removed before freezing a bounded history.
};

enum class ArchiveError { malformed, unsupported_version, limit, read_failure, cancelled };
using Result = std::variant<ArchiveError, Snapshot>;

// Read a binary stream. No records are published on an archive-level failure.
[[nodiscard]] Result import_archive(std::istream& source, const Review& review = {},
                                    Limits limits = {}, const DetailReview& details = {},
                                    std::stop_token stop = {});
} // namespace mapp::har
