#include "mapp/saved_view.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace mapp {
namespace {
template <class Stamp>
void sort_by_time(SavedRows& result, const std::map<std::size_t, Stamp>& stamps) {
    // Stable sorting breaks ties by source position and leaves missing times last.
    std::stable_sort(result.ordinals.begin(), result.ordinals.end(), [&](auto a, auto b) {
        auto left = stamps.find(a);
        auto right = stamps.find(b);
        if (left == stamps.end())
            return false;
        return right == stamps.end() || left->second < right->second;
    });
}
} // namespace
SavedView::SavedView(const Project& project, Revision revision)
    : key(std::move(revision)), snapshot(std::make_shared<const har::Snapshot>(project.load(key))) {
}

SavedView::SavedView(std::shared_ptr<const har::Snapshot> source, Revision revision)
    : key(std::move(revision)), snapshot(std::move(source)) {
    if (!snapshot)
        throw std::invalid_argument("Missing view snapshot");
}

SavedRows SavedView::select(const History::Filter& filter, const ViewTimes* times) const {
    if (times && times->revision != key)
        throw std::invalid_argument("Timestamp revision mismatch");
    SavedRows result{key, {}};
    for (const auto& row : snapshot->rows) {
        if (!filter || filter(row))
            result.ordinals.push_back(row.ordinal);
    }
    if (times)
        sort_by_time(result, times->by_ordinal);
    return result;
}

SavedRows SavedView::timeline(const History::Filter& filter) const {
    auto result = select(filter);
    std::map<std::size_t, har::Instant> stamps;
    for (const auto& row : snapshot->rows)
        if (row.timing && row.timing->start)
            stamps.emplace(row.ordinal, row.timing->start->utc);
    sort_by_time(result, stamps);
    return result;
}
} // namespace mapp
