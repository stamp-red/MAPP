#include "mapp/input.hpp"

namespace mapp {
namespace {
// Return the width of one Unicode scalar, or zero at an invalid sequence.
std::size_t scalar_width(std::string_view text) {
    const auto lead = static_cast<unsigned char>(text.front());
    if (lead < 0x80) {
        return 1;
    }
    if (lead < 0xc2 || lead > 0xf4) {
        return 0;
    }
    const std::size_t width = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    if (text.size() < width) {
        return 0;
    }
    for (std::size_t i = 1; i < width; ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xc0) != 0x80) {
            return 0;
        }
    }
    // Rule out overlong forms, UTF-16 surrogates and values past U+10FFFF.
    const auto second = static_cast<unsigned char>(text[1]);
    if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
        (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) {
        return 0;
    }
    return width;
}
} // namespace

ParsedInput parse_lines(Side side, std::string_view bytes, ComparisonLimits limits) {
    if (bytes.size() > limits.max_bytes) {
        return InputFailure{InputError::byte_limit, std::nullopt};
    }
    std::size_t lines = 0;
    for (std::size_t i = 0; i < bytes.size();) {
        const auto width = scalar_width(bytes.substr(i));
        if (width == 0) {
            return InputFailure{InputError::invalid_utf8, i};
        }
        if (i == 0 || bytes[i - 1] == '\n') {
            if (++lines > limits.max_lines) {
                return InputFailure{InputError::line_limit, std::nullopt};
            }
        }
        i += width;
    }
    return locate_lines(side, bytes);
}
} // namespace mapp
