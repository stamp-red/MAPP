#include "mapp/case_pairing.hpp"

#include <stdexcept>
#include <utility>

namespace mapp {
CasePairing pair_saved_cases(const Project& project, const Revision& left, const Revision& right,
                             std::span<const std::string> expected) {
    std::map<std::string, CaseOrdinals> named;
    for (const auto& id : expected) {
        if (!har::CaseId::valid_value(id) || !named.try_emplace(id).second)
            throw std::invalid_argument("Invalid or repeated expected case ID");
    }

    CasePairing result{left, right};
    auto collect = [&](const Revision& revision, auto side) {
        // Project::load checks the project, ID provenance and source order.
        const auto snapshot = project.load(revision);
        for (const auto& row : snapshot.rows) {
            if (!row.case_id) {
                (result.unidentified.*side).push_back(row.ordinal);
                continue;
            }
            const auto& id = row.case_id->value;
            auto it = named.find(id);
            auto& occurrences = it == named.end() ? result.unexpected[id] : it->second;
            (occurrences.*side).push_back(row.ordinal);
        }
    };
    collect(left, &CaseOrdinals::left);
    collect(right, &CaseOrdinals::right);

    for (auto& [id, positions] : named) {
        const auto& [a, b] = positions;
        if (a.size() > 1 || b.size() > 1)
            result.duplicate.emplace(id, std::move(positions));
        else if (a.empty() || b.empty())
            result.missing.emplace(id, std::move(positions));
        else
            result.paired.emplace(id, CasePair{a.front(), b.front()});
    }
    return result;
}
} // namespace mapp
