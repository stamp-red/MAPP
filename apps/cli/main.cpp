#include "mapp/lines.hpp"

#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    using namespace std::string_view_literals;
    if (argc == 4 && argv[1] == "profile"sv && argv[2] == "describe"sv &&
        argv[3] == mapp::lines_profile) {
        std::cout << mapp::lines_profile << " — " << mapp::describe_lines() << '\n';
        return 0;
    }
    const bool help = argc == 2 && argv[1] == "--help"sv;
    (help ? std::cout : std::cerr) << "Usage: mapp profile describe lines-v1\n";
    return help ? 0 : 2;
}
