#pragma once

#include <string>
#include <string_view>

namespace mapp::evidence::detail {
// Text nodes only. Never interpolate evidence into attributes, URLs or CSS.
inline std::string html_text(std::string_view text) {
    std::string html;
    for (char c : text) {
        switch (c) {
        case '&':
            html += "&amp;";
            break;
        case '<':
            html += "&lt;";
            break;
        case '>':
            html += "&gt;";
            break;
        case '\r':
            html += "&#13;";
            break;
        case '\0':
            html += "\\x00";
            break;
        default:
            html += c;
        }
    }
    return html;
}

inline std::string preformatted(std::string_view text) {
    // The code element preserves a leading LF that a reader would drop after an opening pre.
    return "<pre><code>" + html_text(text) + "</code></pre>";
}
} // namespace mapp::evidence::detail
