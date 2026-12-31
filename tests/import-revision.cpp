#include "mapp/import_revision.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <sstream>

using namespace mapp;

void check(bool value) {
    if (!value)
        throw std::runtime_error("import revision mismatch");
}

int main() {
    namespace fs = std::filesystem;
    const auto dir = fs::path(
        "retry-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(fs::create_directory(dir));
    auto file = dir / "retry.db";
    const std::string row = R"({"time":1,"request":{"method":"GET"},"response":{"status":200}})";
    const std::string prefix = R"({"log":{"version":"1.2","entries":[)";
    const auto corrected = prefix + row + "," + row + "," + row + "]}}";
    const auto partial = prefix + row + R"(,{"_note":"OMIT_INVALID"},)" + row + "]}}";
    Revision first, second, third;
    har::Snapshot completed;
    const auto approve = [](std::size_t) { return har::Approval{"GET", "delivery-options"}; };
    {
        Project project(file);
        auto attempt = [&](const std::string& data, har::Limits limits = {}) {
            std::istringstream input(data);
            return import_revision(project, input, approve, limits);
        };
        check(describe_import(attempt(corrected + "!")) ==
              "archive.malformed | no revision saved\n");
        check(!project.latest());
        first = std::get<ImportedRevision>(attempt(prefix + row + "]}}")).revision;
        check(describe_import(attempt(partial.substr(0, partial.size() - 1))) ==
              "archive.malformed | no revision saved\n");
        check(describe_import(attempt(corrected, {1024, 2, 256})) ==
              "archive.limit | no revision saved\n");
        check(project.latest() == first);
        auto report = attempt(partial);
        std::cout << describe_import(report);
        check(describe_import(report) ==
              "revision 2 | admitted 2 | skipped 1\nordinal 2 | entry.invalid\n");
        second = std::get<ImportedRevision>(report).revision;
        completed = project.load(second);
        check(completed.rows.size() == 2 && completed.rows[0].ordinal == 1 &&
              completed.rows[1].ordinal == 3 && completed.skipped.size() == 1 &&
              completed.route_ordinals.size() == 1 &&
              completed.route_ordinals.at("delivery-options") == std::vector<std::size_t>{1, 3});

        // Stop after indexing. save() inserts the revision before checking the first row.
        std::stop_source stop;
        std::istringstream input(corrected);
        auto candidate = std::get<har::Snapshot>(har::import_archive(
            input, [](std::size_t) { return har::Approval{"GET", "interrupted"}; }, {}, {},
            stop.get_token()));
        check(candidate.rows.size() == 3 && candidate.skipped.empty() &&
              candidate.route_ordinals.at("interrupted") == std::vector<std::size_t>{1, 2, 3});
        check(stop.request_stop());
        check(!project.save(candidate, stop.get_token()));
        check(project.latest() == second);

        // Separately interrupt a later write with a conflicting ordinal after all three rows.
        candidate.skipped.push_back({3, har::Reason::excluded});
        try {
            (void)project.save(candidate);
            check(false);
        } catch (const ProjectError&) {
            check(project.latest() == second);
        }
    }
    {
        Project project(file, Project::Open::existing);
        check(project.latest() == second && project.id() == second.project);
        const auto rebuilt = project.load(second);
        check(rebuilt.rows == completed.rows && rebuilt.skipped == completed.skipped &&
              rebuilt.evicted == completed.evicted &&
              rebuilt.route_ordinals == completed.route_ordinals);
        check(!rebuilt.route_ordinals.contains("interrupted"));
        std::istringstream input(corrected);
        third = std::get<ImportedRevision>(import_revision(project, input, approve)).revision;
        check(third.number == 3 && project.latest() == third);
    }
    {
        Project reopened(file);
        auto prior = reopened.load(first);
        auto partial_copy = reopened.load(second);
        auto retry = reopened.load(third);
        check(prior.rows.size() == 1 && prior.skipped.empty());
        check(partial_copy.skipped == std::vector<har::Rejection>{{2, har::Reason::invalid}});
        check(retry.rows.size() == 3 && retry.skipped.empty() && retry.rows[1].ordinal == 2);
        check(partial_copy.rows == std::vector<har::Record>{retry.rows[0], retry.rows[2]});
        check(prior.rows.front() == retry.rows.front());
        check(reason_code(har::Reason::oversize) == "entry.oversize" &&
              reason_code(har::Reason::excluded) == "entry.excluded" &&
              reason_code(har::ArchiveError::unsupported_version) ==
                  "archive.unsupported_version" &&
              reason_code(har::ArchiveError::read_failure) == "archive.read_failure");
    }
    fs::remove(file);
    check(fs::remove(dir));
}
