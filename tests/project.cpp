#include "mapp/project.hpp"
#include "history.hpp"
#include "mapp/pinned.hpp"

#ifdef _MSC_VER
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>

using namespace mapp;

namespace {
void check(bool value) {
    if (!value)
        throw std::runtime_error("project test failed");
}

template <class F> void rejected(F operation) {
    try {
        operation();
    } catch (const ProjectError&) {
        return;
    }
    check(false);
}

// One writer in this test process gets a bounded database file. Let the host VFS
// do the real page and journal I/O, including rollback after SQLITE_FULL.
struct TestVolume final : sqlite3_vfs {
    struct Pages final : sqlite3_io_methods {
        const sqlite3_io_methods* host = nullptr;
        sqlite3_int64 original = 0;
        mutable bool grew = false, full = false;
    } pages{};
    sqlite3_vfs* host = sqlite3_vfs_find(nullptr);

    explicit TestVolume(const std::filesystem::path& file) {
        check(host != nullptr);
        pages.original = static_cast<sqlite3_int64>(std::filesystem::file_size(file));
        static_cast<sqlite3_vfs&>(*this) = *host;
        zName = "mapp-test-volume";
        pNext = nullptr;
        xOpen = [](sqlite3_vfs* vfs, const char* name, sqlite3_file* handle, int flags, int* out) {
            auto& volume = *static_cast<TestVolume*>(vfs);
            const auto rc = volume.host->xOpen(volume.host, name, handle, flags, out);
            if (rc != SQLITE_OK || !(flags & SQLITE_OPEN_MAIN_DB) ||
                !(flags & SQLITE_OPEN_READWRITE) || volume.pages.host)
                return rc;
            auto& pages = volume.pages;
            pages.host = handle->pMethods;
            static_cast<sqlite3_io_methods&>(pages) = *pages.host;
            pages.xWrite = [](sqlite3_file* f, const void* data, int length, sqlite3_int64 start) {
                const auto& io = *static_cast<const Pages*>(f->pMethods);
                if (start + length > io.original + 64 * 1024) {
                    io.full = true;
                    return SQLITE_FULL;
                }
                const auto result = io.host->xWrite(f, data, length, start);
                if (result == SQLITE_OK && start + length > io.original)
                    io.grew = true;
                return result;
            };
            handle->pMethods = &pages;
            return rc;
        };
        check(sqlite3_vfs_register(this, 1) == SQLITE_OK);
    }
    TestVolume(const TestVolume&) = delete;
    TestVolume& operator=(const TestVolume&) = delete;
    ~TestVolume() {
        sqlite3_vfs_unregister(this);
    }
};

void interrupted_storage(const std::filesystem::path& path) {
    har::Snapshot prior;
    prior.rows = {{1, "GET", "delivery", 200, 1, har::MediaType::text_plain,
                   har::BodyState::present, "original"}};
    auto candidate = prior;
    candidate.rows[0].text = "retry-only";
    candidate.rows.push_back({3, "GET", "delivery", 200, 2, har::MediaType::text_plain,
                              har::BodyState::present, std::string(256 * 1024, 'x')});
    candidate.skipped.push_back({2, har::Reason::excluded});
    Revision first;
    {
        Project seed(path);
        first = seed.save(prior).value();
    }
    auto unchanged = [&](const Project& file) {
        check(file.revisions() == std::vector{first} && file.latest() == first);
        check(file.load(first).rows == prior.rows);
        check(file.find_text("retry-only").empty());
        rejected([&] { (void)file.load({first.project, first.number + 1}); });
    };
    auto* normal = sqlite3_vfs_find(nullptr);
    {
        TestVolume volume(path);
        Project writer(path, Project::Open::existing);
        unchanged(writer);
        rejected([&] { (void)writer.save(candidate); });
        check(volume.pages.grew && volume.pages.full);
        unchanged(writer);
        Project reader(path, Project::Open::read_only);
        unchanged(reader);
    }
    check(sqlite3_vfs_find(nullptr) == normal);
    const Revision next{first.project, first.number + 1};
    {
        Project retry(path, Project::Open::existing);
        unchanged(retry);
        check(retry.save(candidate) == next);
    }
    Project reopened(path, Project::Open::read_only);
    check(reopened.revisions() == std::vector{first, next} && reopened.latest() == next);
    check(reopened.load(first).rows == prior.rows);
    const auto saved = reopened.load(next);
    check(saved.rows == candidate.rows && saved.skipped == candidate.skipped);
    check(saved.route_ordinals.at("delivery") == std::vector<std::size_t>{1, 3});
    check(reopened.find_text("retry-only") == std::vector<TextHit>{{next, 1, 0}});
    std::cout << "SQLITE_FULL after page growth, rollback and single retry passed\n";
}

// Independent oracle: scan committed rows in source order and notes oldest first.
std::vector<TextHit> scan_text(const Project& project, const std::vector<Revision>& revisions,
                               std::string_view literal) {
    std::vector<TextHit> matches;
    auto contains = [&](const std::string& value) {
        return !literal.empty() && value.find(literal) != value.npos;
    };
    auto notes = project.notes();
    std::reverse(notes.begin(), notes.end());
    for (const auto& source : revisions) {
        for (const auto& note : notes)
            if (note.source == source && (contains(note.name) || contains(note.author) ||
                                          contains(note.tags) || contains(note.note)))
                matches.push_back({source, 0, note.result});
        const auto snapshot = project.load(source);
        for (const auto& row : snapshot.rows) {
            bool found = contains(row.method) || contains(row.route) ||
                         (row.representation() != har::BodyRepresentation::unavailable &&
                          contains(row.text)) ||
                         (row.case_id && contains(row.case_id->value));
            for (const auto& field : row.request_fields)
                found |= contains(field.name) || contains(field.value);
            for (const auto& field : row.response_fields)
                found |= contains(field.name) || contains(field.value);
            if (found)
                matches.push_back({source, row.ordinal, 0});
        }
    }
    return matches;
}

void text_index(const std::filesystem::path& path, const std::filesystem::path& other) {
    const std::string cafe = "caf\xc3\xa9";
    const std::string binary("\0end", 4);
    const std::vector<std::string> terms{
        "",         "a",           "ab",         "abc",         "GET",
        "delivery", "GETdelivery", "X-Label",    "Header",      "Reply",
        "Cookie",   "case-7",      cafe,         "\xc3\xa9",    "cafe",
        "Caf",      binary,        "Title",      "Author",      "Tag",
        "earlier",  "later",       "only-label", "never-index", "review-details-v1"};
    std::vector<Revision> revisions;
    std::vector<std::vector<TextHit>> expected;
    {
        Project project(path);
        check(project.find_text(cafe).empty());
        har::Snapshot input;
        input.policy = "review-details-v1";
        har::Record row{1,
                        "GET",
                        "delivery",
                        200,
                        1,
                        har::MediaType::text_plain,
                        har::BodyState::present,
                        cafe + " abx bcx " + cafe + binary};
        row.request_fields = {{1, "X-Label", har::FieldState::present, "Header"}};
        row.response_fields = {{1, "X-Other", har::FieldState::present, "Reply"},
                               {2, "Cookie", har::FieldState::removed, ""}};
        row.evidence = har::PreservedBytes{"never-index"};
        row.case_id = har::CaseId{"case-7", "entry._mappCaseId", input.policy};
        input.rows = {row,
                      row,
                      {4, "GET", "only-label", 404, 0, har::MediaType::unavailable,
                       har::BodyState::removed, ""},
                      {5, "GET", "unavailable", 200, 1, har::MediaType::unsupported,
                       har::BodyState::present, "never-index"}};
        input.rows[1].ordinal = 3;
        input.skipped = {{2, har::Reason::excluded}};
        const auto first = project.save(input).value();
        revisions.push_back(first);
        check(project.find_text(cafe) == std::vector<TextHit>{{first, 1, 0}, {first, 3, 0}});
        check(project.find_text("never-index").empty());

        ComparisonNote note{first, 1, 3, {}, "Title", "Author", "Tag", cafe + " earlier"};
        const auto original = project.save_note(note);
        const auto frozen = project.text_sources();
        check(frozen.revisions == revisions &&
              frozen.results == std::vector<std::int64_t>{original});
        check(project.note(original).note == note.note);
        check(project.find_text("earlier") == std::vector<TextHit>{{first, 0, original}});

        // A rolled-back save must leave no index entries, even if its ID is reused.
        auto invalid = input;
        invalid.rows.front().text = "never-index";
        invalid.skipped = {{3, har::Reason::invalid}};
        rejected([&] { (void)project.save(invalid); });
        check(project.find_text("never-index").empty());
        revisions.push_back(project.save(input).value());
        check(project.find_text(cafe).size() == 5);

        // Editing the annotation appends a result on the older observation revision.
        note.note = cafe + " later";
        const auto edited = project.save_note(note);
        check(frozen.revisions.size() == 1 && frozen.results.size() == 1);
        const auto all = project.text_sources();
        check(all.revisions == revisions &&
              all.results == std::vector<std::int64_t>{original, edited});
        check(project.note(original).note == cafe + " earlier" &&
              project.note(edited).note == cafe + " later");
        rejected([&] { (void)project.note(edited + 1); });
        check(project.find_text("later") == std::vector<TextHit>{{first, 0, edited}});
        check(project.find_text("earlier") == std::vector<TextHit>{{first, 0, original}});
        for (const auto& term : terms) {
            expected.push_back(scan_text(project, revisions, term));
            check(project.find_text(term) == expected.back());
        }
        project.rebuild_text_index();
        for (std::size_t i = 0; i < terms.size(); ++i)
            check(project.find_text(terms[i]) == expected[i]);

        Project second(other);
        const auto separate = second.save(input).value();
        check(second.find_text(cafe) == std::vector<TextHit>{{separate, 1, 0}, {separate, 3, 0}});
        check(second.find_text("later").empty());
    }
    Project reopened(path, Project::Open::existing);
    for (std::size_t i = 0; i < terms.size(); ++i)
        check(reopened.find_text(terms[i]) == expected[i]);
}

void check_writer(const std::filesystem::path& path) {
    rejected([&] { Project missing(path, Project::Open::read_only); });
    check(!std::filesystem::exists(path));
    auto writer = std::make_unique<Project>(path);
    check(!writer->read_only());
    har::Snapshot input;
    input.rows = {
        {1, "GET", "a", 200, 1, har::MediaType::text_plain, har::BodyState::present, "a"},
        {2, "GET", "b", 200, 2, har::MediaType::text_plain, har::BodyState::present, "b"}};
    const auto first = writer->save(input).value();
    const ComparisonNote note{first, 1, 2, {}, "First", "Reader", "", ""};
    check(writer->save_note(note) == 1);
    // The CLI can inspect a project even while a desktop writer holds its lease.
    std::string name = path.string();
    char program[] = "mapp", command[] = "compare-saved", one[] = "1", two[] = "2";
    char* argv[] = {program, command, name.data(), one, one, one, two, nullptr};
    check(cli::history(7, argv) == 1);
    for (auto mode : {Project::Open::initialize, Project::Open::existing}) {
        try {
            Project duplicate(path.parent_path() / "." / path.filename(), mode);
            check(false);
        } catch (const ProjectWriterBusy&) {
        }
    }

    Project reader(path, Project::Open::read_only);
    check(reader.read_only() && reader.id() == writer->id() && reader.latest() == first);
    check(reader.load(first).rows == input.rows && reader.notes().front().source == first);
    rejected([&] { (void)reader.save(input); });
    rejected([&] { (void)reader.save_note(note); });
    rejected([&] { (void)reader.reserve_live_generation(); });
    check(writer->latest() == first && writer->notes().size() == 1);
    check(writer->reserve_live_generation() == 1);
    input.rows.front().text = "updated";
    const auto second = writer->save(input).value();
    check(reader.latest() == second && reader.load(second).rows == input.rows);
    writer.reset();
    rejected([&] { (void)reader.save(input); });
    Project reopened(path, Project::Open::existing);
    check(!reopened.read_only() && reopened.latest() == second &&
          reopened.load(first).rows.front().text == "a");
}

void replay_profiles(const std::filesystem::path& path) {
    auto defaults = SavedProfile::distinct_v1;
    auto compare = [](ProfilePin pin, const har::Snapshot& source) {
        auto result = compare_pinned(pin, source.rows[0].text, source.rows[1].text);
        return std::get<ValueView>(std::get<ValueResult>(result)).agree;
    };
    {
        Project project(path);
        har::Snapshot input;
        input.rows = {
            {1, "GET", "a", 200, 1, har::MediaType::text_plain, har::BodyState::present, "a\na\nb"},
            {2, "GET", "b", 200, 1, har::MediaType::text_plain, har::BodyState::present, "b\na"}};
        check(compare(profile_pin(defaults), input));
        ComparisonNote note{
            project.save(input).value(), 1, 2, {defaults}, "First", "Reader", "", ""};
        check(project.save_note(note) == 1);
        note.name = "Future";
        check(project.save_note(note) == 2);
        input.rows[1].text = "c";
        check(project.save(input).has_value());
    }

    // Same schema, newer profile. Truncating to 32 bits would turn it back into distinct-v1.
    const auto filename = path.u8string();
    sqlite3* db = nullptr;
    check(sqlite3_open_v2(reinterpret_cast<const char*>(filename.c_str()), &db,
                          SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    check(sqlite3_exec(db, "UPDATE comparison_note SET profile=4294967298 WHERE result=2", nullptr,
                       nullptr, nullptr) == SQLITE_OK);
    check(sqlite3_close(db) == SQLITE_OK);
    defaults = SavedProfile::preserved_v1;
    Project reopened(path, Project::Open::existing);
    auto notes = reopened.notes();
    check(notes.size() == 2);
    const auto pin = notes.back().selection.pin();
    check(pin.id == SavedProfile::distinct_v1 && pin.version == 1 &&
          pin.input == Representation::text &&
          pin.options == "endings=lf-or-crlf,order=ignore,repeats=ignore,values=exact");
    const auto original = reopened.load(notes.back().source);
    check(compare(pin, original));
    check(!compare(profile_pin(defaults), original));
    check(!compare(pin, reopened.load(reopened.latest().value())));
    auto& future = notes.front();
    check(static_cast<std::int64_t>(future.selection.profile) == 4294967298LL);
    auto unsupported = compare_pinned(future.selection.pin(), "a", "a");
    check(std::get<ProfileProblem>(unsupported).reason == InvalidRequest::unsupported_profile);
    {
        Project copy(path.parent_path() / "pins-copy.db");
        auto saved = reopened.backup(future.source);
        rejected([&] { (void)reopened.backup({"other", future.source.number}); });
        rejected([&] { reopened.restore_backup(saved); });
        Project reader(path, Project::Open::read_only);
        rejected([&] { reader.restore_backup(saved); });
        rejected([&] { (void)reader.read_backup(); });
        copy.restore_backup(saved);
        rejected([&] { copy.restore_backup(saved); });
        check(copy.id() != reopened.id());
        check(copy.revisions() == std::vector<Revision>{{copy.id(), 1}});
        check(copy.load(*copy.latest()).rows == original.rows);
        auto expected = notes;
        for (auto& note : expected)
            note.source.project = copy.id();
        check(copy.notes() == expected);
        Project inspect(path.parent_path() / "pins-copy.db", Project::Open::read_only);
        check(inspect.read_backup().results() == 2);
        check(copy.save(original)->number == 2);
        rejected([&] { (void)inspect.read_backup(); });
    }
    future.result = 0;
    rejected([&] { (void)reopened.save_note(future); });
    future.selection.profile = SavedProfile::preserved_bytes_v1;
    rejected([&] { (void)reopened.save_note(future); });
}
} // namespace

int main() {
    namespace fs = std::filesystem;
    rejected([] { Project memory(":memory:"); });
    rejected([] { Project uri("file::memory:"); });
    rejected([] { (void)Project::read_existing_id(":memory:"); });
    rejected([] { (void)Project::read_existing_id("file::memory:"); });
    const auto dir = fs::path(
        "storage-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(fs::create_directory(dir));
    const auto service_file = dir / "service-id.db";
    const std::string service_id = "1234567890abcdef1234567890abcdef";
    rejected([&] {
        Project invalid(service_file, Project::Open::initialize, {},
                        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    });
    check(!fs::exists(service_file));
    {
        Project initialized(service_file, Project::Open::initialize, {}, service_id);
        check(initialized.id() == service_id &&
              Project::read_existing_id(service_file) == service_id);
    }
    rejected([&] {
        Project relabeled(service_file, Project::Open::initialize, {},
                          "fedcba0987654321fedcba0987654321");
    });
    check(Project::read_existing_id(service_file) == service_id);
    check(fs::remove(service_file));
    interrupted_storage(dir / "quota.db");
    check(fs::remove(dir / "quota.db"));
    text_index(dir / "search.db", dir / "separate.db");
    check(fs::remove(dir / "search.db") && fs::remove(dir / "separate.db"));
    check_writer(dir / "writer.db");
    check(fs::remove(dir / "writer.db"));
    replay_profiles(dir / "pins.db");
    check(fs::remove(dir / "pins.db") && fs::remove(dir / "pins-copy.db"));
    const auto path = dir / "example.db";
    rejected([&] { Project missing(path, Project::Open::existing); });
    rejected([&] { (void)Project::read_existing_id(path); });
    check(!fs::exists(path));
    std::ofstream(path).close();
    rejected([&] { Project blank(path, Project::Open::existing); });
    rejected([&] { (void)Project::read_existing_id(path); });
    check(fs::file_size(path) == 0);
    har::Snapshot input;
    input.rows = {
        {2, "GET", "delivery", 200, 1.5, har::MediaType::text_plain, har::BodyState::present,
         std::string("a\0b", 3)},
        {3, "GET", "delivery", 200, 0, har::MediaType::text_plain, har::BodyState::present, ""}};
    input.skipped = {{1, har::Reason::excluded}, {4, har::Reason::invalid}};
    input.route_ordinals["stale"] = {99};
    Revision first, second;
    ComparisonNote note;
    {
        Project project(path);
        check(Project::read_existing_id(path) == project.id());
        check(!project.latest());
        first = project.save(input).value();
        note = {first,
                2,
                3,
                {SavedProfile::lines_v1, false, false, 1, 0},
                "Gap",
                "Local reviewer",
                "review, first",
                "Check this row.\nSecond line",
                true};
        check(project.notes().empty());
        note.result = project.save_note(note);
        check(note.result > 0);
        rejected([&] { (void)project.save_note(note); });
        for (auto invalid : {0, 1, 4, 99}) {
            auto bad = note;
            bad.result = 0;
            bad.a = static_cast<std::size_t>(invalid);
            rejected([&] { (void)project.save_note(bad); });
        }
        auto bad = note;
        bad.result = 0;
        bad.selection.profile = SavedProfile::json_v1;
        rejected([&] { (void)project.save_note(bad); });
        bad.selection = {};
        bad.note.assign(8193, 'a');
        rejected([&] { (void)project.save_note(bad); });
        check(project.notes() == std::vector{note});
        std::stop_source interrupt;
        interrupt.request_stop();
        check(!project.save(input, interrupt.get_token()));
        // Fail after inserting both approved records. The conflicting ordinal must roll back
        // everything.
        auto invalid = input;
        invalid.skipped.push_back({5, har::Reason::oversize});
        invalid.skipped[1].ordinal = 3;
        rejected([&] { (void)project.save(invalid); });
        check(project.latest() == first);
    }
    const auto metadata = dir / "metadata.db";
    // A current file must have the notebook table. A v8 file gains it without changing r1.
    check(fs::copy_file(path, metadata));
    {
        sqlite3* raw = nullptr;
        const auto filename = metadata.u8string();
        check(sqlite3_open_v2(reinterpret_cast<const char*>(filename.c_str()), &raw,
                              SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        check(sqlite3_exec(db.get(), "DROP TABLE comparison_note", nullptr, nullptr, nullptr) ==
              SQLITE_OK);
        rejected([&] { Project invalid(metadata, Project::Open::existing); });
        // This copied current file is reduced to a true v8 shape before the
        // Synthetic downgrade. Remove later WS and rule tables so migration
        // replays a real v8 shape rather than colliding with newer tables.
        check(sqlite3_exec(db.get(),
                           "DROP TABLE replay_intent; "
                           "DROP TABLE proxy_rule_snapshot; DROP TABLE proxy_rule_meta; "
                           "DROP TABLE live_ws_message; DROP TABLE live_ws_meta; "
                           "PRAGMA user_version=8", nullptr, nullptr, nullptr) ==
              SQLITE_OK);
        rejected([&] { Project outdated(metadata, Project::Open::read_only); });
        Project upgraded(metadata, Project::Open::existing);
        check(upgraded.notes().empty() && upgraded.latest() == first &&
              upgraded.load(first).rows == input.rows);
    }
    check(fs::remove(metadata));
    check(fs::copy_file(path, metadata));
    {
        sqlite3* raw_metadata = nullptr;
        const auto filename = metadata.u8string();
        check(sqlite3_open_v2(reinterpret_cast<const char*>(filename.c_str()), &raw_metadata,
                              SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw_metadata, sqlite3_close);
        check(sqlite3_exec(db.get(), "PRAGMA user_version=1", nullptr, nullptr, nullptr) ==
              SQLITE_OK);
        check(Project::read_existing_id(metadata) == first.project);
        sqlite3_stmt* raw_version = nullptr;
        check(sqlite3_prepare_v2(db.get(), "PRAGMA user_version", -1, &raw_version, nullptr) ==
              SQLITE_OK);
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> version(raw_version,
                                                                           sqlite3_finalize);
        check(sqlite3_step(version.get()) == SQLITE_ROW &&
              sqlite3_column_int(version.get(), 0) == 1);
        version.reset();
        check(sqlite3_exec(db.get(), "UPDATE project SET id='AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA'",
                           nullptr, nullptr, nullptr) == SQLITE_OK);
        rejected([&] { (void)Project::read_existing_id(metadata); });
        check(sqlite3_exec(db.get(), "UPDATE project SET id='aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa'",
                           nullptr, nullptr, nullptr) == SQLITE_OK);
        check(sqlite3_exec(db.get(), "PRAGMA application_id=0", nullptr, nullptr, nullptr) ==
              SQLITE_OK);
        rejected([&] { (void)Project::read_existing_id(metadata); });
    }
    check(fs::remove(metadata));
    {
        Project reopened(path, Project::Open::existing);
        check(Project::read_existing_id(path) == reopened.id());
        // A live writer holds SQLite's reserved write lock. Identity lookup
        // must still work without requesting another writer transaction.
        sqlite3* raw_writer = nullptr;
        const auto filename = path.u8string();
        check(sqlite3_open_v2(reinterpret_cast<const char*>(filename.c_str()), &raw_writer,
                              SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(raw_writer, sqlite3_close);
        check(sqlite3_exec(writer.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) ==
              SQLITE_OK);
        check(Project::read_existing_id(path) == reopened.id());
        auto next = note;
        next.result = 0;
        rejected([&] { (void)reopened.save_note(next); });
        check(sqlite3_exec(writer.get(), "ROLLBACK", nullptr, nullptr, nullptr) == SQLITE_OK);
        check(reopened.latest() == first && reopened.id() == first.project);
        auto prior = reopened.load(first);
        check(prior.policy == input.policy && prior.rows == input.rows &&
              prior.skipped == input.skipped);
        check(prior.route_ordinals.size() == 1 &&
              prior.route_ordinals.at("delivery") == std::vector<std::size_t>{2, 3});
        prior.policy = "review-v2";
        prior.rows[0].body = har::BodyState::removed;
        rejected([&] { (void)reopened.save(prior); });
        prior.rows[0].text.clear();
        second = reopened.save(prior).value();
        next.source = second;
        rejected([&] { (void)reopened.save_note(next); });
        next.source = first;
        check(reopened.notes() == std::vector{note});
        check(second.project == first.project && second.number == first.number + 1);
        check(reopened.load(second).policy == "review-v2" &&
              reopened.load(second).rows == prior.rows);
        Project other(dir / "other.db");
        check(other.id() != reopened.id() && !other.latest());
        (void)other.save(input);
        rejected([&] { (void)other.save_note(next); });
        check(other.notes().empty());
        next.selection = {SavedProfile::preserved_v1, false, true};
        next.result = reopened.save_note(next);
        check(next.result != note.result && reopened.notes() == std::vector{next, note});
        rejected([&] { (void)other.load(first); });
        rejected([&] { (void)reopened.load({first.project, 99}); });
    }
    {
        Project reopened(path, Project::Open::existing);
        check(reopened.latest() == second && reopened.load(first).rows == input.rows);
        check(reopened.load(second).rows[0].body == har::BodyState::removed);
        check(reopened.notes().size() == 2 && reopened.notes().back() == note);
    }
    fs::remove(path);
    fs::remove(dir / "other.db");
    check(fs::remove(dir));
    std::cout << "rollback, policy revisions, index rebuild and project isolation passed\n";
}
