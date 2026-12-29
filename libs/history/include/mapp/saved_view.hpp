#pragma once

#include "mapp/history.hpp"
#include "mapp/project.hpp"

#include <chrono>
#include <map>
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
    // Without a time map every selection returns to source order.
    [[nodiscard]] SavedRows select(const History::Filter& filter = {},
                                   const ViewTimes* times = nullptr) const;

  private:
    Revision key;
    har::Snapshot snapshot;
};
} // namespace mapp
