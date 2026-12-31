#pragma once

#include "mapp/outcome.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace mapp {
// Persistent IDs, independent of tab order and application defaults. Each ID fixes
// one representation, version and complete set of equality options. Never reuse an ID.
enum class SavedProfile : std::int64_t {
    lines_v1 = 0,
    preserved_v1 = 1,
    distinct_v1 = 2,
    json_v1 = 3,
    preserved_bytes_v1 = 4,
    http_fields_v1 = 5
};

enum class Representation { text, bytes, fields };

struct ProfilePin {
    SavedProfile id;
    std::string_view name;
    unsigned version;
    Representation input;
    std::string_view options; // Canonical key order, no omitted defaults.
    bool operator==(const ProfilePin&) const = default;
};

[[nodiscard]] constexpr ProfilePin profile_pin(SavedProfile id) noexcept {
    using enum SavedProfile;
    switch (id) {
    case lines_v1:
        return {id, "lines", 1, Representation::text,
                "endings=lf-or-crlf,order=sequence,repeats=keep,values=exact"};
    case preserved_v1:
        return {id, "preserved-text", 1, Representation::text, "encoding=utf8,values=exact"};
    case distinct_v1:
        return {id, "distinct-values", 1, Representation::text,
                "endings=lf-or-crlf,order=ignore,repeats=ignore,values=exact"};
    case json_v1:
        return {
            id, "json-values", 1, Representation::text,
            "arrays=ordered,duplicate-keys=reject,numbers=int64,objects=unordered,strings=decoded"};
    case preserved_bytes_v1:
        return {id, "preserved-bytes", 1, Representation::bytes, "offsets=zero-based,values=exact"};
    case http_fields_v1:
        return {
            id, "http-fields", 1, Representation::fields,
            "missing=incomplete,names=ascii-fold,order=per-name,sections=separate,values=exact"};
    }
    // Preserve the full opaque tag for readers that do not implement this profile.
    return {id, {}, 0, {}, {}};
}

struct ProfileProblem {
    InvalidRequest reason;
    std::string_view explanation;
};

[[nodiscard]] constexpr std::optional<ProfileProblem>
check_profile(ProfilePin pin, Representation left, Representation right) noexcept {
    if (!pin.version || pin != profile_pin(pin.id))
        return ProfileProblem{InvalidRequest::unsupported_profile,
                              "Unsupported profile version or options. No substitute was used."};
    if (left == pin.input && right == pin.input)
        return {};
    const auto needed =
        pin.input == Representation::bytes
            ? "Both inputs must supply preserved bytes. Saved text cannot replace them."
        : pin.input == Representation::fields
            ? "Both inputs must supply selected HTTP fields."
            : "Both inputs must supply saved UTF-8 text. No conversion was applied.";
    return ProfileProblem{InvalidRequest::conflicting_assumptions, needed};
}
} // namespace mapp
