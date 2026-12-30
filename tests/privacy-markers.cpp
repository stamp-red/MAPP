#include "privacy-markers.hpp"
#include "mapp/import_revision.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace fixture = mapp::fixtures::privacy;
using fixture::Id;
using Markers = std::set<Id>;

struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void require(bool ok, const char* message) {
    if (!ok)
        throw Failure(message);
}

std::string_view bytes(Id id) {
    return fixture::marker(id).bytes;
}

std::string names(const Markers& ids) {
    if (ids.empty())
        return "none";
    std::string result;
    for (Id id : ids) {
        if (!result.empty())
            result += ',';
        result += fixture::marker(id).id;
    }
    return result;
}

struct Inspection {
    Markers found;
    Markers missing;
    Markers forbidden;
    bool clean() const {
        return missing.empty() && forbidden.empty();
    }
};

// The same exact-byte detector checks every real artifact and the deliberate contamination.
Inspection inspect(std::string_view content, const Markers& required, const Markers& permitted) {
    Inspection result;
    for (std::size_t n = 0; n < fixture::markers.size(); ++n) {
        const auto id = static_cast<Id>(n);
        if (content.find(bytes(id)) != content.npos)
            result.found.insert(id);
    }
    for (Id id : required) {
        if (!result.found.contains(id))
            result.missing.insert(id);
    }
    for (Id id : result.found) {
        if (!permitted.contains(id))
            result.forbidden.insert(id);
    }
    return result;
}

std::size_t observations = 0;
std::size_t file_reads = 0;

void record(std::string_view label, std::string_view artifact_class, const Markers& required,
            const Markers& permitted, const Inspection& result, std::string_view decision) {
    ++observations;
    std::cout << label << " | " << artifact_class << " | " << names(required) << " | "
              << names(permitted) << " | " << names(result.found) << " | " << decision << '\n';
}

void verify(std::string_view label, std::string_view artifact_class, std::string_view content,
            const Markers& required, const Markers& permitted) {
    const auto result = inspect(content, required, permitted);
    record(label, artifact_class, required, permitted, result, result.clean() ? "pass" : "fail");
    require(result.clean(), "marker location mismatch");
}

std::string read_file(const fs::path& path, bool require_content = true) {
    std::ifstream input(path, std::ios::binary);
    require(input.is_open(), "required artifact could not be opened");
    std::string content{std::istreambuf_iterator<char>(input), {}};
    require(!input.bad(), "required artifact could not be read");
    require(!require_content || !content.empty(), "required artifact was empty");
    ++file_reads;
    return content;
}

void write_file(const fs::path& path, std::string_view content) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    require(output.is_open(), "test artifact could not be created");
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    require(output.good(), "test artifact could not be written");
}

struct OwnedDirectory {
    fs::path root;
    fs::path source;
    fs::path derived;
    fs::path control;

    OwnedDirectory() {
        const auto seed = std::chrono::steady_clock::now().time_since_epoch().count();
        for (int n = 0; n < 16; ++n) {
            auto candidate = fs::temp_directory_path() /
                             ("mapp-privacy-" + std::to_string(seed) + "-" + std::to_string(n));
            std::error_code error;
            if (fs::create_directory(candidate, error)) {
                root = std::move(candidate);
                break;
            }
            require(!error, "private test directory could not be created");
        }
        require(!root.empty(), "private test directory name collision");
        source = root / "source";
        derived = root / "derived";
        control = root / "control";
        require(fs::create_directory(source) && fs::create_directory(derived) &&
                    fs::create_directory(control),
                "private test subdirectory could not be created");
    }
    ~OwnedDirectory() {
        std::error_code ignored;
        if (!root.empty())
            fs::remove_all(root, ignored);
    }
    OwnedDirectory(const OwnedDirectory&) = delete;
    OwnedDirectory& operator=(const OwnedDirectory&) = delete;
};

