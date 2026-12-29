#include "mapp/history.hpp"

#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <utility>

namespace {
using namespace mapp;

har::Record row(std::size_t ordinal, bool tagged) {
    return {ordinal,
            "GET",
            "delivery",
            tagged ? 201 : 200,
            0,
            har::MediaType::text_plain,
            har::BodyState::present,
            std::to_string(ordinal)};
}

bool replay(std::istream& input) {
    std::vector<Arrival> arrivals;
    std::size_t stream, budget, prefix, charge, tag, visible, count;
    std::size_t prefixes = 0, splits = 0;
    while (input >> stream >> budget >> prefix >> charge >> tag >> visible >> count) {
        if (prefix == 0) {
            arrivals.clear();
        } else {
            arrivals.push_back({row(prefix, tag != 0), charge});
        }
        if (prefix != arrivals.size() || count > prefix) {
            return false;
        }
        std::vector<std::size_t> expected(count), filtered;
        for (auto& id : expected) {
            if (!(input >> id) || !id || id > prefix) {
                return false;
            }
            if (arrivals[id - 1].record.status == 201) {
                filtered.push_back(id);
            }
        }
        const std::span<const Arrival> chunk(arrivals);
        for (std::size_t split = 0; split <= prefix; ++split) {
            History history(budget);
            history.append(chunk.first(split));
            history.append(chunk.subspan(split));
            auto shown = history.view([](const auto& r) { return r.status == 201; });
            if (history.rejected() || history.evicted() != prefix - count ||
                shown.size() != visible || shown != filtered || history.view() != expected) {
                std::cerr << "Mismatch at stream " << stream << " prefix " << prefix << " split "
                          << split << '\n';
                return false;
            }
            ++splits;
        }
        ++prefixes;
    }
    std::cout << prefixes << " prefixes, " << splits << " splits\n";
    return input.eof() && prefixes == 28'324 && splits == 84'970;
}

bool modes() {
    const auto a = row(1, true), b = row(2, false), c = row(3, true);
    History snapshot;
    snapshot.append(a);
    snapshot.append(b, 3);
    snapshot.append(c);
    if (snapshot.retained().size() != 3 || snapshot.retained()[1].record != b ||
        snapshot.retained()[1].charge != 3 || snapshot.evicted() ||
        snapshot.view([](const auto& r) { return r.status == 201; }) !=
            std::vector<std::size_t>{1, 3} ||
        snapshot.view() != std::vector<std::size_t>{1, 2, 3}) {
        return false;
    }
    History bounded(3);
    bounded.append(a);
    if (bounded.append(b, 0) || bounded.append(b, 4) || bounded.rejected() != 2 ||
        bounded.view() != std::vector<std::size_t>{1}) {
        return false;
    }
    bounded.append(b, 3);
    bounded.append(c);
    History zero(0);
    History maximum(std::numeric_limits<std::size_t>::max());
    maximum.append(a, std::numeric_limits<std::size_t>::max());
    auto moved = std::move(maximum);
    maximum.append(b);
    moved.append(b);
    return bounded.view() == std::vector<std::size_t>{3} && bounded.evicted() == 2 &&
           !zero.append(a) && zero.retained().empty() && moved.evicted() == 1 &&
           moved.retained().front().record == b && maximum.view() == std::vector<std::size_t>{2};
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        return 2;
    }
    std::ifstream input(argv[1]);
    return modes() && replay(input) ? 0 : 1;
}
