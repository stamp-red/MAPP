#include "mapp/alignment.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace mapp;

std::string show(const Alignment& pairs) {
    std::ostringstream stream;
    stream << '[';
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        stream << (i ? ",(" : "(") << pairs[i].left << ',' << pairs[i].right << ')';
    }
    stream << ']';
    return stream.str();
}

// Only the test expands the engine's compact rank groups into complete paths.
void expand(const ExactAlignment& result, Alignment& path, std::string& paths) {
    if (path.size() == result.choices.size()) {
        if (!paths.empty()) {
            paths += '|';
        }
        paths += show(path);
        return;
    }
    for (auto pair : result.choices[path.size()]) {
        if (path.empty() || (pair.left > path.back().left && pair.right > path.back().right)) {
            path.push_back(pair);
            expand(result, path, paths);
            path.pop_back();
        }
    }
}

std::string word(unsigned index) {
    // Drop the leading bit of 1..127 to get every word of length 0..6.
    std::string bits;
    while (index > 1) {
        bits.insert(bits.begin(), index % 2 ? '1' : '0');
        index /= 2;
    }
    return bits;
}

Source source(Side side, const std::string& bits) {
    std::string bytes;
    for (char bit : bits) {
        bytes += bit;
        bytes += '\n';
    }
    return locate_lines(side, bytes);
}

bool check(std::istream& corpus, const std::string& left, const std::string& right) {
    std::string key, paths, forced, possible;
    if (!std::getline(corpus, key) || key != left + "/" + right || !std::getline(corpus, paths) ||
        !std::getline(corpus, forced) || !std::getline(corpus, possible)) {
        return false;
    }
    auto result = align_lines(source(Side::left, left), source(Side::right, right));
    if (!result) {
        return false;
    }
    Alignment path, all;
    std::string actual;
    expand(*result, path, actual);
    for (const auto& group : result->choices) {
        all.insert(all.end(), group.begin(), group.end());
    }
    std::sort(all.begin(), all.end());
    if (actual != paths || "possible " + show(all) != possible) {
        return false;
    }
    const auto first = result->choose();
    const auto last = result->choose(Tie::last);
    if (show(first) != paths.substr(0, paths.find('|')) ||
        show(last) != paths.substr(paths.rfind('|') + 1)) {
        return false;
    }
    const auto required = result->forced();
    return "forced " + show(required) == forced &&
           std::includes(first.begin(), first.end(), required.begin(), required.end()) &&
           std::includes(last.begin(), last.end(), required.begin(), required.end());
}
} // namespace

int main(int argc, char** argv) {
    using namespace mapp;
    if (argc != 2) {
        return 1;
    }
    std::ifstream corpus(argv[1]);
    for (unsigned i = 1; i <= 127; ++i) {
        for (unsigned j = 1; j <= 127; ++j) {
            if (!check(corpus, word(i), word(j))) {
                std::cerr << "Reference mismatch for " << word(i) << '/' << word(j) << '\n';
                return 1;
            }
        }
    }
    if (corpus.peek() != std::char_traits<char>::eof() || corpus.bad()) {
        std::cerr << "Expected exactly 16,129 comparisons\n";
        return 1;
    }
    const auto empty = source(Side::left, "");
    if (align_lines(empty, std::nullopt) || align_lines(std::nullopt, empty) ||
        align_lines(source(Side::left, std::string(1024, '0')),
                    source(Side::right, std::string(1024, '0')))) {
        std::cerr << "Missing or oversized inputs must not produce an optimum\n";
        return 1;
    }
    std::cout << "16,129 ordered binary pairs matched the reference\n";
}
