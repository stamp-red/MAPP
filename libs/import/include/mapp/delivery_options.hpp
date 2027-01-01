#pragma once

#include "mapp/har.hpp"

namespace mapp::har {
enum class OptionsGap {
    removed,
    unavailable,
    truncated,
    unsupported,
    derived,
    missing_member,
    invalid_list,
    limit
};
using OrderedOptions = std::vector<std::string>;
using DeliveryOptions = std::variant<OrderedOptions, OptionsGap>;

// Read just the top-level options array from complete, approved JSON response text.
[[nodiscard]] DeliveryOptions delivery_options(const Record& row);
} // namespace mapp::har
