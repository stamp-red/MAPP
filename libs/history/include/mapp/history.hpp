#pragma once

#include "mapp/har.hpp"

#include <cstddef>
#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace mapp {
struct Arrival {
    har::Record record;
    std::size_t charge = 1;
};

// One source in arrival order. Only already approved records may be admitted.
class History {
  public:
    using Filter = std::function<bool(const har::Record&)>;

    History() = default; // Snapshot mode retains every admission.
    explicit History(std::size_t budget) : capacity(budget) {}
    History(const History&) = default;
    History& operator=(const History&) = default;
    History(History&& other);
    History& operator=(History&& other) noexcept;

    // Invalid charges are rejected before eviction. Each chunk continues the same queue.
    bool append(const har::Record& record, std::size_t charge = 1);
    void append(std::span<const Arrival> chunk);

    [[nodiscard]] const std::deque<Arrival>& retained() const noexcept {
        return rows;
    }
    [[nodiscard]] std::size_t evicted() const noexcept {
        return removed;
    }
    [[nodiscard]] std::size_t rejected() const noexcept {
        return invalid;
    }
    // A view contains one-based source ordinals. Omit the predicate to clear the filter.
    [[nodiscard]] std::vector<std::size_t> view(const Filter& filter = {}) const;

  private:
    std::optional<std::size_t> capacity;
    std::size_t used = 0;
    std::size_t removed = 0;
    std::size_t invalid = 0;
    std::deque<Arrival> rows;
};
} // namespace mapp
