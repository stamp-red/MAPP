#include "input.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace {
using namespace mapp;
using namespace std::string_view_literals;

bool rejected(const ParsedInput& input, InputError reason,
              std::optional<std::size_t> offset = std::nullopt) {
    auto error = std::get_if<InputFailure>(&input);
    return error && *error == InputFailure{reason, offset};
}

bool invalid_encodings() {
    for (auto bytes :
         {"\x80"sv, "\xbf"sv, "\xc0\x80"sv, "\xc1\xbf"sv, "\xc2"sv, "\xdf\x20"sv, "\xe0\x9f\xbf"sv,
          "\xe1\x80"sv, "\xe2\x82\n"sv, "\xed\xa0\x80"sv, "\xf0\x8f\xbf\xbf"sv, "\xf0\x90\x80"sv,
          "\xf4\x90\x80\x80"sv, "\xf5\x80\x80\x80"sv, "\xff"sv}) {
        std::string input = "\xc3\xa9\r\n";
        input += bytes;
        if (!rejected(parse_lines(Side::left, input), InputError::invalid_utf8, 4)) {
            return false;
        }
    }
    return true;
}

ParsedInput read_fixture(std::string_view bytes, ComparisonLimits limits = {}) {
    const auto path = "input-fixture.bin";
    std::ofstream out(path, std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    return cli::read_lines(Side::right, path, limits);
}

bool byte_ranges() {
    constexpr auto bytes = "\xef\xbb\xbf\xc3\xa9\r\n\n\0\r"sv;
    const auto source = std::get<Source>(read_fixture(bytes));
    const std::vector<Occurrence> expected{
        {{Side::right, 1}, 0, 5, "\xef\xbb\xbf\xc3\xa9", Ending::crlf},
        {{Side::right, 2}, 7, 7, "", Ending::lf},
        {{Side::right, 3}, 8, 10, std::string("\0\r", 2), Ending::none}};
    if (source != expected || restore_lines(Side::right, source) != bytes) {
        return false;
    }
    std::string split(8191, 'a');
    split +=
        "\xc2\x80\xdf\xbf\xe0\xa0\x80\xed\x9f\xbf\xee\x80\x80\xf0\x90\x80\x80\xf4\x8f\xbf\xbf\n";
    const auto valid = std::get<Source>(read_fixture(split));
    return valid && valid->size() == 1 && restore_lines(Side::right, valid) == split &&
           rejected(read_fixture(split, {8192}), InputError::byte_limit) &&
           rejected(read_fixture("a\nb", {3, 1}), InputError::line_limit) &&
           rejected(read_fixture("a\n\xff"), InputError::invalid_utf8, 2);
}
} // namespace

int main(int argc, char** argv) {
    using namespace mapp;
    if (argc != 2 || !invalid_encodings() || !byte_ranges()) {
        std::cerr << "UTF-8 validation or byte offsets failed\n";
        return 1;
    }
    const std::filesystem::path dir(argv[1]);
    const auto left = std::get<Source>(cli::read_lines(Side::left, dir / "before.txt"));
    const auto right = std::get<Source>(cli::read_lines(Side::right, dir / "after.txt"));
    const auto empty = std::get<Source>(cli::read_lines(Side::right, dir / "empty.txt", {0, 0}));
    if (align_lines(left, right).value().choose() != Alignment{{1, 1}, {3, 2}} || !empty ||
        !empty->empty() || std::get<Source>(cli::read_lines(Side::left, dir / "absent.txt")) ||
        !rejected(cli::read_lines(Side::left, dir), InputError::read_failure)) {
        std::cerr << "Two present inputs, empty, missing and unreadable must stay distinct\n";
        return 1;
    }
}
