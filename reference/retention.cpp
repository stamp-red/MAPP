#include <algorithm>
#include <cstddef>
#include <deque>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
struct Arrival {
    unsigned charge;
    bool tagged;
};

// Simulate the ordered FIFO directly. Use one-based ordinals as record identities.
void record(std::ostream& out, unsigned stream, unsigned budget,
            const std::vector<Arrival>& input) {
    std::deque<std::size_t> queue;
    unsigned total = 0;
    for (std::size_t prefix = 0; prefix <= input.size(); ++prefix) {
        const Arrival next = prefix == 0 ? Arrival{0, false} : input[prefix - 1];
        if (prefix != 0) {
            queue.push_back(prefix);
            total += next.charge;
            while (total > budget) {
                total -= input[queue.front() - 1].charge;
                queue.pop_front();
            }
        }
        const auto visible = std::count_if(queue.begin(), queue.end(),
                                           [&](auto id) { return input[id - 1].tagged; });

        // Independently find the longest suffix that fits this prefix.
        auto first = prefix;
        auto remaining = budget;
        std::size_t tags = 0;
        while (first && input[first - 1].charge <= remaining) {
            const auto& item = input[--first];
            remaining -= item.charge;
            tags += item.tagged;
        }
        if (prefix - first != queue.size() || tags != static_cast<std::size_t>(visible)) {
            throw std::logic_error("Prefix count mismatch");
        }
        for (auto id : queue) {
            if (id != ++first) {
                throw std::logic_error("Survivor order mismatch");
            }
        }
        out << stream << ' ' << budget << ' ' << prefix << ' ' << next.charge << ' ' << next.tagged
            << ' ' << visible << ' ' << queue.size();
        for (auto id : queue) {
            out << ' ' << id;
        }
        out << '\n';
    }
}

void generate(std::ostream& out) {
    record(out, 0, 3, {{1, true}, {3, false}, {1, true}});
    unsigned stream = 0;
    for (unsigned budget = 1; budget <= 4; ++budget) {
        const unsigned base = 2 * budget;
        for (unsigned word = 0; word < base * base * base * base; ++word) {
            std::vector<Arrival> input;
            auto digits = word;
            for (int i = 0; i < 4; ++i) {
                const auto symbol = digits % base;
                input.push_back({1 + symbol / 2, symbol % 2 == 1});
                digits /= base;
            }
            record(out, ++stream, budget, input);
        }
    }
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: mapp_retention_reference OUTPUT\n";
        return 2;
    }
    try {
        std::ofstream out;
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.open(argv[1], std::ios::binary);
        generate(out);
        out.close();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