// These source values are explicit; the expected-location sets below do not use parsed output.
std::string source_text(bool a) {
    const auto note = a ? Id::note_a : Id::note_b;
    const auto comment = a ? Id::comment_a : Id::comment_b;
    const auto key = a ? Id::unsupported_key_a : Id::unsupported_key_b;
    const auto approved = a ? Id::approved_a : Id::approved_b;
    const auto withheld = a ? Id::withheld_a : Id::withheld_b;
    const auto invalid = a ? Id::invalid_a : Id::invalid_b;
    const auto excluded = a ? Id::excluded_a : Id::excluded_b;
    std::ostringstream out;
    out << R"({"log":{"version":"1.2","comment":")" << bytes(comment) << R"(","entries":[)"
        << R"({"time":1,"_note":")" << bytes(note) << R"(",")" << bytes(key)
        << R"(":"ignored","request":{"method":"GET"},"response":{"status":200,"content":{"mimeType":"text/plain","text":")"
        << bytes(approved) << R"("}}},)"
        << R"({"time":2,"request":{"method":"GET"},"response":{"status":200,"content":{"mimeType":"text/plain","text":")"
        << bytes(withheld) << R"("}}},)"
        << R"({"time":3,"request":{"method":"GET"},"response":{"status":700,"content":{"mimeType":"text/plain","text":")"
        << bytes(invalid) << R"("}}},)"
        << R"({"time":4,"request":{"method":"GET"},"response":{"status":200,"content":{"mimeType":"text/plain","text":")"
        << bytes(excluded) << R"("}}}]}})";
    return out.str();
}

// The location table is independent of the importer's projection and the SQLite writer.
Markers source_markers(bool a) {
    if (a)
        return {Id::note_a,    Id::comment_a,  Id::unsupported_key_a, Id::excluded_a,
                Id::invalid_a, Id::withheld_a, Id::approved_a};
    return {Id::note_b,    Id::comment_b,  Id::unsupported_key_b, Id::excluded_b,
            Id::invalid_b, Id::withheld_b, Id::approved_b};
}

mapp::har::Review review_for_this_input() {
    return [](std::size_t ordinal) -> std::optional<mapp::har::Approval> {
        if (ordinal == 1)
            return mapp::har::Approval{"GET", "delivery-options", mapp::har::Permission::approve};
        if (ordinal == 2 || ordinal == 3)
            return mapp::har::Approval{"GET", "delivery-options", mapp::har::Permission::omit};
        return std::nullopt;
    };
}

std::string snapshot_fields(const mapp::har::Snapshot& snapshot) {
    std::ostringstream out;
    out << snapshot.policy << '\n' << snapshot.evicted << '\n';
    for (const auto& row : snapshot.rows)
        out << row.ordinal << '|' << row.method << '|' << row.route << '|' << row.status << '|'
            << row.duration_ms << '|' << static_cast<int>(row.media_type) << '|'
            << static_cast<int>(row.body) << '|' << row.text << '\n';
    for (const auto& skipped : snapshot.skipped)
        out << skipped.ordinal << '|' << mapp::reason_code(skipped.reason) << '\n';
    return out.str();
}

std::string index_fields(const mapp::har::Snapshot& snapshot) {
    std::ostringstream out;
    for (const auto& [route, ordinals] : snapshot.route_ordinals) {
        out << route;
        for (auto ordinal : ordinals)
            out << '|' << ordinal;
        out << '\n';
    }
    return out.str();
}

