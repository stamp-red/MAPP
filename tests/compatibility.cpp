#include "mapp/project.hpp"
#include "mapp/verify.hpp"

#ifdef _MSC_VER
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>

namespace {
using namespace mapp;
using namespace std::string_view_literals;

void check(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

template <class F> void refused(F action) {
    try {
        action();
    } catch (const ProjectError&) {
        return;
    }
    throw std::runtime_error("project operation unexpectedly permitted");
}

// A test-only VFS in a fresh child. Leave the process immediately after syncing
// the migrated main database and BEFORE SQLite can remove the rollback journal.
// The host implementation still performs all page/journal writes and real syncs.
struct StopAtDatabaseSync : sqlite3_vfs {
    sqlite3_vfs* host = sqlite3_vfs_find(nullptr);
    struct Methods : sqlite3_io_methods {
        const sqlite3_io_methods* original = nullptr;
    } methods{};
    StopAtDatabaseSync() {
        check(host != nullptr, "no SQLite VFS");
        static_cast<sqlite3_vfs&>(*this) = *host;
        zName = "mapp-compatibility-interrupt";
        pNext = nullptr;
        xOpen = [](sqlite3_vfs* vfs, const char* name, sqlite3_file* file, int flags, int* out) {
            auto& self = *static_cast<StopAtDatabaseSync*>(vfs);
            const int rc = self.host->xOpen(self.host, name, file, flags, out);
            if (rc != SQLITE_OK || !(flags & SQLITE_OPEN_MAIN_DB) ||
                !(flags & SQLITE_OPEN_READWRITE))
                return rc;
            auto& methods = self.methods;
            methods.original = file->pMethods;
            static_cast<sqlite3_io_methods&>(methods) = *methods.original;
            methods.xSync = [](sqlite3_file* db, int sync_flags) -> int {
                const auto& wrapped = *static_cast<const Methods*>(db->pMethods);
                const int result = wrapped.original->xSync(db, sync_flags);
                if (result == SQLITE_OK)
                    std::_Exit(86);
                return result;
            };
            file->pMethods = &methods;
            return rc;
        };
        check(sqlite3_vfs_register(this, 1) == SQLITE_OK, "unable to install test VFS");
    }
    ~StopAtDatabaseSync() {
        sqlite3_vfs_unregister(this);
    }
};

// Check the saved inputs through the same read-only Project API used by the
// workbench. Older formats must not gain observations invented by a migration.
void check_project(const char* path, int source_version) {
    Project db(path, Project::Open::read_only);
    const Revision first{"1234567890abcdef1234567890abcdef", 1};
    check(db.read_only() && db.id() == first.project && db.latest() == first &&
              db.revisions() == std::vector{first},
          "project identity or revision sequence changed");
    const auto s = db.load(first);
    har::Record left{
        1, "GET", "parcel", 200, 1.5, har::MediaType::text_plain, har::BodyState::present, "large"};
    har::Record right{
        3, "GET", "parcel", 200, 2, har::MediaType::text_plain, har::BodyState::present, "small"};
    if (source_version >= 3)
        left.request_fields.push_back({2, "X-Size", har::FieldState::present, "large"});
    if (source_version >= 4) {
        left.evidence = har::PreservedBytes{std::string("\0large", 6)};
        right.evidence = har::DerivedDisplay{};
    }
    if (source_version >= 5) {
        auto& timing = left.timing.emplace();
        timing.start = har::StartTime{"2000-01-01T00:00:00.125Z", {946684800, 125000000}, 0, 3};
        timing.phases_ms.at(static_cast<std::size_t>(har::Phase::wait)) = 0.25;
    }
    if (source_version >= 7)
        left.case_id = har::CaseId{"parcel-7", "entry._mappCaseId", "review-details-v1"};
    check(s.policy == (source_version >= 7 ? "review-details-v1" : "review-v1") &&
              s.evicted == (source_version >= 2 ? 1U : 0U) && s.rows == std::vector{left, right} &&
              s.skipped == std::vector<har::Rejection>{{2, har::Reason::excluded}} &&
              s.route_ordinals.size() == 1 &&
              s.route_ordinals.at("parcel") == std::vector<std::size_t>{1, 3},
          "historical saved observation or migration default changed");

    const bool live = source_version >= 6;
    const LiveSnapshot live_data{{}, live ? 3U : 0U};
    check(db.live_journal() == live_data && db.latest_live().has_value() == live,
          "live state changed");
    if (live) {
        const LiveRevision key{first.project, 1};
        check(db.latest_live() == key && db.load_live(key) == live_data, "live revision changed");
    }
    const EventRevision events_key{first.project, 1};
    if (source_version >= 8) {
        const events::Event expected{1,
                                     {events::Protocol::sse, "parcel"},
                                     events::Direction::received,
                                     {},
                                     {},
                                     har::BodyState::present,
                                     "packed"};
        check(db.event_revisions() == std::vector{events_key} &&
                  db.load_events(events_key).records == std::vector<events::Record>{expected},
              "saved event changed");
    } else
        check(db.event_revisions().empty(), "invented an event revision");
    std::vector<ComparisonNote> notes;
    if (source_version >= 9)
        notes.push_back(
            {first, 1, 3, {}, "Size change", "Fixture", "parcel", "Two sizes", true, 1});
    check(db.notes() == notes, "notebook changed");
    refused([&] { (void)db.save(s); });
}

void check_bundle(const char* path, int version) {
    using namespace mapp::evidence;
    std::ifstream file(path, std::ios::binary);
    check(file.good(), "could not open specimen");
    const std::string bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const auto view = inspect_frame(bytes);
    const auto strict = validate_frame(bytes);
    const auto report = verify_frame(bytes);
    if (version == 1) {
        const ApprovedLines inputs{
            "standard\nstandard\nexpress\n", "standard\nexpress\n",
            "The first or the second copy of standard can match. Both choices keep express.\n"};
        const auto output = serialize(inputs);
        check(std::get<SerializedBundle>(output).bytes == bytes &&
                  std::holds_alternative<ValidatedFrame>(view) &&
                  std::holds_alternative<ValidatedFrame>(strict) && !report.frame_error &&
                  report.integrity == Integrity::matched &&
                  report.reproduction == Reproduction::matched &&
                  report.recomputed == Outcome{Decision::different},
              "v1 canonical bytes or verification changed");
    } else {
        const auto& newer = std::get<NewerBundle>(view);
        check(newer.version() == 2 && newer.original_bytes() == bytes &&
                  newer.member("manifest.txt").value().ends_with("display-label Carrier\n"sv) &&
                  std::get<FrameError>(strict) == FrameError::unsupported_version &&
                  report.frame_error == FrameError::unsupported_version &&
                  report.integrity == Integrity::unchecked &&
                  report.reproduction == Reproduction::unchecked && !report.recomputed,
              "future manifest treated as v1 or input lost");
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 4, "expected operation, specimen and source version");
        std::string_view op(argv[1]);
        const int version = std::stoi(argv[3]);
        if (op == "interrupt") {
            StopAtDatabaseSync stop;
            Project project(argv[2], Project::Open::existing);
            throw std::runtime_error("migration never reached the main database sync");
        } else if (op == "refuse-read" || op == "refuse-write") {
            refused([&] {
                Project project(argv[2], op == "refuse-read" ? Project::Open::read_only
                                                             : Project::Open::existing);
            });
        } else if (op == "read")
            check_project(argv[2], version);
        else if (op == "bundle")
            check_bundle(argv[2], version);
        else
            throw std::runtime_error("unknown compatibility operation");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
