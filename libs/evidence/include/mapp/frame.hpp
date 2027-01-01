#pragma once

#include "mapp/bundle.hpp"

namespace mapp::evidence {
enum class FrameError {
    unsupported_version,
    invalid_inventory,
    member_count,
    missing_input,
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

class NewerBundle;
class ValidatedFrame;
using FrameInspection = std::variant<ValidatedFrame, NewerBundle, FrameError>;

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
    friend FrameInspection inspect_frame(std::string_view);
};

// Inspection only. No conversion to a v1 input, editing or reserialization API.
class NewerBundle {
  public:
    [[nodiscard]] unsigned version() const noexcept {
        return number;
    }
    [[nodiscard]] std::string reason() const;
    [[nodiscard]] std::string_view original_bytes() const& {
        return frame.bundle().bytes;
    }
    std::string_view original_bytes() const&& = delete;
    [[nodiscard]] std::optional<std::string_view> member(std::string_view name) const& {
        return frame.member(name);
    }
    std::optional<std::string_view> member(std::string_view name) const&& = delete;
    [[nodiscard]] std::optional<std::string> render_html(std::string_view name) const;

  private:
    NewerBundle(unsigned version, ValidatedFrame contents);
    unsigned number;
    ValidatedFrame frame;
    friend FrameInspection inspect_frame(std::string_view);
};

using FrameValidation = std::variant<ValidatedFrame, FrameError>;
// Bound both input reads to max_bundle_bytes plus one probe byte. Only inspection
// permits newer manifests with compatible member roles inside the v1 envelope.
[[nodiscard]] FrameInspection inspect_frame(std::string_view bytes);
[[nodiscard]] FrameValidation validate_frame(std::string_view bytes);
} // namespace mapp::evidence
