#pragma once

#include "mapp/result.hpp"

#include <algorithm>
#include <cstddef>

namespace mapp::cli {
struct DisplayRange {
    std::size_t line;
    std::size_t first_column;
    std::size_t past_last_column;
};

// One-based Unicode scalar positions within a validated line, independent of terminal width.
[[nodiscard]] inline DisplayRange display_range(const Occurrence& occurrence) {
    const auto& text = occurrence.text;
    const auto count = std::count_if(text.begin(), text.end(),
                                     [](unsigned char byte) { return (byte & 0xC0) != 0x80; });
    return {occurrence.id.ordinal, 1, static_cast<std::size_t>(count) + 1};
}
} // namespace mapp::cli
