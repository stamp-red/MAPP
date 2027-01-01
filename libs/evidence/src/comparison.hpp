#pragma once

#include "mapp/bundle.hpp"

namespace mapp::evidence::detail {
struct Counts {
    std::size_t left, right, retained;
};

// Compare the entire canonical rules and result documents during verification.
[[nodiscard]] std::string manifest(bool reviewed);
[[nodiscard]] std::string result_text(Counts counts);

// Both the serializer and the review use the same Lines v1 limits and algorithm.
[[nodiscard]] std::variant<Counts, SerializeError> measure(std::optional<std::string_view> left,
                                                           std::optional<std::string_view> right);
} // namespace mapp::evidence::detail
