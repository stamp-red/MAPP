#pragma once

#include <cstddef>
#include <functional>
#include <iosfwd>
#include <map>
#include <optional>
#include <string>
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

enum class ArchiveError { malformed, unsupported_version, limit, read_failure };
using Result = std::variant<ArchiveError, Snapshot>;

// Read a binary stream. No records are published on an archive-level failure.
[[nodiscard]] Result import_archive(std::istream& source, const Review& review = {},
                                    Limits limits = {});
} // namespace mapp::har
