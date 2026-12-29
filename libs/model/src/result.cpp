#include "mapp/result.hpp"

#include <stdexcept>

namespace mapp {
Source locate_lines(Side side, std::optional<std::string_view> bytes) {
    if (!bytes) {
        return std::nullopt;
    }
    std::vector<Occurrence> lines;
    std::size_t begin = 0;
    while (begin < bytes->size()) {
        const auto lf = bytes->find('\n', begin);
        auto end = bytes->size();
        auto ending = Ending::none;
        if (lf != std::string_view::npos) {
            const bool crlf = lf > begin && (*bytes)[lf - 1] == '\r';
            end = crlf ? lf - 1 : lf;
            ending = crlf ? Ending::crlf : Ending::lf;
        }
        lines.push_back({{side, lines.size() + 1},
                         begin,
                         end,
                         std::string(bytes->substr(begin, end - begin)),
                         ending});
        begin = lf == std::string_view::npos ? end : lf + 1;
    }
    return lines;
}

std::optional<std::string> restore_lines(Side side, const Source& source) {
    if (!source) {
        return std::nullopt;
    }
    std::string bytes;
    for (std::size_t i = 0; i < source->size(); ++i) {
        const auto& line = (*source)[i];
        if (line.id != OccurrenceId{side, i + 1} || line.begin != bytes.size() ||
            line.end < line.begin || line.end - line.begin != line.text.size() ||
            line.text.find('\n') != std::string::npos) {
            throw std::invalid_argument("Inconsistent line identity, location or text");
        }
        bytes += line.text;
        switch (line.ending) {
        case Ending::lf:
            if (line.text.ends_with('\r')) {
                throw std::invalid_argument("CR before LF belongs to the terminator");
            }
            bytes += '\n';
            break;
        case Ending::crlf:
            bytes += "\r\n";
            break;
        case Ending::none:
            if (line.text.empty() || i + 1 != source->size()) {
                throw std::invalid_argument("Only a nonempty final line may omit its terminator");
            }
            break;
        default:
            throw std::invalid_argument("Unrecognized line terminator");
        }
    }
    return bytes;
}
} // namespace mapp
