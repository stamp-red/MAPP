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
    // The delivery_inputs fixture verifies the listed bytes before this test.
    auto report = import_revision(
        project, input,
        [&](std::size_t ordinal) {
            const auto body = path.filename() == "removed-field.har" && ordinal == 3
                                  ? har::Permission::redacted
                                  : har::Permission::approve;
            return har::Approval{"GET", "delivery-options", body};
        },
        {}, details);
    const auto& saved = std::get<ImportedRevision>(report);
    check(saved.admitted == count && saved.skipped.empty(), "delivery import");
    return saved.revision;
}

void delivery(const Project& project, const Revision& before, const Revision& after,
              const Revision& duplicate, const Revision& missing_id, const Revision& missing_case,
              const Revision& removed, const std::vector<std::string>& ids) {
    const auto full = compare_delivery(project, before, after, ids);
    check(full.profile == "delivery-v1" && full.cases.size() == 7 &&
              full.pairing == pair_saved_cases(project, before, after, ids),
          "profile and correspondence");
    check(full.equal_statuses == 7 && full.equal_lists == 6 &&
              full.summary.overall == Outcome{Decision::different} &&
              full.summary.differences == std::vector<std::size_t>{13},
          "whole selection verdict");
    using har::OrderedOptions;
    const auto& changed = full.cases.back();
    check(changed.id == "delivery-07" && changed.first_changed == 1 &&
              changed.status == Outcome{Decision::agree} &&
              changed.options == Outcome{Decision::different} &&
              std::get<OrderedOptions>(changed.left->options) ==
                  OrderedOptions{"standard", "express", "pickup"} &&
              std::get<OrderedOptions>(changed.right->options) ==
                  OrderedOptions{"express", "standard", "pickup"},
          "reorder and direction");
    check(std::get<OrderedOptions>(full.cases[5].left->options) ==
              OrderedOptions{"standard", "standard", "express"},
          "repeat retained");
    for (const auto& partial : {duplicate, missing_id, missing_case, removed}) {
        const auto run = compare_delivery(project, before, partial, ids);
        check(run.summary.overall == Outcome{Incomplete::missing_input} &&
                  run.summary.differences == full.summary.differences &&
                  run.equal_statuses == (partial == removed ? 7u : 6u) && run.equal_lists == 5,
              "incomplete must retain all provable observations");
        if (partial == removed) {
            const auto& row = run.cases[1];
            check(row.status == Outcome{Decision::agree} &&
                      row.options == Outcome{Incomplete::missing_input} &&
                      std::get<har::OptionsGap>(row.right->options) == har::OptionsGap::removed,
                  "withheld list leaves status measurable");
        } else {
            const auto& row = run.cases[partial == duplicate ? 3 : 2];
            check(row.left && !row.right && row.status == Outcome{Incomplete::missing_input} &&
                      row.options == Outcome{Incomplete::missing_input},
                  "unresolved case has no guessed counterpart");
        }
    }
    const auto subset =
        compare_delivery(project, before, after, std::span<const std::string>(ids).first(6));
    check(subset.summary.overall == Outcome{Decision::agree} &&
              subset.pairing.unexpected.contains("delivery-07"),
          "only named cases contribute to the answer");
    try {
        (void)compare_delivery(project, before, after, {});
        throw std::runtime_error("empty delivery accepted");
    } catch (const std::invalid_argument&) {
    }
}

void check_options(har::Record row) {
    using enum har::OptionsGap;
    auto gap = [&](har::OptionsGap expected) {
        check(har::delivery_options(row) == har::DeliveryOptions{expected}, "wrong option gap");
    };
    row.evidence = har::DerivedDisplay{};
    gap(derived);
    row.evidence = {};
    row.media_type = har::MediaType::text_plain;
    gap(unsupported);
    row.media_type = har::MediaType::application_json;
    row.text = R"({"extra":{"options":[]}})";
    gap(missing_member);
    row.text = R"({"options":[]} true)";
    gap(invalid_list);
    row.text = R"({"options":[)";
    for (int i = 0; i < 4096; ++i)
        row.text += R"("",)";
    row.text += R"("extra"]})";
    gap(limit);
    row.text.assign(har::Limits{}.entry_bytes + 1, ' ');
    gap(limit);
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
    check_options(original.rows.front());
    std::vector<std::string> ids{"delivery-01", "delivery-02", "delivery-03", "delivery-04",
                                 "delivery-05", "delivery-06", "delivery-07"};
    // The positions come from the hand-checked fixture table, independent of the importer.
    CasePairing expected{before, after};
    expected.paired = {{"delivery-01", {1, 5}}, {"delivery-02", {2, 3}}, {"delivery-03", {3, 6}},
                       {"delivery-04", {4, 1}}, {"delivery-05", {5, 7}}, {"delivery-06", {6, 4}},
                       {"delivery-07", {7, 2}}};
    check(pair_saved_cases(project, before, after, ids) == expected, "reordered cases");
    const auto removed = import_cases(project, fixtures / "removed-field.har", 7);
    {
        Project reader(path, Project::Open::read_only);
        delivery(reader, before, after, duplicate, missing_id, missing_case, removed, ids);
    }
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
    check(project.latest() == removed && project.load(before).rows == original.rows,
          "pairing changed project");

    ids.back() = "delivery-01";
    std::reverse(ids.begin(), ids.end());
    auto edited = original;
    auto& row = edited.rows.front();
    row.status = 409;
    row.text = R"({"ignored":2.5,"opt\u0069ons":["\u0073tandard"]})";
    edited.rows[1].text = R"({"options":[]})";
    edited.rows[2].text = R"({"options":["PICKUP"]})";
    edited.rows[3].route = "unrelated";
    edited.rows[4].text = R"({"options":[false]})";
    edited.rows[5].text = R"({"options":["standard","express"]})";
    edited.rows[6].text = R"({"options":[],"opt\u0069ons":[]})";
    const auto result = compare_delivery(project, before, project.save(edited).value(), ids);
    check(result.cases[0].status == Outcome{Decision::different} &&
              result.cases[0].options == Outcome{Decision::agree} &&
              result.summary.differences == std::vector<std::size_t>{0, 3, 5, 11} &&
              result.summary.overall == Outcome{Incomplete::missing_input},
          "separate status and list comparisons, decoded names, case and repetition");
    check(!result.cases[3].right && result.cases[3].status == Outcome{Incomplete::missing_input},
          "wrong route outside profile");
    check(result.cases[1].first_changed == 1 && result.cases[5].first_changed == 2 &&
              !result.cases[4].first_changed,
          "shorter lists identify the first changed position, unavailable lists have none");
    for (const auto index : {4, 6})
        check(std::get<har::OptionsGap>(result.cases[index].right->options) ==
                  har::OptionsGap::invalid_list,
              "malformed or duplicated member");

    // A skipped row leaves a gap. A duplicate on the other side still has no winner.
    auto sparse = original;
    sparse.rows.erase(sparse.rows.begin() + 3);
    sparse.skipped.push_back({4, har::Reason::excluded});
    const auto partial = project.save(sparse).value();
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
