#include "mapp/case_pairing.hpp"
#include "mapp/import_revision.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace mapp;
namespace fs = std::filesystem;

void check(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

Revision import_cases(Project& project, const fs::path& path, std::size_t count) {
    std::ifstream input(path, std::ios::binary);
    har::DetailReview details;
    for (std::size_t i = 1; i <= count; ++i)
        details[i].case_id = true;
    auto report = import_revision(
        project, input, [](std::size_t) { return har::Approval{"GET", "delivery-options"}; }, {},
        details);
    const auto& saved = std::get<ImportedRevision>(report);
    check(saved.admitted == count && saved.skipped.empty(), "delivery import");
    return saved.revision;
}

void exercise(const fs::path& fixtures, const fs::path& path) {
    Revision before, after, duplicate, missing_id, missing_case;
    {
        Project project(path);
        before = import_cases(project, fixtures / "before.har", 7);
        after = import_cases(project, fixtures / "after.har", 7);
        duplicate = import_cases(project, fixtures / "duplicate-id.har", 8);
        missing_id = import_cases(project, fixtures / "missing-id.har", 7);
        missing_case = import_cases(project, fixtures / "missing-case.har", 6);
    }

    Project project(path, Project::Open::existing);
    const auto original = project.load(before);
    std::vector<std::string> ids{"delivery-01", "delivery-02", "delivery-03", "delivery-04",
                                 "delivery-05", "delivery-06", "delivery-07"};
    // The positions come from the hand-checked fixture table, independent of the importer.
    CasePairing expected{before, after};
    expected.paired = {{"delivery-01", {1, 5}}, {"delivery-02", {2, 3}}, {"delivery-03", {3, 6}},
                       {"delivery-04", {4, 1}}, {"delivery-05", {5, 7}}, {"delivery-06", {6, 4}},
                       {"delivery-07", {7, 2}}};
    check(pair_saved_cases(project, before, after, ids) == expected, "reordered cases");
    std::reverse(ids.begin(), ids.end());
    check(pair_saved_cases(project, before, after, ids) == expected,
          "expected order changed output");

    auto conflicts = expected;
    conflicts.right = duplicate;
    conflicts.paired.erase("delivery-04");
    conflicts.duplicate["delivery-04"] = {{4}, {1, 8}};
    check(pair_saved_cases(project, before, duplicate, ids) == conflicts, "duplicate on right");
    auto reversed = pair_saved_cases(project, duplicate, before, ids);
    check(reversed.duplicate.at("delivery-04") == CaseOrdinals{{1, 8}, {4}} &&
              !reversed.paired.contains("delivery-04"),
          "duplicate on left");
    auto repeated = pair_saved_cases(project, duplicate, duplicate, ids);
    check(repeated.duplicate.at("delivery-04") == CaseOrdinals{{1, 8}, {1, 8}} &&
              repeated.paired.size() == 6,
          "duplicate on both sides");

    auto gap = expected;
    gap.right = missing_id;
    gap.paired.erase("delivery-03");
    gap.missing["delivery-03"] = {{3}, {}};
    gap.unidentified.right = {6};
    check(pair_saved_cases(project, before, missing_id, ids) == gap, "unidentified occurrence");
    gap.right = missing_case;
    gap.unidentified.right.clear();
    gap.paired.at("delivery-05").right = 6;
    check(pair_saved_cases(project, before, missing_case, ids) == gap, "missing occurrence");

    // An unexpected value never pairs, even when unique on both sides.
    ids.back() = "Delivery-01";
    expected.paired.erase("delivery-01");
    expected.missing["Delivery-01"] = {};
    expected.unexpected["delivery-01"] = {{1}, {5}};
    check(pair_saved_cases(project, before, after, ids) == expected, "exact expected names");
    auto none = pair_saved_cases(project, missing_id, duplicate, {});
    check(none.paired.empty() && none.missing.empty() && none.duplicate.empty() &&
              none.unexpected.size() == 7 &&
              none.unexpected.at("delivery-04") == CaseOrdinals{{1}, {1, 8}} &&
              none.unidentified == CaseOrdinals{{6}, {}},
          "empty expectation list");

    for (const auto& invalid : {"", "delivery-02", "invalid value"}) {
        ids.back() = invalid;
        try {
            (void)pair_saved_cases(project, before, after, ids);
            throw std::runtime_error("invalid expectation accepted");
        } catch (const std::invalid_argument&) {
        }
    }
    try {
        (void)pair_saved_cases(project, before, {"another-project", after.number}, {});
        throw std::runtime_error("foreign project accepted");
    } catch (const ProjectError&) {
    }
    check(project.latest() == missing_case && project.load(before).rows == original.rows,
          "pairing changed project");

    // A skipped row leaves a gap. A duplicate on the other side still has no winner.
    auto sparse = original;
    sparse.rows.erase(sparse.rows.begin() + 3);
    sparse.skipped.push_back({4, har::Reason::excluded});
    const auto partial = project.save(sparse).value();
    ids.back() = "delivery-01";
    const auto split = pair_saved_cases(project, partial, duplicate, ids);
    check(split.duplicate.at("delivery-04") == CaseOrdinals{{}, {1, 8}} && split.missing.empty() &&
              split.paired.at("delivery-05") == CasePair{5, 7},
          "gap and conflict precedence");
}
} // namespace

int main(int argc, char** argv) {
    check(argc == 2, "delivery fixture directory required");
    const auto dir = fs::path(
        "pairing-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(fs::create_directory(dir), "test directory");
    const auto path = dir / "cases.db";
    exercise(argv[1], path);
    check(fs::remove(path) && fs::remove(dir), "cleanup");
    std::cout << "seven pairs, duplicates, gaps, unidentified and unexpected occurrences passed\n";
}
