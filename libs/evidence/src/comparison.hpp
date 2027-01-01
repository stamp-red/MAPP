#pragma once

#include "mapp/bundle.hpp"

namespace mapp::evidence::detail {
struct Counts {
    std::size_t left, right, retained;
};

// Both the serializer and the review use the same Lines v1 limits and algorithm.
[[nodiscard]] std::variant<Counts, SerializeError> measure(std::optional<std::string_view> left,
                                                           std::optional<std::string_view> right);
} // namespace mapp::evidence::detail
