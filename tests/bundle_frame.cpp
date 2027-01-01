#include "mapp/frame.hpp"

#include <iostream>
#include <stdexcept>
#include <type_traits>

namespace {
using namespace mapp::evidence;
using namespace std::string_view_literals;

void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

SerializedBundle fixture(const ApprovedLines& selection) {
    return std::get<SerializedBundle>(serialize(selection));
}

std::string change(std::string bytes, std::string_view before, std::string_view after) {
    const auto at = bytes.find(before);
    require(at != bytes.npos, "Missing test field");
    return bytes.replace(at, before.size(), after);
}

void reject(const std::string& bytes, FrameError reason) {
    const auto result = validate_frame(bytes);
    const auto* error = std::get_if<FrameError>(&result);
    require(error && *error == reason, "Expected frame rejection with no partial display");
    const auto inspection = inspect_frame(bytes);
    const auto* view_error = std::get_if<FrameError>(&inspection);
    require(view_error && *view_error == reason, "Inspection relaxed frame checks");
}

// Keep the v1 envelope and recalculate the manifest row for a fictional new schema.
std::string with_manifest(std::string_view version, std::string_view extra) {
    auto bundle = fixture({"standard", "express", "Reviewed"});
    const auto& entry = bundle.members.front();
    const auto old = bundle.bytes.substr(entry.offset, entry.size);
    auto manifest = change(old, "mappbundle 1", "mappbundle " + std::string(version));
    manifest += extra;
    bundle.bytes.replace(entry.offset, entry.size, manifest);
    return change(bundle.bytes, std::to_string(entry.size) + " " + entry.sha256,
                  std::to_string(manifest.size()) + " " + content_digest(manifest).value());
}

void newer() {
    static_assert(!std::is_convertible_v<NewerBundle, ValidatedFrame>);
    constexpr auto unknown = "display-label <pickup> & café\n"sv;
    auto bytes = with_manifest("2", unknown);
    const auto original = bytes;
    const auto inspection = inspect_frame(bytes);
    require(!std::get_if<ValidatedFrame>(&inspection), "Newer bundle offered for v1 operations");
    const auto& preview = std::get<NewerBundle>(inspection);
    require(std::get<FrameError>(validate_frame(bytes)) == FrameError::unsupported_version,
            "Strict validation accepted a newer manifest");
    require(bytes == original, "Inspection modified the input");
    bytes.clear();
    require(preview.version() == 2 && preview.original_bytes() == original,
            "Lost the original frame after releasing the input");
    require(preview.member("manifest.txt").value().ends_with(unknown), "Unknown field discarded");
    require(preview.member("left.txt") == "standard" && preview.member("right.txt") == "express",
            "Supported text missing");
    require(!preview.member("other.txt") && !preview.render_html("other.txt"),
            "Unexpected member in read-only preview");
    const auto reason = preview.reason();
    require(reason.starts_with("Read-only") && reason.find("v2") != reason.npos &&
                reason.find("disabled") != reason.npos,
            "Missing reason for disabled operations");
    const auto html = preview.render_html("manifest.txt").value();
    require(html.starts_with("<p>" + reason + "</p>") &&
                html.find("&lt;pickup&gt; &amp; café") != html.npos,
            "Missing compatibility warning or literal field text");
    require(preview.original_bytes() == original, "Preview changed the original bytes");

    require(std::holds_alternative<ValidatedFrame>(inspect_frame(with_manifest("1", ""))),
            "Current bundle lost v1 operations");
    reject(with_manifest("1", unknown), FrameError::invalid_manifest);
    for (auto version : {"0", "02", "2x", "+2", "99999999999999999999"})
        reject(with_manifest(version, unknown), FrameError::invalid_manifest);
    for (auto extra : {"left extra.txt\n", "a one\na two\n", "bad\n", "a missing LF", "b \r\n"})
        reject(with_manifest("2", extra), FrameError::invalid_manifest);
    reject(with_manifest("2", std::string(max_member_bytes, 'x')), FrameError::size_limit);
    reject(change(original, "entry right.txt", "entry left.txt"), FrameError::duplicate_name);
    reject(change(original, "left left.txt", "left fake.txt"), FrameError::invalid_manifest);
    reject(change(original, "mapp-frame 1", "mapp-frame 2"), FrameError::unsupported_version);
}

void inventory() {
    const auto bundle = fixture({"abc", "xyz", "review"});
    const auto& bytes = bundle.bytes;
    reject("", FrameError::invalid_inventory);
    reject(change(bytes, "mapp-frame 1", "mapp-frame 2"), FrameError::unsupported_version);
    for (auto count : {"3", "05", "6", "999999999999999999999999"})
        reject(change(bytes, "entries 5", std::string("entries ") + count),
               FrameError::member_count);
    reject(change(bytes, "entries 5", "entries 4"), FrameError::member_count);
    reject(change(fixture({"", ""}).bytes, "entries 4", "entries 5"), FrameError::member_count);
    reject(change(bytes, "entry right.txt", "entry left.txt"), FrameError::duplicate_name);
    for (auto name : {"../left.txt", "/left.txt", "LEFT.TXT", "result.txt", "other.txt"})
        reject(change(bytes, "entry left.txt", std::string("entry ") + name),
               FrameError::invalid_name);
    for (auto length : {"-1", "+3", "03", "3x", "18446744073709551616"})
        reject(change(bytes, "left.txt 3 ", std::string("left.txt ") + length + " "),
               FrameError::invalid_length);
    reject(change(bytes, "left.txt 3 ", "left.txt 4097 "), FrameError::size_limit);
    reject(change(bytes, "left.txt 3 ", "left.txt 4 "), FrameError::size_mismatch);
    reject(change(bytes, "left.txt 3 ", "left.txt 2 "), FrameError::size_mismatch);
    reject(change(bytes, bundle.members[0].sha256, std::string(64, 'A')),
           FrameError::invalid_digest);
    reject(change(bytes, bundle.members[0].sha256, "abc"), FrameError::invalid_digest);
    reject(bytes.substr(0, bytes.size() - 1), FrameError::size_mismatch);
    reject(bytes + "x", FrameError::size_mismatch);
    reject(change(bytes, "\n\n", std::string(max_inventory_bytes, 'x') + "\n\n"),
           FrameError::size_limit);
    reject(bytes + std::string(max_bundle_bytes + 1 - bytes.size(), 'x'), FrameError::size_limit);

    // An invalid last inventory row blocks the frame before decoding the first payload.
    auto invalid = bytes;
    invalid[bundle.members.front().offset] = '\xff';
    reject(change(invalid, "entry commentary.txt", "entry right.txt"), FrameError::duplicate_name);
    reject(invalid, FrameError::invalid_utf8);
    reject(change(bytes, "left left.txt", "left fake.txt"), FrameError::invalid_manifest);
    reject(change(bytes, "reviewed commentary.txt", "reviewed unlistedxx.txt"),
           FrameError::invalid_manifest);
    reject(change(bytes, "profile lines-v1", "profile lines v1"), FrameError::invalid_manifest);
    invalid = bytes;
    invalid.back() = '\xff';
    reject(invalid, FrameError::invalid_utf8);
    const std::string sequence(257, 'x');
    reject(change(fixture({sequence, ""}).bytes, sequence, std::string(257, '\n')),
           FrameError::line_limit);
}

void valid() {
    const auto empty = std::get<ValidatedFrame>(validate_frame(fixture({"", ""}).bytes));
    require(empty.member("left.txt") == "" && empty.member("right.txt") == "",
            "Missing empty input");
    require(!empty.member("commentary.txt") && !empty.render_html("commentary.txt"),
            "Undeclared commentary");
    require(!empty.member("other.txt"), "Unexpected member");
    const std::string full(max_member_bytes, 'x'), lines(max_sequence_lines, '\n');
    const auto large = fixture({full, lines, full});
    const auto frame = std::get<ValidatedFrame>(validate_frame(large.bytes));
    require(frame.bundle().bytes == large.bytes, "Frame bytes changed");
    require(frame.bundle().members.size() == max_members, "Wrong member count");
    for (std::size_t i = 0; i < max_members; ++i) {
        const auto& parsed = frame.bundle().members[i];
        const auto& original = large.members[i];
        require(parsed.name == original.name && parsed.offset == original.offset &&
                    parsed.size == original.size && parsed.sha256 == original.sha256,
                "Incorrect inventory");
    }
}
} // namespace

int main() try {
    inventory();
    valid();
    newer();
    const auto sample = "\n</code></pre><b>café &amp; tea</b>\r\n<folder name=\"A&B\">\0"sv;
    auto bundle = fixture({"a", "b", sample});
    auto frame = std::get<ValidatedFrame>(validate_frame(bundle.bytes));
    bundle.bytes.assign("changed");
    require(frame.member("commentary.txt") == sample, "Lost original text");
    std::cout << frame.render_html("commentary.txt").value();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
