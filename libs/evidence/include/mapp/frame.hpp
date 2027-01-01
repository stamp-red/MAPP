#pragma once

#include "mapp/bundle.hpp"

namespace mapp::evidence {
enum class FrameError {
    unsupported_version,
    invalid_inventory,
    member_count,
    duplicate_name,
    invalid_name,
    invalid_length,
    size_limit,
    size_mismatch,
    invalid_digest,
    invalid_utf8,
    line_limit,
    invalid_manifest
};

// Owns the complete, structurally checked frame. Digest values and the stored
// conclusion are still unverified. Borrowed ranges live as long as this owner.
class ValidatedFrame {
  public:
    const SerializedBundle& bundle() const& {
        return data;
    }
    const SerializedBundle& bundle() const&& = delete;
    [[nodiscard]] std::optional<std::string_view> member(std::string_view name) const&;
    std::optional<std::string_view> member(std::string_view name) const&& = delete;
    // A standalone HTML text fragment. Use member() for the original bytes.
    [[nodiscard]] std::optional<std::string> render_html(std::string_view name) const;

  private:
    explicit ValidatedFrame(SerializedBundle bundle);
    SerializedBundle data;
    friend std::variant<ValidatedFrame, FrameError> validate_frame(std::string_view);
};

using FrameValidation = std::variant<ValidatedFrame, FrameError>;
// The caller should bound the input read to max_bundle_bytes plus one probe byte.
[[nodiscard]] FrameValidation validate_frame(std::string_view bytes);
} // namespace mapp::evidence
