#pragma once

#include "mapp/events.hpp"
#include "mapp/har.hpp"
#include "mapp/live_exchange.hpp"
#include "mapp/profile.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace mapp {
struct Revision {
    std::string project;
    std::int64_t number;
    bool operator==(const Revision&) const = default;
};

struct ResultSelection {
    SavedProfile profile = SavedProfile::lines_v1;
    bool second = false, transposed = false;
    // Displayed Lines v1 occurrences, one-based. Zero means a gap or no line selection.
    std::size_t line_a = 0, line_b = 0;
    [[nodiscard]] ProfilePin pin() const noexcept {
        return profile_pin(profile);
    }
    bool operator==(const ResultSelection&) const = default;
};

struct ComparisonNote {
    Revision source;
    std::size_t a = 0, b = 0; // Displayed A and B source ordinals.
    ResultSelection selection;
    std::string name, author, tags, note;
    bool bookmarked = false;
    std::int64_t result = 0; // Assigned on insert, scoped to this project.
    bool operator==(const ComparisonNote&) const = default;
};

// A match identifies either one saved observation or one notebook result.
struct TextHit {
    Revision source;
    std::size_t ordinal; // One-based source position, zero for notes.
    std::int64_t result; // Project-local note number, zero for observations.
    bool operator==(const TextHit&) const = default;
};

// Capture the append-only source IDs together. A search can then read one
// revision or notebook result at a time without retaining a database lock.
struct TextSources {
    std::vector<Revision> revisions;
    std::vector<std::int64_t> results;
};

struct ProjectError : std::runtime_error {
    ProjectError() : std::runtime_error("Project storage operation failed") {}
};

struct ProjectInUse : ProjectError {};
struct ProjectWriterBusy : ProjectInUse {};

// Detached, immutable projection. Only Project can populate it, including
// opaque profile IDs that ordinary note creation must refuse.
class RevisionBackup final {
    friend class Project;
    RevisionBackup() = default;
    Revision source;
    har::Snapshot snapshot;
    std::vector<ComparisonNote> notes;

  public:
    [[nodiscard]] std::int64_t number() const noexcept {
        return source.number;
    }
    [[nodiscard]] std::size_t admitted() const noexcept {
        return snapshot.rows.size();
    }
    [[nodiscard]] std::size_t skipped() const noexcept {
        return snapshot.skipped.size();
    }
    [[nodiscard]] std::size_t evicted() const noexcept {
        return snapshot.evicted;
    }
    [[nodiscard]] std::size_t results() const noexcept {
        return notes.size();
    }
};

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
    // Both writer modes hold the local file's lease until close. On ProjectWriterBusy,
    // callers may explicitly reopen a current-schema project for inspection.
    enum class Open { initialize, existing, read_only };
    static constexpr int schema_version = 9;
    // Refuse an active ID before committing any migration, including copies of an open file.
    explicit Project(const std::filesystem::path& file, Open mode = Open::initialize,
                     std::span<const std::string> active = {});
    ~Project();
    // Read an existing project's identity without acquiring a writer or migrating it.
    [[nodiscard]] static std::string read_existing_id(const std::filesystem::path& file);
    [[nodiscard]] const std::string& id() const noexcept;
    [[nodiscard]] bool read_only() const noexcept;
    // Local deletion requires the original writer, a matching regular file and no
    // outstanding SQLite recovery files. The final attempt consumes the writer.
    [[nodiscard]] bool can_remove(const std::filesystem::path& file) const;
    [[nodiscard]] static bool remove_local(std::unique_ptr<Project> writer,
                                           const std::filesystem::path& file);
    [[nodiscard]] std::optional<Revision> latest() const;
    // Committed HTTP snapshots in source order, independent of the current History view.
    [[nodiscard]] std::vector<Revision> revisions() const;
    // Accept only approved, frozen inputs. Cancellation rolls back and returns nullopt.
    [[nodiscard]] std::optional<Revision> save(const har::Snapshot& snapshot,
                                               std::stop_token stop = {});
    [[nodiscard]] har::Snapshot load(const Revision& revision) const;

    // Append-only comparison snapshots. These never advance the observation revision.
    [[nodiscard]] std::int64_t save_note(const ComparisonNote& note);
    [[nodiscard]] std::vector<ComparisonNote> notes() const;
    [[nodiscard]] ComparisonNote note(std::int64_t result) const;
    [[nodiscard]] TextSources text_sources() const;

    // Capture one committed revision with its own notes. Restore only into a
    // fresh project, keeping its independent identity and the saved numbers.
    [[nodiscard]] RevisionBackup backup(const Revision& revision) const;
    // Validate an isolated, read-only backup payload before restoring.
    [[nodiscard]] RevisionBackup read_backup() const;
    void restore_backup(const RevisionBackup& backup);

    // Case-sensitive literal lookup over committed observations and notes.
    // Refreshes this connection's in-memory index on demand. Empty input has no hits.
    [[nodiscard]] std::vector<TextHit> find_text(std::string_view literal) const;
    void rebuild_text_index() const;

    // One immutable offline transcript per successful import, separate from HTTP history.
    [[nodiscard]] std::variant<har::ArchiveError, EventRevision>
    import_events(std::istream& source, const events::Review& review = {}, har::Limits limits = {},
                  std::stop_token stop = {});
    [[nodiscard]] std::optional<EventRevision> latest_events() const;
    [[nodiscard]] std::vector<EventRevision> event_revisions() const;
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
    std::optional<Revision> insert_snapshot(const har::Snapshot&, std::stop_token, std::int64_t);
    std::int64_t insert_note(const ComparisonNote&);
    void refresh_text_index() const;
    struct Storage;
    std::unique_ptr<Storage> storage;
};
} // namespace mapp
