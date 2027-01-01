#pragma once

#include "mapp/frame.hpp"

namespace mapp::evidence {
enum class Integrity { unchecked, matched, mismatch, unavailable };
enum class Reproduction { unchecked, unsupported_profile, matched, disagreement, unavailable };

struct FrameVerification {
    std::optional<FrameError> frame_error;
    Integrity integrity = Integrity::unchecked;
    Reproduction reproduction = Reproduction::unchecked;
    // Computed from the received inputs, even when result.txt disagrees.
    std::optional<Outcome> recomputed;
    static constexpr std::string_view authorship = "Author identity was not verified.";
    [[nodiscard]] std::string explanation() const;
};

// Verify only the supplied frame. The report retains no source bytes or views.
[[nodiscard]] FrameVerification verify_frame(std::string_view bytes);
} // namespace mapp::evidence
