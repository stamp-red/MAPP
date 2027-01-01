#include "mapp/case_pairing.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace mapp {
namespace {
CasePairing pair_cases(const Project& project, const Revision& left, const Revision& right,
                       std::span<const std::string> expected, std::vector<DeliveryCase>* delivery) {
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
        // Project a single side while the snapshot is still alive. A repeated ID
        // has no winner, even if the candidates have identical content.
        if (delivery) {
            for (auto& item : *delivery) {
                const auto& positions = named.at(item.id).*side;
                if (positions.size() != 1)
                    continue;
                const auto row = std::ranges::lower_bound(snapshot.rows, positions.front(), {},
                                                          &har::Record::ordinal);
                if (row->method == "GET" && row->route == "delivery-options") {
                    auto& sample = side == &CaseOrdinals::left ? item.left : item.right;
                    sample = DeliverySample{row->status, har::delivery_options(*row)};
                }
            }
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
} // namespace

CasePairing pair_saved_cases(const Project& project, const Revision& left, const Revision& right,
                             std::span<const std::string> expected) {
    return pair_cases(project, left, right, expected, nullptr);
}

DeliveryResult compare_delivery(const Project& project, const Revision& left, const Revision& right,
                                std::span<const std::string> expected) {
    if (expected.empty())
        throw std::invalid_argument("At least one delivery case is required");
    DeliveryResult result;
    for (const auto& id : expected)
        result.cases.push_back({id});
    result.pairing = pair_cases(project, left, right, expected, &result.cases);
    std::vector<Outcome> observations;
    for (auto& item : result.cases) {
        if (item.left && item.right) {
            const auto equal = item.left->status == item.right->status;
            item.status = equal ? Decision::agree : Decision::different;
            result.equal_statuses += equal;
            const auto* a = std::get_if<har::OrderedOptions>(&item.left->options);
            const auto* b = std::get_if<har::OrderedOptions>(&item.right->options);
            if (a && b) {
                const auto [i, j] = std::mismatch(a->begin(), a->end(), b->begin(), b->end());
                const auto same = i == a->end() && j == b->end();
                if (!same)
                    item.first_changed = std::size_t(i - a->begin()) + 1;
                item.options = same ? Decision::agree : Decision::different;
                result.equal_lists += same;
            }
        }
        observations.push_back(item.status);
        observations.push_back(item.options);
    }
    result.summary = summarize(observations);
    return result;
}
} // namespace mapp
