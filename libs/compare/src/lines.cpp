#include "mapp/lines.hpp"

namespace mapp {
bool equal_lines(std::string_view left, std::string_view right) noexcept {
    return left == right;
}

std::string_view describe_lines() noexcept {
    return "Compare ordered UTF-8 line values byte for byte. LF or CRLF ends a line. "
           "A final terminator adds no extra line.";
}
} // namespace mapp
