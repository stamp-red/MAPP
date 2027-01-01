#include "mapp/frame.hpp"
#include "mapp/utf8.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <system_error>
#include <utility>

namespace mapp::evidence {
namespace {
constexpr std::array<std::string_view, max_members> names{"manifest.txt", "left.txt", "right.txt",
                                                          "result.txt", "commentary.txt"};

std::string_view take(std::string_view& text, char delimiter) {
    const auto end = text.find(delimiter);
    if (end == text.npos)
        return {};
    const auto field = text.substr(0, end);
    text.remove_prefix(end + 1);
    return field;
}

bool references_match(std::string_view manifest, bool commentary) {
    // Match the declared file roles. Rule support and conclusions are separate checks.
    if (take(manifest, '\n') != "mappbundle 1")
        return false;
    for (std::string_view key : {"profile ", "options "}) {
        const auto row = take(manifest, '\n');
        if (!row.starts_with(key) || row.size() == key.size() ||
            !std::ranges::all_of(row.substr(key.size()),
                                 [](char c) { return c >= '!' && c <= '~'; }))
            return false;
    }
    if (take(manifest, '\n') != "left left.txt" || take(manifest, '\n') != "right right.txt" ||
        take(manifest, '\n') != "result result.txt")
        return false;
    return manifest == (commentary ? "commentary reviewed commentary.txt\n" : "commentary none\n");
}

std::optional<FrameError> check_text(std::string_view text, bool sequence) {
    std::size_t lines = 0;
    bool start = true;
    while (!text.empty()) {
        const auto width = scalar_width(text);
        if (!width)
            return FrameError::invalid_utf8;
        if (sequence && start && ++lines > max_sequence_lines)
            return FrameError::line_limit;
        start = text.front() == '\n';
        text.remove_prefix(width);
    }
    return {};
}
} // namespace

FrameValidation validate_frame(std::string_view bytes) {
    if (bytes.size() > max_bundle_bytes)
        return FrameError::size_limit;
    auto header = bytes.substr(0, max_inventory_bytes);
    const auto end = header.find("\n\n");
    if (end == header.npos)
        return bytes.size() >= max_inventory_bytes ? FrameError::size_limit
                                                   : FrameError::invalid_inventory;
    header = header.substr(0, end + 1);
    if (take(header, '\n') != "mapp-frame 1")
        return FrameError::unsupported_version;
    const auto entries = take(header, '\n');
    if (entries != "entries 4" && entries != "entries 5")
        return FrameError::member_count;
    const std::size_t count = entries == "entries 5" ? 5 : 4;

    // First pass only touches the bounded inventory. No payload is exposed until
    // every range fits and the final one ends exactly at the end of the frame.
    SerializedBundle bundle;
    std::size_t offset = end + 2;
    for (std::size_t i = 0; i < count; ++i) {
        auto row = take(header, '\n');
        if (row.empty())
            return FrameError::member_count;
        if (take(row, ' ') != "entry")
            return FrameError::invalid_inventory;
        const auto name = take(row, ' ');
        if (std::ranges::any_of(bundle.members, [&](const auto& m) { return m.name == name; }))
            return FrameError::duplicate_name;
        if (name != names[i])
            return FrameError::invalid_name;
        const auto length = take(row, ' ');
        if (length.empty() || (length.size() > 1 && length.front() == '0'))
            return FrameError::invalid_length;
        std::size_t size = 0;
        const auto [ptr, error] =
            std::from_chars(length.data(), length.data() + length.size(), size);
        if (error != std::errc{} || ptr != length.data() + length.size())
            return FrameError::invalid_length;
        if (size > max_member_bytes)
            return FrameError::size_limit;
        if (size > bytes.size() - offset)
            return FrameError::size_mismatch;
        if (row.size() != 64 || row.find_first_not_of("0123456789abcdef") != row.npos)
            return FrameError::invalid_digest;
        bundle.members.push_back({std::string(name), offset, size, std::string(row)});
        offset += size;
    }
    if (!header.empty())
        return FrameError::member_count;
    if (offset != bytes.size())
        return FrameError::size_mismatch;

    for (const auto& entry : bundle.members) {
        const auto text = bytes.substr(entry.offset, entry.size);
        const bool sequence = entry.name == "left.txt" || entry.name == "right.txt";
        if (auto error = check_text(text, sequence))
            return *error;
        if (!sequence && text.empty())
            return FrameError::invalid_length;
        if (entry.name == "manifest.txt" && !references_match(text, count == 5))
            return FrameError::invalid_manifest;
    }
    bundle.bytes = bytes;
    return ValidatedFrame(std::move(bundle));
}

ValidatedFrame::ValidatedFrame(SerializedBundle bundle) : data(std::move(bundle)) {}

std::optional<std::string_view> ValidatedFrame::member(std::string_view name) const& {
    for (const auto& entry : data.members)
        if (entry.name == name)
            return std::string_view(data.bytes).substr(entry.offset, entry.size);
    return {};
}

std::optional<std::string> ValidatedFrame::render_html(std::string_view name) const {
    const auto text = member(name);
    if (!text)
        return {};
    // Put data only in a text node. The code element also preserves a leading LF
    // that an HTML reader would drop immediately after an opening pre tag.
    std::string html = "<pre><code>";
    for (char c : *text) {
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
    html += "</code></pre>";
    return html;
}
} // namespace mapp::evidence
