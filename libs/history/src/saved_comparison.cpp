#include "mapp/saved_comparison.hpp"
#include "mapp/body.hpp"

#include <algorithm>
#include <array>

namespace mapp {
namespace {
const har::Record* find_row(const har::Snapshot& snapshot, std::size_t ordinal) {
    auto it = std::ranges::lower_bound(snapshot.rows, ordinal, {}, &har::Record::ordinal);
    return it != snapshot.rows.end() && it->ordinal == ordinal ? &*it : nullptr;
}
} // namespace

std::optional<SavedComparison> compare_saved(const Project& project, const SavedPosition& left,
                                             const SavedPosition& right) {
    auto latest = project.latest();
    auto valid = [&](const SavedPosition& p) {
        return latest && p.revision.project == project.id() && p.revision.number > 0 &&
               p.revision.number <= latest->number && p.ordinal > 0;
    };
    if (!valid(left) || !valid(right))
        return {};

    const auto first = project.load(left.revision);
    const auto* a = find_row(first, left.ordinal);
    if (!a)
        return {};
    std::optional<har::Snapshot> second;
    if (left.revision != right.revision)
        second.emplace(project.load(right.revision));
    const auto* b = find_row(second ? *second : first, right.ordinal);
    if (!b)
        return {};

    const Outcome status = a->status == b->status ? Decision::agree : Decision::different;
    const auto body = compare_body_text(*a, *b);
    return SavedComparison{{left, a->status, a->body},
                           {right, b->status, b->body},
                           status,
                           body,
                           summarize(std::array{status, body})};
}
} // namespace mapp