void check_snapshot(const mapp::har::Snapshot& snapshot, bool a, std::string_view stage) {
    const auto approved = a ? Id::approved_a : Id::approved_b;
    const auto expected_first = mapp::har::Record{1,
                                                  "GET",
                                                  "delivery-options",
                                                  200,
                                                  1,
                                                  mapp::har::MediaType::text_plain,
                                                  mapp::har::BodyState::present,
                                                  std::string(bytes(approved))};
    const auto expected_second = mapp::har::Record{2,
                                                   "GET",
                                                   "delivery-options",
                                                   200,
                                                   2,
                                                   mapp::har::MediaType::text_plain,
                                                   mapp::har::BodyState::removed,
                                                   ""};
    require(snapshot.policy == "review-v1" && snapshot.evicted == 0 &&
                snapshot.rows == std::vector<mapp::har::Record>{expected_first, expected_second} &&
                snapshot.skipped ==
                    (std::vector<mapp::har::Rejection>{{3, mapp::har::Reason::invalid},
                                                       {4, mapp::har::Reason::excluded}}) &&
                snapshot.route_ordinals ==
                    (std::map<std::string, std::vector<std::size_t>>{{"delivery-options", {1, 2}}}),
            "approved rows, skipped reasons or index mismatch");
    verify(stage, "snapshot", snapshot_fields(snapshot), {approved}, {approved});
    verify(stage, "route-index", index_fields(snapshot), {}, {});
}

void check_reopened(mapp::Project& project, const mapp::Revision& revision, bool a,
                    std::string_view stage) {
    require(project.id() == revision.project && project.latest() == revision,
            "project or revision identity mismatch");
    check_snapshot(project.load(revision), a, stage);
}

void check_cross_project(mapp::Project& project, const mapp::Revision& other) {
    try {
        (void)project.load(other);
    } catch (const mapp::ProjectError& error) {
        verify("cross-project", "diagnostic", error.what(), {}, {});
        return;
    }
    require(false, "foreign revision was accepted");
}

void inventory_sources(const OwnedDirectory& dir, const fs::path& a, const fs::path& b,
                       const std::string& original_a, const std::string& original_b) {
    std::vector<fs::directory_entry> entries;
    for (const auto& entry : fs::directory_iterator(dir.source))
        entries.push_back(entry);
    std::sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) {
        return left.path().filename() < right.path().filename();
    });
    std::size_t count = 0;
    for (const auto& entry : entries) {
        require(entry.is_regular_file(), "unexpected source artifact kind");
        if (entry.path() == a) {
            const auto content = read_file(a);
            require(content == original_a, "source A changed during import");
            verify("source-a-final", "source-bytes", content, source_markers(true),
                   source_markers(true));
        } else if (entry.path() == b) {
            const auto content = read_file(b);
            require(content == original_b, "source B changed during import");
            verify("source-b-final", "source-bytes", content, source_markers(false),
                   source_markers(false));
        } else {
            require(false, "unexpected source artifact");
        }
        ++count;
    }
    require(count == 2, "required source artifact missing");
    std::cout << "source artifacts | count 2 | pass\n";
}

std::size_t inventory_derived(const OwnedDirectory& dir) {
    const std::map<std::string, Markers> required{{"a.db", {Id::approved_a}},
                                                  {"b.db", {Id::approved_b}},
                                                  {"a.report", {}},
                                                  {"b.report", {}},
                                                  {"a.rejected.report", {}}};
    std::set<std::string> seen;
    std::size_t sidecars = 0;
    std::vector<fs::directory_entry> entries;
    for (const auto& entry : fs::directory_iterator(dir.derived))
        entries.push_back(entry);
    std::sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) {
        return left.path().filename() < right.path().filename();
    });
    for (const auto& entry : entries) {
        require(entry.is_regular_file(), "unexpected derived artifact kind");
        const auto name = entry.path().filename().string();
        verify("derived-name", "output-name", name, {}, {});
        if (auto it = required.find(name); it != required.end()) {
            const auto content = read_file(entry.path());
            verify(name, name.ends_with(".db") ? "database" : "report", content, it->second,
                   it->second);
            seen.insert(name);
            continue;
        }
        auto sidecar_project = [&]() -> std::optional<Id> {
            for (std::string_view suffix : {"-journal", "-wal", "-shm"}) {
                if (name == std::string("a.db") + std::string(suffix))
                    return Id::approved_a;
                if (name == std::string("b.db") + std::string(suffix))
                    return Id::approved_b;
            }
            return std::nullopt;
        }();
        require(sidecar_project.has_value(), "unrecognized derived artifact");
        const auto content = read_file(entry.path(), false);
        verify("sqlite-sidecar", "sidecar", content, {}, {*sidecar_project});
        ++sidecars;
    }
    require(seen.size() == required.size(), "required derived artifact missing");
    std::cout << "derived artifacts | count " << seen.size() + sidecars << " | sidecars "
              << sidecars << " | pass\n";
    return sidecars;
}

