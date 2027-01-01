#include "mapp/frame.hpp"

#include <iostream>
#include <stdexcept>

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
