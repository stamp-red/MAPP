#include "mapp/bundle.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace {
using namespace mapp::evidence;
using namespace std::string_view_literals;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

SerializedBundle checked(const ApprovedLines& selection) {
    auto output = serialize(selection);
    require(std::holds_alternative<SerializedBundle>(output), "Expected a serialized bundle");
    auto bundle = std::get<SerializedBundle>(std::move(output));
    require(bundle.members.size() == (selection.reviewed_commentary ? 5u : 4u), "Wrong inventory");
    require(bundle.bytes.size() <= max_bundle_bytes, "Oversized bundle");
    auto offset = bundle.members.front().offset;
    require(offset <= max_inventory_bytes, "Oversized inventory");
    for (const auto& member : bundle.members) {
        require(member.offset == offset && member.size <= max_member_bytes, "Bad entry range");
        const auto bytes = std::string_view(bundle.bytes).substr(offset, member.size);
        require(content_digest(bytes) == member.sha256, "Wrong member digest");
        if (member.name == "left.txt")
            require(bytes == *selection.left, "Left bytes changed");
        if (member.name == "right.txt")
            require(bytes == *selection.right, "Right bytes changed");
        offset += member.size;
    }
    require(offset == bundle.bytes.size(), "Unexpected trailing bytes");
    return bundle;
}

void rejects(const ApprovedLines& selection, SerializeError expected) {
    const auto output = serialize(selection);
    const auto* error = std::get_if<SerializeError>(&output);
    require(error && *error == expected, "Expected rejection without a partial bundle");
}

void boundaries() {
    const auto empty = checked({std::string_view{}, ""});
    require(empty.bytes.find("commentary none\n") != std::string::npos, "Missing declaration");
    require(empty.bytes.find("commentary.txt") == std::string::npos, "Unexpected commentary");
    require(empty.bytes.ends_with("The ordered line values agree.\n"), "Empty sources must agree");
    require(empty.members.at(1).sha256 ==
                "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
            "Wrong digest for an empty member");
    const auto mixed = checked({"café\0\r\nx\r"sv, "café\0\nx\r"sv});
    require(mixed.bytes.ends_with("The ordered line values agree.\n"), "Line terminator mismatch");
    require(mixed.members.at(1).sha256 != mixed.members.at(2).sha256, "Lost original terminators");
    const std::string full(4096, 'a'), lines(256, '\n');
    checked({full, full, full});
    checked({lines, lines});
    rejects({std::nullopt, ""}, SerializeError::missing_input);
    rejects({"", std::nullopt}, SerializeError::missing_input);
    rejects({"", "", ""}, SerializeError::empty_commentary);
    rejects({"", "\xff"}, SerializeError::invalid_utf8);
    rejects({"", "", "\xf0\x80\x80\x80"}, SerializeError::invalid_utf8);
    rejects({full + 'b', ""}, SerializeError::byte_limit);
    rejects({"", "", full + 'b'}, SerializeError::byte_limit);
    rejects({"", lines + '\n'}, SerializeError::line_limit);
    ApprovedLines other{"a", "b"};
    other.version = 2;
    rejects(other, SerializeError::unsupported_version);
    other.version = 1;
    other.profile.options = "order=ignore";
    rejects(other, SerializeError::unsupported_profile);
}

std::string read(const char* name) {
    std::ifstream input(name, std::ios::binary);
    require(input.good(), "Cannot open synthetic input");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
} // namespace

int main() try {
    boundaries();
    const auto left = read("left.txt"), right = read("right.txt"), note = read("commentary.txt");
    const auto bundle = checked({left, right, note});
    std::ofstream out("frame.bin", std::ios::binary);
    out.write(bundle.bytes.data(), static_cast<std::streamsize>(bundle.bytes.size()));
    out.close();
    require(out.good(), "Cannot write canonical bytes");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
