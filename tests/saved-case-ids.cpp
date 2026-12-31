#include "mapp/import_revision.hpp"
#include "mapp/saved_view.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>

namespace {
using namespace mapp;
using namespace mapp::har;
namespace fs = std::filesystem;

void check(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

Revision delivery(Project& project, const fs::path& path, std::size_t count) {
    std::ifstream input(path, std::ios::binary);
    DetailReview details;
    for (std::size_t i = 1; i <= count; ++i)
        details[i].case_id = true;
    auto report = import_revision(
        project, input,
        [](std::size_t) { return Approval{"GET", "delivery-options", Permission::approve}; }, {},
        details);
    const auto& saved = std::get<ImportedRevision>(report);
    check(saved.admitted == count && saved.skipped.empty(), "delivery import");
    return saved.revision;
}

void verify(const Project& project, const Revision& key, const std::vector<int>& cases) {
    const auto snapshot = project.load(key);
    check(snapshot.policy == "review-details-v1" && snapshot.rows.size() == cases.size(),
          "snapshot policy and size");
    SavedView view(project, key);
    ViewTimes times{key, {}};
    for (std::size_t i = 1; i <= cases.size(); ++i)
        times.by_ordinal[i] = std::chrono::sys_time<std::chrono::milliseconds>{
            std::chrono::milliseconds(cases.size() - i)};
    const auto reversed = view.select({}, &times);
    const auto original = view.select();
    for (std::size_t i = 0; i < cases.size(); ++i) {
        const auto ordinal = reversed.ordinals.at(i);
        check(ordinal == cases.size() - i && original.ordinals.at(i) == i + 1, "view order");
        const auto& row = snapshot.rows.at(ordinal - 1);
        check(row.ordinal == ordinal, "source ordinal");
        const auto number = cases.at(ordinal - 1);
        if (!number)
            check(!row.case_id, "missing ID was inferred");
        else
            check(row.case_id == CaseId{"delivery-0" + std::to_string(number), "entry._mappCaseId",
                                        "review-details-v1"},
                  "approved ID and provenance");
    }
}

Revision mixed_review(Project& project) {
    std::istringstream input(R"({"log":{"version":"1.2","entries":[
        {"request":{"method":"GET"},"response":{"status":200},"time":1,"_mappCaseId":"OMIT_UNSELECTED"},
        {"request":{"method":"GET"},"response":{"status":200},"time":2,"_mappCaseId":"OMIT_EXCLUDED"},
        {"request":{"method":"GET"},"response":{"status":200},"time":3,"_mappCaseId":"Case.X_1"},
        {"request":{"method":"GET"},"response":{"status":200},"time":4,"_mappCaseId":{"id":"OMIT_OBJECT"}},
        {"request":{"method":"GET"},"response":{"status":200},"time":5,"_mappCaseId":"OMIT_INVALID "},
        {"request":{"method":"GET","_mappCaseId":"OMIT_NESTED"},"response":{"status":200},"time":6},
        {"request":{"method":"GET"},"response":{"status":200},"time":7,"_mappCaseId":""}
    ]}})");
    DetailReview details;
    details[1].timing = true;
    for (std::size_t i = 2; i <= 7; ++i)
        details[i].case_id = true;
    auto report = import_revision(
        project, input,
        [](std::size_t n) -> std::optional<Approval> {
            if (n == 2)
                return {};
            return Approval{"GET", "delivery"};
        },
        {}, details);
    check(describe_import(report).find("OMIT_") == std::string::npos, "unsafe diagnostic");
    return std::get<ImportedRevision>(report).revision;
}
} // namespace

int main(int argc, char** argv) {
    check(argc == 2, "delivery fixture directory required");
    CaseId boundary{std::string(128, 'a'), "entry._mappCaseId", "review-details-v1"};
    check(boundary.valid(), "maximum length");
    boundary.value += 'a';
    check(!boundary.valid(), "overlong ID");
    const fs::path fixtures(argv[1]);
    const auto dir = fs::path(
        "cases-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(fs::create_directory(dir), "test directory");
    const auto path = dir / "cases.db";
    Revision before, after, duplicate, missing, mixed;
    {
        Project project(path);
        before = delivery(project, fixtures / "before.har", 7);
        after = delivery(project, fixtures / "after.har", 7);
        duplicate = delivery(project, fixtures / "duplicate-id.har", 8);
        missing = delivery(project, fixtures / "missing-id.har", 7);
        mixed = mixed_review(project);
        verify(project, before, {1, 2, 3, 4, 5, 6, 7});
        verify(project, after, {4, 7, 2, 6, 1, 3, 5});
    }
    {
        Project project(path, Project::Open::existing);
        verify(project, before, {1, 2, 3, 4, 5, 6, 7});
        verify(project, after, {4, 7, 2, 6, 1, 3, 5});
        verify(project, duplicate, {4, 7, 2, 6, 1, 3, 5, 4});
        SavedView duplicates(project, duplicate);
        const auto both = duplicates.select(
            [](const Record& row) { return row.case_id && row.case_id->value == "delivery-04"; });
        check(both.ordinals == std::vector<std::size_t>{1, 8}, "duplicate occurrences");
        verify(project, missing, {4, 7, 2, 6, 1, 0, 5});
        auto saved = project.load(mixed);
        check(saved.skipped == std::vector<Rejection>{{2, Reason::excluded},
                                                      {4, Reason::invalid},
                                                      {5, Reason::invalid},
                                                      {7, Reason::invalid}},
              "invalid and excluded rows");
        check(saved.rows.size() == 3 && !saved.rows[0].case_id && !saved.rows[2].case_id &&
                  saved.rows[1].ordinal == 3 &&
                  saved.rows[1].case_id ==
                      CaseId{"Case.X_1", "entry._mappCaseId", "review-details-v1"},
              "per-row selection");
        auto rejected = [&] {
            try {
                (void)project.save(saved);
                return false;
            } catch (const ProjectError&) {
                return project.latest() == mixed;
            }
        };
        saved.policy = "review-v1";
        check(rejected(), "mismatched policy must roll back");
        saved.policy = "review-details-v1";
        saved.rows[1].case_id->field = "entry.request.url";
        check(rejected(), "unrecognized ID source must roll back");
    }
    std::ifstream file(path, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(file), {}};
    check(bytes.find("Case.X_1") != std::string::npos && bytes.find("OMIT_") == std::string::npos,
          "only approved identifiers on disk");
    file.close();
    check(fs::remove(path) && fs::remove(dir), "clean up");
    std::cout << "case IDs, provenance, sorted views, duplicates, omissions and rollback passed\n";
}
