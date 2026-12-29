#pragma once

#include <string_view>

namespace mapp {
inline constexpr std::string_view lines_profile = "lines-v1";

// Both views contain the original UTF-8 bytes without their line terminators.
[[nodiscard]] bool equal_lines(std::string_view left, std::string_view right) noexcept;
[[nodiscard]] std::string_view describe_lines() noexcept;
} // namespace mapp
