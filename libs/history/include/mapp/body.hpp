#pragma once

#include "mapp/har.hpp"
#include "mapp/outcome.hpp"

#include <string_view>

namespace mapp {
[[nodiscard]] constexpr std::string_view body_label(har::BodyState state) noexcept {
    using enum har::BodyState;
    switch (state) {
    case present:
        return "present";
    case unavailable:
        return "unavailable";
    case removed:
        return "removed";
    case unsupported:
        return "unsupported";
    case truncated:
        return "truncated";
    }
    return "unknown";
}

// Required equality of saved text, with no decoding or line-ending normalization.
[[nodiscard]] inline Outcome compare_body_text(const har::Record& left,
                                               const har::Record& right) noexcept {
    if (left.body != har::BodyState::present || right.body != har::BodyState::present)
        return Incomplete::missing_input;
    return left.text == right.text ? Decision::agree : Decision::different;
}
} // namespace mapp
