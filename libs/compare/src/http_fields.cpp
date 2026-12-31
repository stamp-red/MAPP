#include "mapp/http_fields.hpp"

#include <algorithm>
#include <map>
#include <utility>

namespace mapp {
namespace {
using Occurrences = std::vector<const har::Field*>;
struct Group {
    Occurrences left, right;
};
using Groups = std::map<std::string, Group>;

bool collect(Groups& groups, std::span<const har::Field> fields, Side side) {
    std::size_t previous = 0;
    for (const auto& field : fields) {
        if (field.position <= previous || field.name.empty())
            return false;
        previous = field.position;
        auto name = field.name;
        for (char& c : name)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        auto& group = groups[name];
        // A missing or removed selection still occupies its place in this list.
        (side == Side::left ? group.left : group.right).push_back(&field);
    }
    return true;
}

std::optional<FieldOrigin> origin(const har::Field* field) {
    if (!field)
        return std::nullopt;
    return FieldOrigin{field->position, field->state};
}

Outcome compare_value(const har::Field* a, const har::Field* b) {
    if (!a || !b || a->state != har::FieldState::present || b->state != har::FieldState::present)
        return Incomplete::missing_input;
    return a->value == b->value ? Decision::agree : Decision::different;
}
} // namespace

FieldComparison compare_fields(FieldSelection left, FieldSelection right) {
    std::vector<FieldRow> rows;
    std::vector<Outcome> outcomes;
    for (auto section : {FieldSection::request, FieldSection::response}) {
        Groups groups;
        const bool request = section == FieldSection::request;
        if (!collect(groups, request ? left.request : left.response, Side::left) ||
            !collect(groups, request ? right.request : right.response, Side::right))
            return {{}, {InvalidRequest::conflicting_assumptions, {}}};
        for (const auto& [name, group] : groups) {
            const auto count = std::max(group.left.size(), group.right.size());
            for (std::size_t i = 0; i < count; ++i) {
                const auto* a = i < group.left.size() ? group.left[i] : nullptr;
                const auto* b = i < group.right.size() ? group.right[i] : nullptr;
                auto outcome = compare_value(a, b);
                rows.push_back({section, name, i + 1, origin(a), origin(b), outcome});
                outcomes.push_back(outcome);
            }
        }
    }
    return {std::move(rows), summarize(outcomes)};
}
} // namespace mapp
