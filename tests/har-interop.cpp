#include "mapp/import_revision.hpp"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace mapp;
using namespace mapp::har;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

std::string read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    require(file.is_open(), "test artifact could not be opened");
    std::string bytes{std::istreambuf_iterator<char>(file), {}};
    require(!file.bad(), "test artifact could not be read");
    return bytes;
}

struct TestDirectory {
    fs::path path;

    TestDirectory() {
        const auto seed = std::chrono::steady_clock::now().time_since_epoch().count();
        for (int n = 0; n < 16; ++n) {
            auto candidate =
                fs::path("har-interop-" + std::to_string(seed) + "-" + std::to_string(n));
            if (fs::create_directory(candidate)) {
                path = std::move(candidate);
                return;
            }
        }
        throw std::runtime_error("test directory name collision");
    }

    ~TestDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    TestDirectory(const TestDirectory&) = delete;
    TestDirectory& operator=(const TestDirectory&) = delete;
};

std::vector<Record> expected_rows() {
    // Hand-checked against the seven delivery cases, not derived from parser output.
    constexpr std::array<std::string_view, 7> bodies{
        R"({"options":["standard"]})",
        R"({"options":["express","pickup"]})",
        R"({"options":["pickup"]})",
        R"({"options":["standard","weekend"]})",
        R"({"options":["courier","pickup","weekend"]})",
        R"({"options":["standard","standard","express"]})",
        R"({"options":["standard","express","pickup"]})",
    };
    std::vector<Record> rows;
    for (std::size_t n = 0; n < bodies.size(); ++n)
        rows.push_back({n + 1, "GET", "delivery-options", 200, 12, MediaType::application_json,
                        BodyState::present, std::string(bodies[n])});
    return rows;
}

void require_no_metadata(std::string_view bytes) {
    for (const auto marker : {"OMIT_INTEROP_", "_mappCaseId", "delivery-01", "delivery-02",
                              "delivery-03", "delivery-04", "delivery-05", "delivery-06",
                              "delivery-07", "delivery.invalid", "Fictional checkout"})
        require(bytes.find(marker) == bytes.npos, "omitted metadata survived");
}

Snapshot import_and_reopen(const fs::path& db, const std::string& archive) {
    Revision revision;
    {
        Project project(db);
        // A separate trusted review for each test-owned input. Archive metadata is not approval.
        const Review review = [](std::size_t ordinal) -> std::optional<Approval> {
            if (ordinal >= 1 && ordinal <= 7)
                return Approval{"GET", "delivery-options", Permission::approve};
            return std::nullopt;
        };
        std::istringstream input(archive);
        auto report = import_revision(project, input, review);
        const auto summary = describe_import(report);
        require_no_metadata(summary);
        require(summary == "revision 1 | admitted 7 | skipped 0\n", "import summary mismatch");
        revision = std::get<ImportedRevision>(report).revision;
    }
    Project reopened(db, Project::Open::existing);
    require(reopened.id() == revision.project && reopened.latest() == revision,
            "reopened project revision mismatch");
    auto saved = reopened.load(revision);
    require(saved.policy == "review-v1" && saved.evicted == 0 && saved.skipped.empty() &&
                saved.route_ordinals ==
                    std::map<std::string, std::vector<std::size_t>>{
                        {"delivery-options", {1, 2, 3, 4, 5, 6, 7}}},
            "saved policy, exclusions or route index mismatch");
    return saved;
}

void run(const fs::path& plain_file, const fs::path& paged_file) {
    const auto plain = read(plain_file);
    const auto paged = read(paged_file);
    require(!plain.empty() && plain != paged && plain.find("\"pages\"") == plain.npos &&
                plain.find("\"pageref\"") == plain.npos && paged.find("\"pages\"") != paged.npos &&
                paged.find("\"pageref\"") != paged.npos &&
                plain.find("\"version\": \"1.2\"") < plain.find("\"entries\"") &&
                paged.find("\"entries\"") < paged.find("\"version\": \"1.2\""),
            "fixture layouts are not distinct");
    // The exclusion probe must actually exercise page metadata, vendor keys and nested values.
    for (const auto marker :
         {"OMIT_INTEROP_PAGE_ID", "OMIT_INTEROP_PAGE_TITLE", "_OMIT_INTEROP_EXPORTER",
          "OMIT_INTEROP_LOG_VALUE", "_OMIT_INTEROP_ENTRY", "OMIT_INTEROP_NESTED_VALUE",
          "_OMIT_INTEROP_REQUEST", "OMIT_INTEROP_REQUEST_VALUE", "_OMIT_INTEROP_CONTENT",
          "OMIT_INTEROP_CONTENT_VALUE"})
        require(paged.find(marker) != paged.npos, "fixture omission marker missing");
    const auto expected = expected_rows();
    TestDirectory directory;
    const auto a = import_and_reopen(directory.path / "plain.db", plain);
    const auto b = import_and_reopen(directory.path / "paged.db", paged);
    require(a.rows == expected && b.rows == expected && a.rows == b.rows,
            "exporter layouts did not preserve all seven approved records");

    // A known selected-field change must not be discarded as exporter-only metadata.
    auto changed = paged;
    const auto position = changed.find("\"status\": 200");
    require(position != changed.npos, "negative control status missing");
    changed.replace(position, sizeof("\"status\": 200") - 1, "\"status\": 201");
    auto changed_expected = expected;
    changed_expected.front().status = 201;
    const auto control = import_and_reopen(directory.path / "control.db", changed);
    require(control.rows == changed_expected && control.rows != a.rows,
            "negative control selected-field difference missed");

    // All derived artifacts live in the test directory. Check persisted bytes after
    // closing each project, including any surviving SQLite sidecars.
    std::size_t databases = 0;
    for (const auto& entry : fs::directory_iterator(directory.path)) {
        require(entry.is_regular_file(), "unexpected project artifact");
        const auto bytes = read(entry.path());
        require_no_metadata(bytes);
        if (entry.path().extension() == ".db") {
            require(!bytes.empty(), "empty project database");
            ++databases;
        }
    }
    require(databases == 3, "project artifact count mismatch");
    require(read(plain_file) == plain && read(paged_file) == paged, "source archive changed");
}
} // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 3, "expected two fixture paths");
        run(argv[1], argv[2]);
        std::cout << "two exporter layouts, seven approved records each, reopened projects, "
                     "omitted metadata and selected-field control passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
