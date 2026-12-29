#include "mapp/lines.hpp"

#include <iostream>
#include <string_view>

int main() {
    using namespace std::string_view_literals;
    if (!mapp::equal_lines("", "") || !mapp::equal_lines("express", "express") ||
        mapp::equal_lines("a", "A") || mapp::equal_lines("a ", "a") ||
        mapp::equal_lines("a\0b"sv, "a\0c"sv) || mapp::equal_lines("a\r", "a")) {
        std::cerr << "Lines v1 must preserve every byte of line content.\n";
        return 1;
    }
    return 0;
}
