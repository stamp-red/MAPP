#include "mapp/observations.hpp"
#include "mapp/frame.hpp"

namespace mapp::evidence {
namespace {
using Lines = std::vector<Occurrence>;

const char* ending(Ending value) {
    return value == Ending::none ? "none" : value == Ending::lf ? "lf" : "crlf";
}

// The validated frame contains UTF-8. Escape controls including lone CR and
// embedded NUL so every CSV record also occupies one physical line.
std::string json_string(std::string_view text) {
    constexpr std::string_view hex = "0123456789abcdef";
    std::string out = "\"";
    for (unsigned char c : text) {
        if (c < 32) {
            out += "\\u00";
            out += hex[c >> 4];
            out += hex[c & 15];
        } else {
            if (c == '"' || c == '\\')
                out += '\\';
            out += static_cast<char>(c);
        }
    }
    out += '"';
    return out;
}

std::string json_lines(const Lines& lines) {
    std::string out = "[";
    for (const auto& line : lines) {
        if (line.id.ordinal > 1)
            out += ',';
        out += "{\"ordinal\":" + std::to_string(line.id.ordinal) +
               ",\"begin\":" + std::to_string(line.begin) + ",\"end\":" + std::to_string(line.end) +
               ",\"ending\":\"" + ending(line.ending) + "\",\"text\":" + json_string(line.text) +
               "}";
    }
    out += ']';
    return out;
}

void csv_lines(std::string& out, std::string_view side, const Lines& lines) {
    std::string prefix =
        "1,lines-v1,selected-pair,project-metadata|other-records|commentary|result,"
        "numbers-as-text|json-string,";
    prefix += side;
    prefix += ',' + std::to_string(lines.size()) + ',';
    if (lines.empty())
        out += prefix + ",,,,\r\n"; // Still account for a present, empty input.
    for (const auto& line : lines) {
        out += prefix + std::to_string(line.id.ordinal) + ',' + std::to_string(line.begin) + ',' +
               std::to_string(line.end) + ',' + ending(line.ending) + ",\"json:";
        // A fixed alphabetic prefix keeps arbitrary text out of formula
        // position even after CSV removes the outer quotes.
        for (char c : json_string(line.text)) {
            if (c == '"')
                out += '"';
            out += c;
        }
        out += "\"\r\n";
    }
}
} // namespace

std::optional<std::string> export_observations(ExportReview& review, const FrozenSelection& current,
                                               ObservationFormat format) {
    const auto bytes = review.approved_bytes(current, ExportMode::reproducible);
    if (!bytes)
        return {};
    const auto validated = validate_frame(*bytes);
    const auto* frame = std::get_if<ValidatedFrame>(&validated);
    if (!frame)
        return {};
    const auto left = locate_lines(Side::left, frame->member("left.txt"));
    const auto right = locate_lines(Side::right, frame->member("right.txt"));
    if (!left || !right)
        return {};

    switch (format) {
    case ObservationFormat::json:
        return "{\"version\":1,\"profile\":\"lines-v1\",\"scope\":\"selected-pair\","
               "\"omitted\":[\"project-metadata\",\"other-records\",\"commentary\",\"result\"],"
               "\"left\":" +
               json_lines(*left) + ",\"right\":" + json_lines(*right) + "}\n";
    case ObservationFormat::csv: {
        std::string out =
            "version,profile,scope,omitted,conversion,side,count,ordinal,begin,end,ending,text\r\n";
        csv_lines(out, "left", *left);
        csv_lines(out, "right", *right);
        return out;
    }
    }
    return {};
}
} // namespace mapp::evidence
