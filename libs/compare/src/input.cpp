#include "mapp/input.hpp"
#include "mapp/utf8.hpp"

namespace mapp {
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
