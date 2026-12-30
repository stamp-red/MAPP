#pragma once

#include <array>
#include <cstddef>
#include <string_view>

namespace mapp::fixtures::privacy {
// Fictional, stable byte strings for the MAP-039 local privacy test. No string is a credential.
enum class Id : std::size_t {
    source_a,
    note_a,
    comment_a,
    unsupported_key_a,
    excluded_a,
    invalid_a,
    withheld_a,
    approved_a,
    source_b,
    note_b,
    comment_b,
    unsupported_key_b,
    excluded_b,
    invalid_b,
    withheld_b,
    approved_b,
    contamination,
    count
};

struct Marker {
    std::string_view id;
    std::string_view bytes;
};

inline constexpr std::array<Marker, static_cast<std::size_t>(Id::count)> markers{{
    {"source-a", "MAPP39_SOURCE_A_Q7G2"},
    {"note-a", "MAPP39_NOTE_A_D4V8"},
    {"comment-a", "MAPP39_COMMENT_A_H2N6"},
    {"unsupported-key-a", "MAPP39_UNKNOWN_KEY_A_K9R3"},
    {"excluded-a", "MAPP39_EXCLUDED_A_T5B1"},
    {"invalid-a", "MAPP39_INVALID_A_J3C7"},
    {"withheld-a", "MAPP39_WITHHELD_A_L8P4"},
    {"approved-a", "MAPP39_APPROVED_A_M6X2"},
    {"source-b", "MAPP39_SOURCE_B_W1F9"},
    {"note-b", "MAPP39_NOTE_B_N7Y5"},
    {"comment-b", "MAPP39_COMMENT_B_C3H8"},
    {"unsupported-key-b", "MAPP39_UNKNOWN_KEY_B_V2K6"},
    {"excluded-b", "MAPP39_EXCLUDED_B_P8D4"},
    {"invalid-b", "MAPP39_INVALID_B_R1J7"},
    {"withheld-b", "MAPP39_WITHHELD_B_F5T3"},
    {"approved-b", "MAPP39_APPROVED_B_X4L9"},
    {"contamination", "MAPP39_CONTROL_Z6S2"},
}};

constexpr Marker marker(Id id) {
    return markers[static_cast<std::size_t>(id)];
}
} // namespace mapp::fixtures::privacy
