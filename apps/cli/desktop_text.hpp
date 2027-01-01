#pragma once

#include "mapp/utf8.hpp"
#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace mapp::cli {
// Keep the desktop's bounded JSON strings valid UTF-8 even when the limit
// lands inside a scalar. Invalid upstream bytes become a visible placeholder.
inline std::string desktop_text(std::string_view text, std::size_t limit, bool& limited) {
    std::string view;
    view.reserve((std::min)(text.size(), limit));
    for (std::size_t index = 0; index < text.size();) {
        const auto width = scalar_width(text.substr(index));
        if (!width) {
            limited = true;
            if (view.size() + 1 > limit)
                break;
            view.push_back('?');
            ++index;
        } else if (view.size() + width <= limit) {
            view.append(text.substr(index, width));
            index += width;
        } else {
            limited = true;
            break;
        }
    }
    return view;
}
} // namespace mapp::cli
