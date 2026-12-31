#pragma once

#include "mapp/history.hpp"
#include "mapp/project.hpp"

#include <chrono>
#include <map>
#include <memory>
#include <vector>

namespace mapp {
struct SavedRows {
    Revision revision;
    std::vector<std::size_t> ordinals;
    bool operator==(const SavedRows&) const = default;
};

// Separately approved presentation metadata, never read from review-v1 archives.
struct ViewTimes {
    Revision revision;
    std::map<std::size_t, std::chrono::sys_time<std::chrono::milliseconds>> by_ordinal;
};

class SavedView {
  public:
    SavedView(const Project& project, Revision revision);
    // Use a frozen session snapshot without persisting the source text.
    SavedView(std::shared_ptr<const har::Snapshot> source, Revision revision);
    // Without a time map every selection returns to source order.
    [[nodiscard]] SavedRows select(const History::Filter& filter = {},
                                   const ViewTimes* times = nullptr) const;
    // Order by the separately approved start times, without rounding to milliseconds.
    [[nodiscard]] SavedRows timeline(const History::Filter& filter = {}) const;

  private:
    Revision key;
    std::shared_ptr<const har::Snapshot> snapshot;
};
} // namespace mapp