void check_control(const OwnedDirectory& dir) {
    const auto clean_file = dir.derived / "a.report";
    const auto contaminated_file = dir.control / "a.report.contaminated";
    const auto clean = inspect(read_file(clean_file), {}, {});
    record("control-clean", "report", {}, {}, clean, clean.clean() ? "pass" : "fail");
    require(clean.clean(), "clean control report failed detector");
    require(fs::copy_file(clean_file, contaminated_file), "control copy could not be created");
    {
        std::ofstream output(contaminated_file, std::ios::binary | std::ios::app);
        require(output.is_open(), "control copy could not be opened");
        output << bytes(Id::contamination);
        require(output.good(), "control contamination could not be written");
    }
    const auto contaminated = inspect(read_file(contaminated_file), {}, {});
    const bool detected = !contaminated.clean() && contaminated.missing.empty() &&
                          contaminated.forbidden == Markers{Id::contamination} &&
                          contaminated.found == Markers{Id::contamination};
    record("control-contaminated", "report", {}, {}, contaminated,
           detected ? "detected" : "missed");
    require(detected, "contaminated report was not rejected with the exact control marker");
    std::size_t count = 0;
    for (const auto& entry : fs::directory_iterator(dir.control)) {
        require(entry.is_regular_file() && entry.path() == contaminated_file,
                "unexpected control artifact");
        verify("control-name", "output-name", entry.path().filename().string(), {}, {});
        ++count;
    }
    require(count == 1, "control artifact missing");
    std::cout << "control artifacts | count 1 | pass\n";
}

