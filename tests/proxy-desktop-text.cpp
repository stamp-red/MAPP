#include "desktop_text.hpp"

#include <cassert>
#include <string>

int main() {
    bool limited = false;
    const std::string multibyte = std::string(127, 'a') + "\xc3\xa9" + "z";
    const auto clipped = mapp::cli::desktop_text(multibyte, 128, limited);
    assert(clipped == std::string(127, 'a'));
    assert(limited);

    limited = false;
    const auto complete = mapp::cli::desktop_text(multibyte, 129, limited);
    assert(complete == std::string(127, 'a') + "\xc3\xa9");
    assert(limited); // The following ASCII scalar was omitted.

    limited = false;
    const auto invalid = mapp::cli::desktop_text(std::string("ok\xc3") + "x", 32, limited);
    assert(invalid == "ok?x");
    assert(limited);
}
