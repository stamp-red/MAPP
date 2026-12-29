#include <cstddef>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
struct Corpus {
    std::string_view name;
    std::size_t count;
    unsigned seed;
};

constexpr Corpus corpora[]{
    {"accounting", 100, 17}, {"everyday", 10'000, 41}, {"large", 100'000, 73}};

std::string entry(const Corpus& corpus, std::size_t ordinal) {
    const bool accounting = corpus.name == "accounting";
    const bool everyday = corpus.name == "everyday";
    const bool large = corpus.name == "large";
    // Every hundredth Everyday entry is an exact copy of its predecessor.
    const auto id = everyday && ordinal % 100 == 0 ? ordinal - 1 : ordinal;
    const auto duration = 1 + (id * 37 + corpus.seed) % 997;
    const auto status = accounting && id <= 8 && id % 2 == 0 ? 0
                        : accounting && id > 80              ? 201
                                                             : 200;
    const bool body = !large && !(everyday && id % 10 == 0);
    const auto text = accounting && id == 30 ? "OMIT_BODY_30" : "choice-" + std::to_string(id);

    std::string row =
        R"({"startedDateTime":"2026-01-01T10:00:00Z","time":)" + std::to_string(duration) +
        R"(,"request":{"method":"GET","url":"https://delivery.invalid/)" + std::to_string(id) +
        R"(","httpVersion":"HTTP/1.1","cookies":[],"headers":[],"queryString":[],"headersSize":-1,"bodySize":0},)" +
        R"("response":{"status":)" + std::to_string(status) +
        R"(,"statusText":"","httpVersion":"HTTP/1.1","cookies":[],"headers":[],"content":{"size":)" +
        std::to_string(body ? text.size() : 0) + R"(,"mimeType":"text/plain")";
    if (body) {
        row += R"(,"text":")" + text + '"';
    }
    row +=
        R"(},"redirectURL":"","headersSize":-1,"bodySize":-1},"cache":{},"timings":{"send":0,"wait":)" +
        std::to_string(duration) + R"(,"receive":0})";

    if (id == 1 || id == corpus.count / 2 || id == corpus.count ||
        (accounting && (id == 2 || id == 11)) || (everyday && id % 5000 == 4999)) {
        row += R"(,"_note":"OMIT_)" + std::string(corpus.name) + "_" + std::to_string(id) + '"';
    }
    if (large) {
        row += R"(,"comment":")";
        if (row.size() > 1044) {
            throw std::length_error("Large metadata exceeded the fixed record size");
        }
        row.resize(1044, 'x');
        row += '"';
    }
    return row + '}';
}

void generate(const Corpus& corpus, const char* path) {
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(path, std::ios::binary);
    out << R"({"log":{"version":"1.2","creator":{"name":"MAPP synthetic","version":"1"},"entries":[)"
        << '\n';
    for (std::size_t ordinal = 1; ordinal <= corpus.count; ++ordinal) {
        if (ordinal > 1) {
            out << ",\n";
        }
        out << entry(corpus, ordinal);
    }
    out << "\n]}}\n";
    out.close();
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 3) {
        for (const auto& corpus : corpora) {
            if (argv[1] == corpus.name) {
                try {
                    generate(corpus, argv[2]);
                    std::cout << corpus.name << " v1, seed " << corpus.seed << ", " << corpus.count
                              << " entries\n";
                    return 0;
                } catch (const std::exception& error) {
                    std::cerr << "Generation failed: " << error.what() << '\n';
                    return 1;
                }
            }
        }
    }
    std::cerr << "Usage: mapp_fixtures accounting|everyday|large OUTPUT\n";
    return 2;
}
