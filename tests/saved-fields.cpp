#include "mapp/accounting.hpp"
#include "mapp/import_revision.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>

using namespace mapp;
using namespace mapp::har;
namespace fs = std::filesystem;

void check(bool value) {
    if (!value)
        throw std::runtime_error("saved field mismatch");
}

int main() {
    const std::string archive = R"({"log":{"version":"1.2","entries":[
        {"request":{"method":"GET","headers":[
            {"name":"X-Option","value":"first"},
            {"name":"X-Ignore","value":"OMIT_UNSELECTED"},
            {"value":"second","name":"X-Option"}]},
         "response":{"status":200,"headers":[
            {"name":"X-Option","value":""},
            {"name":"X-Option","value":"OMIT_REDACTED"},
            {"name":"X-Other","value":"OMIT_MISMATCH"},
            {"name":"Set-COOKIE","value":"OMIT_PRIVATE"}]},"time":1},
        {"request":{"method":"GET"},"response":{"status":200},"time":2}
    ]}})";
    const Review review = [](std::size_t) { return Approval{"GET", "delivery"}; };
    const FieldChoice keep{"X-Option", FieldPermission::keep};
    DetailReview details;
    details[1].request = {{3, keep}, {1, keep}};
    details[1].response = {{1, keep},
                           {2, {"X-Option"}},
                           {3, keep},
                           {4, {"Set-COOKIE", FieldPermission::keep}},
                           {5, keep}};
    details[2].request = {{1, keep}};

    std::istringstream unselected(archive), denied(archive);
    auto plain = std::get<Snapshot>(import_archive(unselected, review));
    check(plain.policy == "review-v1" && plain.rows.at(0).request_fields.empty() &&
          plain.rows.at(0).response_fields.empty());
    check(std::get<Snapshot>(import_archive(denied, {}, {}, details)).rows.empty());
    auto invalid = archive;
    invalid.replace(invalid.find("\"first\""), 7, "42");
    std::istringstream malformed(invalid);
    const auto rejected = std::get<Snapshot>(import_archive(malformed, review, {}, details));
    check(rejected.skipped == std::vector<Rejection>{{1, Reason::invalid}} &&
          rejected.rows.size() == 1);

    const auto dir = fs::path(
        "fields-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(fs::create_directory(dir));
    auto path = dir / "project.db";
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
        auto saved = project.load(key);
        check(saved.policy == "review-details-v1" && saved.rows.size() == 2);
        auto& row = saved.rows.at(0);
        check(row.request_fields ==
              std::vector<Field>{{1, "X-Option", FieldState::present, "first"},
                                 {3, "X-Option", FieldState::present, "second"}});
        check(row.response_fields == std::vector<Field>{{1, "X-Option", FieldState::present, ""},
                                                        {2, "X-Option", FieldState::removed, ""},
                                                        {3, "X-Option", FieldState::missing, ""},
                                                        {4, "Set-COOKIE", FieldState::removed, ""},
                                                        {5, "X-Option", FieldState::missing, ""}});
        check(saved.rows.at(1).request_fields ==
              std::vector<Field>{{1, "X-Option", FieldState::missing, ""}});
        auto frozen = freeze_bounded(saved, 1);
        check(frozen.rows.size() == 1 && frozen.rows.front() == saved.rows.back());

        row.response_fields.at(1).value = "OMIT_FORBIDDEN";
        try {
            (void)project.save(saved);
            return 1;
        } catch (const ProjectError&) {
        }
        row.response_fields.at(1).value.clear();
        row.request_fields.at(1).position = 1;
        try {
            (void)project.save(saved);
            return 1;
        } catch (const ProjectError&) {
        }
        check(project.latest() == key);
    }
    std::ifstream file(path, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(file), {}};
    check(!bytes.empty() && bytes.find("OMIT_") == std::string::npos &&
          bytes.find("X-Other") == std::string::npos);
    file.close();
    fs::remove(path);
    check(fs::remove(dir));
    std::cout << "field order, sides, missing, removed, empty, rollback and omission passed\n";
}
