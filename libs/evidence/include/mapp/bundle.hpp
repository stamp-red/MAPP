#pragma once

#include "mapp/profile.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace mapp::evidence {
inline constexpr std::size_t max_member_bytes = 4096;
inline constexpr std::size_t max_sequence_lines = 256;
inline constexpr std::size_t max_members = 5;
inline constexpr std::size_t max_inventory_bytes = 1024;
inline constexpr std::size_t max_bundle_bytes =
    max_inventory_bytes + max_members * max_member_bytes;

// Synchronous views of a frozen recipient selection. An empty sequence is present.
// No project path, local identifier or unreviewed note is needed by the serializer.
struct ApprovedLines {
    std::optional<std::string_view> left, right;
    std::optional<std::string_view> reviewed_commentary = {};
    ProfilePin profile = profile_pin(SavedProfile::lines_v1);
    unsigned version = 1;
};

struct BundleMember {
    std::string name;
    std::size_t offset, size; // Byte range in SerializedBundle::bytes.
    std::string sha256;
};

struct SerializedBundle {
    std::string bytes;
    std::vector<BundleMember> members;
};

enum class SerializeError {
    unsupported_version,
    unsupported_profile,
    missing_input,
    empty_commentary,
    invalid_utf8,
    byte_limit,
    line_limit,
    incomplete_comparison,
    digest_failure,
    unsupported_mode
};

using Serialization = std::variant<SerializedBundle, SerializeError>;

// SHA-256 of exactly these bytes as lower-case hexadecimal. No authorship claim.
[[nodiscard]] std::optional<std::string> content_digest(std::string_view bytes);
[[nodiscard]] Serialization serialize(const ApprovedLines& selection);
} // namespace mapp::evidence
