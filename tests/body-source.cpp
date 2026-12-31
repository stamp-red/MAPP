#include "mapp/body.hpp"
#include "mapp/import_revision.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>

#ifdef _MSC_VER
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

using namespace mapp;
using namespace mapp::har;
namespace fs = std::filesystem;

void check(bool value) {
    if (!value)
        throw std::runtime_error("body provenance mismatch");
}

void check_legacy(const fs::path& path) {
    sqlite3* db = nullptr;
    check(sqlite3_open(path.string().c_str(), &db) == SQLITE_OK);
    check(sqlite3_exec(db, R"sql(
        PRAGMA application_id=0x4D415050;
        PRAGMA user_version=2;
        CREATE TABLE project(id TEXT NOT NULL);
        INSERT INTO project VALUES(lower(hex(randomblob(16))));
        CREATE TABLE revision(id INTEGER PRIMARY KEY, policy TEXT NOT NULL,
                              evicted INTEGER NOT NULL DEFAULT 0);
        INSERT INTO revision VALUES(1, 'review-v1', 0);
        CREATE TABLE entry(rev INTEGER, ordinal INTEGER, reason INTEGER, method TEXT,
                           route TEXT, status INTEGER, duration REAL, media INTEGER, body INTEGER,
                           content TEXT, PRIMARY KEY(rev,ordinal));
        INSERT INTO entry VALUES(1,1,-1,'GET','delivery',200,1.0,2,4,'Hi');
    )sql",
                       nullptr, nullptr, nullptr) == SQLITE_OK);
    check(sqlite3_close(db) == SQLITE_OK);
    Project project(path, Project::Open::existing);
    const auto legacy = project.load(project.latest().value());
    const auto& row = legacy.rows.at(0);
    check(row.text == "Hi" && row.representation() == BodyRepresentation::exported_text &&
          !row.original_bytes() && row.request_fields.empty() && row.response_fields.empty());
}

int main() {
    // The byte-preserving export supplied UTF-16LE with a BOM. Text alone cannot recover it.
    const std::string original("\xff\xfeH\0i\0", 6);
    const std::string prefix = R"({"request":{"method":"GET"},"response":{"status":200,"content":)";
    auto entry = [&](std::string content) { return prefix + content + R"(},"time":2})"; };
    const auto hi = entry(R"({"mimeType":"text/plain","text":"Hi"})");
    const auto archive =
        R"({"log":{"version":"1.2","entries":[)" + hi + "," + hi + "," + hi + "," +
        entry(R"({"mimeType":"text/plain","text":""})") + "," +
        entry(R"({"mimeType":"text/plain","text":"OMIT_ENCODED","encoding":"base64"})") + "," + hi +
        "," + hi + "," + entry(R"({})") + "," + hi + "]}}";
    const Review review = [](std::size_t n) -> std::optional<Approval> {
        if (n == 9)
            return {};
        return Approval{"GET", "delivery",
                        n == 6   ? Permission::redacted
                        : n == 7 ? Permission::truncated
                                 : Permission::approve};
    };
    DetailReview details;
    details[2].evidence = PreservedBytes{original};
    details[3].evidence = DerivedDisplay{};
    details[4].evidence = PreservedBytes{""};
    for (std::size_t i = 5; i <= 9; ++i)
        details[i].evidence = PreservedBytes{"OMIT_SOURCE"};

    std::istringstream plain(archive);
    const auto text_only = std::get<Snapshot>(import_archive(plain, review));
    check(text_only.rows.at(1).representation() == BodyRepresentation::exported_text &&
          !text_only.rows.at(1).original_bytes());
    const auto dir =
        fs::path("body-source-" +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(fs::create_directory(dir));
    auto path = dir / "project.db";
    check_legacy(path);
    Revision key;
    {
        Project project(path);
        std::istringstream stream(archive);
        auto report = import_revision(project, stream, review, {}, details);
        key = std::get<ImportedRevision>(report).revision;
        check(describe_import(report).find("OMIT_") == std::string::npos);
    }
    {
        Project project(path, Project::Open::existing);
        auto snapshot = project.load(key);
        auto& rows = snapshot.rows;
        using enum BodyRepresentation;
        check(rows.size() == 8 &&
              snapshot.skipped == std::vector<Rejection>{{9, Reason::excluded}});
        check(compare_body_text(rows[0], rows[1]) == Outcome{Decision::agree});
        check(compare_body_text(rows[1], rows[2]) == Outcome{Decision::agree});
        check(rows[0].representation() == exported_text && !rows[0].original_bytes());
        check(rows[1].representation() == preserved_bytes &&
              rows[1].original_bytes() == std::string_view(original));
        check(rows[2].representation() == derived_display && !rows[2].original_bytes());
        check(rows[3].representation() == preserved_bytes &&
              rows[3].original_bytes() == std::string_view{});
        check(rows[4].body == BodyState::unsupported && rows[5].body == BodyState::removed &&
              rows[6].body == BodyState::truncated && rows[7].body == BodyState::unavailable);
        for (std::size_t i = 4; i < rows.size(); ++i)
            check(rows[i].representation() == unavailable && !rows[i].original_bytes() &&
                  rows[i].text.empty());
        rows[4].evidence = PreservedBytes{"OMIT_INVALID"};
        check(!rows[4].original_bytes());
        try {
            (void)project.save(snapshot);
            return 1;
        } catch (const ProjectError&) {
        }
        check(project.latest() == key);
    }
    std::ifstream file(path, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(file), {}};
    check(!bytes.empty() && bytes.find("OMIT_") == std::string::npos);
    file.close();
    fs::remove(path);
    check(fs::remove(dir));

    std::istringstream oversized(archive), over_budget(archive);
    Limits limits;
    limits.entry_bytes = 256;
    details[2].evidence = PreservedBytes{std::string(257, 'x')};
    auto limited = std::get<Snapshot>(import_archive(oversized, review, limits, details));
    check(limited.skipped.at(0) == Rejection{2, Reason::oversize});
    limits.archive_bytes = archive.size();
    limits.entry_bytes = archive.size();
    details[2].evidence = PreservedBytes{std::string(archive.size(), 'x')};
    details[3].evidence = PreservedBytes{"x"};
    check(std::get<ArchiveError>(import_archive(over_budget, review, limits, details)) ==
          ArchiveError::limit);
    std::cout << "text equality, binary and empty originals, derived display, missing evidence and "
                 "limits passed\n";
}
