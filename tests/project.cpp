#include "mapp/project.hpp"
#include "mapp/pinned.hpp"

#ifdef _MSC_VER
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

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
    replay_profiles(dir / "pins.db");
    check(fs::remove(dir / "pins.db"));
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
        check(sqlite3_exec(db.get(), "PRAGMA user_version=8", nullptr, nullptr, nullptr) ==
              SQLITE_OK);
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
