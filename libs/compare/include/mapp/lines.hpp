#pragma once

#include "mapp/result.hpp"

#include <string_view>

namespace mapp {
// Both views contain the original UTF-8 bytes without their line terminators.
[[nodiscard]] bool equal_lines(std::string_view left, std::string_view right) noexcept;
[[nodiscard]] std::string_view describe_lines() noexcept;
} // namespace mapp