void run() {
    OwnedDirectory dir;
    const auto source_a = dir.source / ("source-" + std::string(bytes(Id::source_a)) + ".har");
    const auto source_b = dir.source / ("source-" + std::string(bytes(Id::source_b)) + ".har");
    const auto original_a = source_text(true);
    const auto original_b = source_text(false);
    write_file(source_a, original_a);
    write_file(source_b, original_b);

    std::cout << "artifact | class | required IDs | permitted IDs | observed IDs | decision\n";
    verify("source-a-name", "source-name", source_a.filename().string(), {Id::source_a},
           {Id::source_a});
    verify("source-b-name", "source-name", source_b.filename().string(), {Id::source_b},
           {Id::source_b});
    verify("source-a-initial", "source-bytes", read_file(source_a), source_markers(true),
           source_markers(true));
    verify("source-b-initial", "source-bytes", read_file(source_b), source_markers(false),
           source_markers(false));

    {
        std::ifstream input(source_a, std::ios::binary);
        require(input.is_open(), "source A could not be opened for parsing");
        const auto parsed = mapp::har::import_archive(input, review_for_this_input());
        require(std::holds_alternative<mapp::har::Snapshot>(parsed), "source A did not parse");
        check_snapshot(std::get<mapp::har::Snapshot>(parsed), true, "a-in-memory");
    }
    {
        std::ifstream input(source_b, std::ios::binary);
        require(input.is_open(), "source B could not be opened for parsing");
        const auto parsed = mapp::har::import_archive(input, review_for_this_input());
        require(std::holds_alternative<mapp::har::Snapshot>(parsed), "source B did not parse");
        check_snapshot(std::get<mapp::har::Snapshot>(parsed), false, "b-in-memory");
    }

    mapp::Revision revision_a, revision_b;
    const auto db_a = dir.derived / "a.db";
    const auto db_b = dir.derived / "b.db";
    {
        mapp::Project a(db_a);
        mapp::Project b(db_b);
        require(a.id() != b.id() && !a.latest() && !b.latest(),
                "new projects were not independent and empty");
        {
            std::ifstream input(source_a, std::ios::binary);
            require(input.is_open(), "source A could not be opened for save");
            const auto report = mapp::import_revision(a, input, review_for_this_input());
            require(std::holds_alternative<mapp::ImportedRevision>(report), "A was not saved");
            revision_a = std::get<mapp::ImportedRevision>(report).revision;
            const auto diagnostic = mapp::describe_import(report);
            require(
                diagnostic ==
                    "revision 1 | admitted 2 | skipped 2\nordinal 3 | entry.invalid\nordinal 4 | "
                    "entry.excluded\n",
                "A admission diagnostic mismatch");
            verify("a-import", "report", diagnostic, {}, {});
            write_file(dir.derived / "a.report", diagnostic);
        }
        {
            std::ifstream input(source_b, std::ios::binary);
            require(input.is_open(), "source B could not be opened for save");
            const auto report = mapp::import_revision(b, input, review_for_this_input());
            require(std::holds_alternative<mapp::ImportedRevision>(report), "B was not saved");
            revision_b = std::get<mapp::ImportedRevision>(report).revision;
            const auto diagnostic = mapp::describe_import(report);
            require(
                diagnostic ==
                    "revision 1 | admitted 2 | skipped 2\nordinal 3 | entry.invalid\nordinal 4 | "
                    "entry.excluded\n",
                "B admission diagnostic mismatch");
            verify("b-import", "report", diagnostic, {}, {});
            write_file(dir.derived / "b.report", diagnostic);
        }
        require(revision_a.project == a.id() && revision_b.project == b.id() &&
                    revision_a.project != revision_b.project && revision_a.number == 1 &&
                    revision_b.number == 1,
                "saved revisions did not retain separate project identities");
        check_reopened(a, revision_a, true, "a-before-close");
        check_reopened(b, revision_b, false, "b-before-close");

        // A malformed whole archive cannot replace the last committed revision.
        std::istringstream malformed(original_a + "!");
        const auto rejected = mapp::import_revision(a, malformed, review_for_this_input());
        require(std::holds_alternative<mapp::har::ArchiveError>(rejected) &&
                    std::get<mapp::har::ArchiveError>(rejected) ==
                        mapp::har::ArchiveError::malformed &&
                    a.latest() == revision_a,
                "whole-archive failure changed the latest revision");
        const auto rejected_diagnostic = mapp::describe_import(rejected);
        require(rejected_diagnostic == "archive.malformed | no revision saved\n",
                "archive rejection diagnostic mismatch");
        verify("a-rejected", "report", rejected_diagnostic, {}, {});
        write_file(dir.derived / "a.rejected.report", rejected_diagnostic);
        check_snapshot(a.load(revision_a), true, "a-after-rejection");
    }

    // Opening in both orders checks that a shared ordinal never exchanges project values.
    {
        mapp::Project a(db_a);
        mapp::Project b(db_b);
        check_reopened(a, revision_a, true, "a-reopened-first");
        check_reopened(b, revision_b, false, "b-reopened-second");
        check_cross_project(a, revision_b);
        check_cross_project(b, revision_a);
    }
    {
        mapp::Project b(db_b);
        mapp::Project a(db_a);
        check_reopened(b, revision_b, false, "b-reopened-first");
        check_reopened(a, revision_a, true, "a-reopened-second");
    }

    inventory_sources(dir, source_a, source_b, original_a, original_b);
    (void)inventory_derived(dir); // Databases are closed before their persisted bytes are read.
    check_control(dir);
    require(observations > 0 && file_reads >= 10, "artifact inventory was empty or unread");
    std::cout << "summary | observations " << observations << " | file reads " << file_reads
              << " | pass\n";
}
} // namespace

int main() {
    try {
        run();
    } catch (const Failure& error) {
        std::cerr << "privacy_markers failed: " << error.what() << '\n';
        return 1;
    } catch (const std::exception&) {
        // Filesystem and SQLite exceptions can include paths. Do not print their what() text.
        std::cerr << "privacy_markers failed: I/O or storage exception\n";
        return 1;
    }
}
