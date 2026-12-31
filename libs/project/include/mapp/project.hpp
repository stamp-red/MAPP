#pragma once

#include "mapp/events.hpp"
#include "mapp/har.hpp"
#include "mapp/live_exchange.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <vector>

namespace mapp {
struct Revision {
    std::string project;
    std::int64_t number;
    bool operator==(const Revision&) const = default;
};

struct ProjectError : std::runtime_error {
    ProjectError() : std::runtime_error("Project storage operation failed") {}
};

struct ProjectInUse : ProjectError {};

struct EventRevision {
    std::string project;
    std::int64_t number;
    bool operator==(const EventRevision&) const = default;
};

struct LiveAdmission {
    LiveExchange row;
    std::vector<std::uint64_t> evicted_ids;
    std::size_t evicted_total = 0;
};

// One local SQLite file per project. Use a connection from one thread at a time.
class Project {
  public:
    enum class Open { initialize, existing };
    static constexpr int schema_version = 8;
    // Refuse an active ID before committing any migration, including copies of an open file.
    explicit Project(const std::filesystem::path& file, Open mode = Open::initialize,
                     std::span<const std::string> active = {});
    ~Project();
    // Read an existing project's identity without acquiring a writer or migrating it.
    [[nodiscard]] static std::string read_existing_id(const std::filesystem::path& file);
    [[nodiscard]] const std::string& id() const noexcept;
    [[nodiscard]] std::optional<Revision> latest() const;
    // Accept only approved, frozen inputs. Cancellation rolls back and returns nullopt.
    [[nodiscard]] std::optional<Revision> save(const har::Snapshot& snapshot,
                                               std::stop_token stop = {});
    [[nodiscard]] har::Snapshot load(const Revision& revision) const;

    // One immutable offline transcript per successful import, separate from HTTP history.
    [[nodiscard]] std::variant<har::ArchiveError, EventRevision>
    import_events(std::istream& source, const events::Review& review = {}, har::Limits limits = {},
                  std::stop_token stop = {});
    [[nodiscard]] std::optional<EventRevision> latest_events() const;
    [[nodiscard]] events::Transcript load_events(const EventRevision& revision) const;

    // Live proxy journal and frozen pair revisions use distinct tables from
    // imported HAR revisions. The journal admits before origin forwarding,
    // is bounded on disk, and assigns monotonic project-scoped IDs.
    [[nodiscard]] LiveAdmission begin_live(LiveExchangeStart request,
                                            std::size_t capacity);
    // Allocate a project-wide generation even when the prior listener had no
    // requests or all earlier journal rows were evicted.
    [[nodiscard]] std::uint64_t reserve_live_generation();
    [[nodiscard]] LiveExchange update_live(const LiveExchange& exchange);
    [[nodiscard]] LiveSnapshot live_journal() const;
    [[nodiscard]] LiveRevision save_live(const LiveSnapshot& snapshot);
    [[nodiscard]] std::optional<LiveRevision> latest_live() const;
    [[nodiscard]] LiveSnapshot load_live(const LiveRevision& revision) const;

  private:
    struct Storage;
    std::unique_ptr<Storage> storage;
};
} // namespace mapp
