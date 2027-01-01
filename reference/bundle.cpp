// Independent, read-only reader for the small public bundle-v1 format.
// Standalone C++20 with no production headers or project access.
#include <algorithm>
#include <array>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;
constexpr std::size_t max_bytes = 4096;
constexpr std::size_t max_lines = 256;
constexpr std::string_view header =
    "mappbundle 1\n"
    "profile lines-v1\n"
    "options endings=lf-or-crlf,order=sequence,repeats=keep,values=exact\n"
    "left left.txt\n"
    "right right.txt\n"
    "result result.txt\n";

struct Failure {
    int code;
    std::string reason;
};

void check_utf8(std::string_view bytes) {
    unsigned remaining = 0;
    unsigned low = 0x80, high = 0xbf;
    for (unsigned char c : bytes) {
        if (remaining) {
            if (c < low || c > high)
                throw Failure{2, "Invalid UTF-8"};
            --remaining;
            low = 0x80;
            high = 0xbf;
        } else if (c >= 0x80) {
            if (c < 0xc2 || c > 0xf4)
                throw Failure{2, "Invalid UTF-8"};
            remaining = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
            // Keep the decoded value in the shortest form and in the scalar range.
            low = c == 0xe0 ? 0xa0 : c == 0xf0 ? 0x90 : 0x80;
            high = c == 0xed ? 0x9f : c == 0xf4 ? 0x8f : 0xbf;
        }
    }
    if (remaining)
        throw Failure{2, "Invalid UTF-8"};
}

std::string read_member(const fs::path& directory, const char* name) {
    const auto path = directory / name;
    const auto kind = fs::symlink_status(path).type();
    if (kind == fs::file_type::not_found)
        throw Failure{3, std::string("Incomplete bundle, missing ") + name};
    if (kind != fs::file_type::regular)
        throw Failure{2, "Expected regular bundle files"};
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw Failure{4, "Cannot open bundle file"};
    std::array<char, max_bytes + 1> buffer;
    input.read(buffer.data(), buffer.size());
    if (input.bad() || (input.fail() && !input.eof()))
        throw Failure{4, "Cannot read bundle file"};
    if (input.gcount() > static_cast<std::streamsize>(max_bytes))
        throw Failure{3, "Bundle file exceeds 4096 bytes"};
    std::string bytes(buffer.data(), static_cast<std::size_t>(input.gcount()));
    check_utf8(bytes);
    return bytes;
}

using Lines = std::vector<std::string_view>;

Lines split(std::string_view value) {
    Lines out;
    while (!value.empty()) {
        if (out.size() == max_lines)
            throw Failure{3, "Observation exceeds 256 lines"};
        const auto lf = value.find('\n');
        auto line = value.substr(0, lf);
        if (lf != value.npos && line.ends_with('\r'))
            line.remove_suffix(1);
        out.push_back(line);
        if (lf == value.npos)
            break;
        value.remove_prefix(lf + 1);
    }
    return out;
}

std::string recompute(const Lines& a, const Lines& b) {
    // At j, best[j] still holds the previous prefix's optimum. The new
    // left neighbour and the saved diagonal complete the recurrence.
    std::vector<std::size_t> best(b.size() + 1);
    for (auto line : a) {
        std::size_t diagonal = 0;
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const auto prior = best[j];
            best[j] = line == b[j - 1] ? diagonal + 1 : std::max(prior, best[j - 1]);
            diagonal = prior;
        }
    }
    const auto k = best.back();
    const bool equal = k == a.size() && k == b.size();
    std::string result = "completion exact\n";
    result += equal ? "conclusion agree\n" : "conclusion different\n";
    result += "left " + std::to_string(a.size()) + "\nright " + std::to_string(b.size());
    result += "\nretained " + std::to_string(k);
    result += "\ndeletions " + std::to_string(a.size() - k);
    result += "\ninsertions " + std::to_string(b.size() - k);
    result += equal ? "\nThe ordered line values agree.\n" : "\nThe ordered line values differ.\n";
    return result;
}

void reproduce(const fs::path& directory) {
    if (!fs::is_directory(fs::symlink_status(directory)))
        throw Failure{2, "Expected a bundle directory"};
    const auto manifest = read_member(directory, "manifest.txt");
    std::string_view fields = manifest;
    if (!fields.starts_with(header))
        throw Failure{2, "Unsupported manifest or profile"};
    fields.remove_prefix(header.size());
    const bool reviewed = fields == "commentary reviewed commentary.txt\n";
    if (!reviewed && fields != "commentary none\n")
        throw Failure{2, "Invalid commentary declaration"};

    const auto left = read_member(directory, "left.txt");
    const auto right = read_member(directory, "right.txt");
    const auto result = read_member(directory, "result.txt");
    if (reviewed && read_member(directory, "commentary.txt").empty())
        throw Failure{2, "Empty reviewed commentary"};
    auto expected = reviewed ? 5 : 4;
    for (const auto& entry : fs::directory_iterator(directory)) {
        const auto name = entry.path().filename();
        if (--expected < 0 ||
            (name != "manifest.txt" && name != "left.txt" && name != "right.txt" &&
             name != "result.txt" && !(reviewed && name == "commentary.txt")))
            throw Failure{2, "Unexpected bundle entry"};
    }
    if (expected)
        throw Failure{3, "Incomplete bundle"};

    const auto actual = recompute(split(left), split(right));
    if (actual != result)
        throw Failure{1, "Stored result does not match the approved inputs"};
    std::cout << actual;
    if (!std::cout.flush())
        throw Failure{4, "Cannot write result"};
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: mapp_bundle_reference DIRECTORY\n";
        return 2;
    }
    try {
        reproduce(argv[1]);
        return 0;
    } catch (const Failure& error) {
        std::cerr << error.reason << '\n';
        return error.code;
    } catch (const std::exception&) {
        std::cerr << "Cannot inspect bundle\n";
        return 4;
    }
}
