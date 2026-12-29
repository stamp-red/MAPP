#include <cstddef>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using Lines = std::vector<std::string>;
using Pair = std::pair<std::size_t, std::size_t>;
using Alignment = std::vector<Pair>;

Lines read_fixture(const char* path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("Missing or unreadable fixture");
    }
    Lines lines;
    std::string line;
    std::size_t bytes = 0;
    char c;
    while (input.get(c)) {
        if (++bytes > 4096 || lines.size() == 6) {
            throw std::runtime_error("Expected at most 4096 bytes and six lines per fixture");
        }
        if (c == '\n') {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            lines.push_back(line);
            line.clear();
        } else {
            line += c;
        }
    }
    if (input.bad() || !input.eof()) {
        throw std::runtime_error("Cannot read fixture");
    }
    if (!line.empty()) {
        lines.push_back(line);
    }
    return lines;
}

// Each nonempty alignment has a unique last pair and a unique shorter prefix.
// Visit it once, regardless of how unmatched lines could be inserted or deleted.
std::vector<Alignment> enumerate(const Lines& left, const Lines& right) {
    std::vector<Alignment> best;
    Alignment prefix;
    auto visit = [&](auto& self, std::size_t first, std::size_t second) -> void {
        if (!best.empty() && prefix.size() > best.front().size()) {
            best.clear();
        }
        if (best.empty() || prefix.size() == best.front().size()) {
            best.push_back(prefix);
        }
        for (auto i = first; i < left.size(); ++i) {
            for (auto j = second; j < right.size(); ++j) {
                if (left[i] == right[j]) {
                    prefix.emplace_back(i + 1, j + 1);
                    self(self, i + 1, j + 1);
                    prefix.pop_back();
                }
            }
        }
    };
    visit(visit, 0, 0);
    return best;
}

void print(std::ostream& out, const Alignment& pairs) {
    out << '[';
    const char* separator = "";
    for (auto [i, j] : pairs) {
        out << separator << '(' << i << ',' << j << ')';
        separator = ",";
    }
    out << ']';
}

void report(std::ostream& out, const std::vector<Alignment>& best) {
    std::map<Pair, std::size_t> counts;
    const char* separator = "";
    for (const auto& pairs : best) {
        out << separator;
        print(out, pairs);
        separator = "|";
        for (auto pair : pairs) {
            ++counts[pair];
        }
    }
    Alignment forced, possible;
    for (auto [pair, count] : counts) {
        possible.push_back(pair);
        if (count == best.size()) {
            forced.push_back(pair);
        }
    }
    out << "\nforced ";
    print(out, forced);
    out << "\npossible ";
    print(out, possible);
    out << '\n';
}
void write_binary_corpus(const char* path) {
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(path);
    std::vector<Lines> words(1); // Start with the empty sequence.
    for (std::size_t i = 0; words[i].size() < 6; ++i) {
        for (auto bit : {"0", "1"}) {
            auto next = words[i];
            next.emplace_back(bit);
            words.push_back(std::move(next));
        }
    }
    for (const auto& left : words) {
        for (const auto& right : words) {
            for (const auto& bit : left) {
                out << bit;
            }
            out << '/';
            for (const auto& bit : right) {
                out << bit;
            }
            out << '\n';
            report(out, enumerate(left, right));
        }
    }
    out.close();
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "Usage: mapp_reference LEFT RIGHT | --binary-corpus OUTPUT\n";
        return 2;
    }
    try {
        if (std::string_view(argv[1]) == "--binary-corpus") {
            write_binary_corpus(argv[2]);
            return 0;
        }
        report(std::cout, enumerate(read_fixture(argv[1]), read_fixture(argv[2])));
        return std::cout.flush() ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
