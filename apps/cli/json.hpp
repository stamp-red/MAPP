#pragma once

#include "mapp/result.hpp"

#include <ostream>
#include <string_view>

namespace mapp::cli {
inline void quote(std::ostream& out, std::string_view utf8) {
    constexpr std::string_view hex = "0123456789abcdef";
    out.put('"');
    for (unsigned char byte : utf8) {
        if (byte < 0x20) {
            out << "\\u00" << hex[byte >> 4] << hex[byte & 15];
        } else {
            if (byte == '"' || byte == '\\') {
                out.put('\\');
            }
            out.put(static_cast<char>(byte));
        }
    }
    out.put('"');
}

inline void write_source(std::ostream& out, const Source& lines) {
    if (!lines) {
        out << "null";
        return;
    }
    out << '[';
    const char* separator = "";
    for (const auto& line : *lines) {
        out << separator << "{\"ordinal\":" << line.id.ordinal << ",\"begin\":" << line.begin
            << ",\"end\":" << line.end << ",\"text\":";
        quote(out, line.text);
        const auto ending = line.ending == Ending::none ? "none"
                            : line.ending == Ending::lf ? "lf"
                                                        : "crlf";
        out << ",\"ending\":\"" << ending << "\"}";
        separator = ",";
    }
    out << ']';
}

inline void write_json(std::ostream& out, const ResultV1& result) {
    out << "{\"version\":" << result.version << ",\"profile\":\"" << result.profile
        << "\",\"left\":";
    write_source(out, result.left);
    out << ",\"right\":";
    write_source(out, result.right);
    if (result.completion == Completion::exact) {
        out << ",\"completion\":\"exact\",\"conclusion\":\""
            << (result.conclusion == Conclusion::agree ? "agree" : "different")
            << "\",\"retained\":" << result.retained.value();
    } else {
        out << ",\"completion\":\"incomplete\",\"conclusion\":\"unknown\",\"retained\":null";
    }
    out << "}\n";
}
} // namespace mapp::cli
