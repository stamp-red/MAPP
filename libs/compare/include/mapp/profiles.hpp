#pragma once

#include "mapp/result.hpp"

#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace mapp {
// Lines v1 owns positional evidence. These other views never assert line links.
enum class ValueProfile { preserved, distinct, json };
enum class ProfileError { invalid_text, limit, invalid_json, duplicate_key, unsupported_number };
struct ProfileFailure {
    Side side;
    ProfileError reason;
};
struct ValueView {
    bool agree;
    std::string before, after;             // Display text only. Never reused as the source.
    std::size_t before_count, after_count; // Bytes, distinct lines, or JSON values.
    std::string first_difference{}; // JSON display path rooted at $, empty for other results.
};
using ValueResult = std::variant<ValueView, ProfileFailure>;

// One approved JSON values v1 input, with the same ordering, path steps and
// escaped scalar tokens as the comparison. Concatenate steps from the root.
struct JsonDisplay {
    std::string step;
    std::string value; // Containers use {} or []. String tokens include quotes.
    std::vector<JsonDisplay> children;
};
[[nodiscard]] std::variant<JsonDisplay, ProfileError> display_json(std::string_view input);

// Both inputs must be present. Each view starts from the same approved UTF-8 text.
[[nodiscard]] ValueResult compare_values(ValueProfile profile, std::string_view before,
                                         std::string_view after);
} // namespace mapp
