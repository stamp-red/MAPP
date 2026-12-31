#include "mapp/project.hpp"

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
    {
        Project project(path);
        check(Project::read_existing_id(path) == project.id());
        check(!project.latest());
        first = project.save(input).value();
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
        check(second.project == first.project && second.number == first.number + 1);
        check(reopened.load(second).policy == "review-v2" &&
              reopened.load(second).rows == prior.rows);
        Project other(dir / "other.db");
        check(other.id() != reopened.id() && !other.latest());
        (void)other.save(input);
        rejected([&] { (void)other.load(first); });
        rejected([&] { (void)reopened.load({first.project, 99}); });
    }
    {
        Project reopened(path, Project::Open::existing);
        check(reopened.latest() == second && reopened.load(first).rows == input.rows);
        check(reopened.load(second).rows[0].body == har::BodyState::removed);
    }
    fs::remove(path);
    fs::remove(dir / "other.db");
    check(fs::remove(dir));
    std::cout << "rollback, policy revisions, index rebuild and project isolation passed\n";
}
