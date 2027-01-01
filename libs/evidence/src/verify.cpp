#include "mapp/verify.hpp"
#include "comparison.hpp"

namespace mapp::evidence {
FrameVerification verify_frame(std::string_view bytes) {
    FrameVerification report;
    const auto checked = validate_frame(bytes);
    if (const auto* error = std::get_if<FrameError>(&checked)) {
        report.frame_error = *error;
        return report;
    }

    const auto& frame = std::get<ValidatedFrame>(checked);
    for (const auto& member : frame.bundle().members) {
        const auto digest = content_digest(*frame.member(member.name));
        if (!digest || *digest != member.sha256) {
            report.integrity = digest ? Integrity::mismatch : Integrity::unavailable;
            return report;
        }
    }
    report.integrity = Integrity::matched;

    // Validation already established all member roles. Only the profile and
    // its options can differ from the supported v1 manifest at this point.
    if (frame.member("manifest.txt") !=
        detail::manifest(frame.member("commentary.txt").has_value())) {
        report.reproduction = Reproduction::unsupported_profile;
        return report;
    }
    const auto measured = detail::measure(frame.member("left.txt"), frame.member("right.txt"));
    const auto* counts = std::get_if<detail::Counts>(&measured);
    if (!counts) {
        report.reproduction = Reproduction::unavailable;
        return report;
    }
    report.recomputed = lines_outcome(counts->left, counts->right, counts->retained);
    report.reproduction = frame.member("result.txt") == detail::result_text(*counts)
                              ? Reproduction::matched
                              : Reproduction::disagreement;
    return report;
}

std::string FrameVerification::explanation() const {
    std::string text;
    if (frame_error == FrameError::missing_input)
        text = "Incomplete bundle. A required sequence is missing.";
    else if (frame_error == FrameError::unsupported_version)
        text = "Unsupported bundle version.";
    else if (frame_error)
        text = "Invalid bundle structure.";
    else if (integrity == Integrity::mismatch)
        text = "A member digest differs from the inventory. No result was recomputed.";
    else if (integrity != Integrity::matched)
        text = "Member digests could not be checked.";
    else {
        text = "Member digests match. ";
        switch (reproduction) {
        case Reproduction::matched:
            text += "The recomputed result matches the stored result.";
            break;
        case Reproduction::disagreement:
            text += "The recomputed result disagrees with the stored result.";
            break;
        case Reproduction::unsupported_profile:
            text += "Unsupported profile or options. No result was recomputed.";
            break;
        default:
            text += "The result could not be recomputed.";
        }
    }
    text += " ";
    text += authorship;
    return text;
}
} // namespace mapp::evidence
