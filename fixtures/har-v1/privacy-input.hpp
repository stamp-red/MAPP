#pragma once

#include "mapp/har.hpp"
#include "privacy-markers.hpp"
#include <sstream>

namespace mapp::fixtures::privacy {
// Share identical synthetic inputs across tests. Each test defines its own allowed locations.
inline std::string source_text(bool a) {
    const auto note = a ? Id::note_a : Id::note_b;
    const auto comment = a ? Id::comment_a : Id::comment_b;
    const auto key = a ? Id::unsupported_key_a : Id::unsupported_key_b;
    const auto approved = a ? Id::approved_a : Id::approved_b;
    const auto withheld = a ? Id::withheld_a : Id::withheld_b;
    const auto invalid = a ? Id::invalid_a : Id::invalid_b;
    const auto excluded = a ? Id::excluded_a : Id::excluded_b;
    std::ostringstream out;
    out << R"({"log":{"version":"1.2","comment":")" << marker(comment).bytes << R"(","entries":[)"
        << R"({"time":1,"_note":")" << marker(note).bytes << R"(",")" << marker(key).bytes
        << R"(":"ignored","request":{"method":"GET"},"response":{"status":200,"content":{"mimeType":"text/plain","text":")"
        << marker(approved).bytes << R"("}}},)"
        << R"({"time":2,"request":{"method":"GET"},"response":{"status":200,"content":{"mimeType":"text/plain","text":")"
        << marker(withheld).bytes << R"("}}},)"
        << R"({"time":3,"request":{"method":"GET"},"response":{"status":700,"content":{"mimeType":"text/plain","text":")"
        << marker(invalid).bytes << R"("}}},)"
        << R"({"time":4,"request":{"method":"GET"},"response":{"status":200,"content":{"mimeType":"text/plain","text":")"
        << marker(excluded).bytes << R"("}}}]}})";
    return out.str();
}

inline mapp::har::Review review_for_this_input() {
    return [](std::size_t ordinal) -> std::optional<mapp::har::Approval> {
        if (ordinal == 1)
            return mapp::har::Approval{"GET", "delivery-options", mapp::har::Permission::approve};
        if (ordinal == 2 || ordinal == 3)
            return mapp::har::Approval{"GET", "delivery-options", mapp::har::Permission::omit};
        return std::nullopt;
    };
}
} // namespace mapp::fixtures::privacy
