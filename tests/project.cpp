#include "mapp/project.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>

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
    const auto dir = fs::path(
        "storage-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(fs::create_directory(dir));
    const auto path = dir / "example.db";
    rejected([&] { Project missing(path, Project::Open::existing); });
    check(!fs::exists(path));
    std::ofstream(path).close();
    rejected([&] { Project blank(path, Project::Open::existing); });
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
    {
        Project reopened(path, Project::Open::existing);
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
