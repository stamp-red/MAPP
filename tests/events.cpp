#include "mapp/import_revision.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>

namespace {
using namespace mapp;
using namespace mapp::events;
using har::ArchiveError;
using har::BodyState;
using har::Permission;
using har::Reason;
using har::Rejection;
namespace fs = std::filesystem;

const Stream cart{Protocol::websocket, "cart"};
const Stream shipping{Protocol::sse, "shipping"};
const Review review{{1, {cart, Permission::approve, true}},
                    {2, {shipping, Permission::approve, true}},
                    {3, {cart}},
                    {4, {shipping, Permission::approve, true}},
                    {5, {cart, Permission::approve, true}},
                    {6, {shipping, Permission::truncated, true}},
                    {7, {cart, Permission::approve, true}}};

void check(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

std::string read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    check(input.good(), "open fixture");
    return {std::istreambuf_iterator<char>(input), {}};
}

void verify(const Transcript& saved) {
    const auto groups = saved.groups();
    check(saved.records.size() == 7 && groups.size() == 2 &&
              groups.at(cart) == std::vector<std::size_t>{1, 3, 5, 7} &&
              groups.at(shipping) == std::vector<std::size_t>{2, 4, 6},
          "stream order");
    auto row = [&](std::size_t n) -> const Event& {
        const auto& event = std::get<Event>(saved.records.at(n - 1));
        check(event.ordinal == n, "source order");
        return event;
    };
    check(row(1).direction == Direction::sent && row(1).text == "add item" &&
              row(2).direction == Direction::received && row(2).text == "standard\nexpress",
          "directions and escaped newline");
    check(row(2).at.value().offset_minutes == 60 && !row(3).at && !row(4).at,
          "approved and missing times");
    check(row(3).data == BodyState::removed && row(3).text.empty() &&
              row(4).data == BodyState::unavailable && row(4).text.empty() &&
              row(5).data == BodyState::present && row(5).text.empty() &&
              row(6).data == BodyState::truncated && row(6).text.empty() &&
              row(7).data == BodyState::unsupported && row(7).text.empty(),
          "data states");
    check(row(6).end.value().source == "2026-01-02T10:00:03.123456789Z" &&
              row(6).end->utc.nanoseconds == 123456789 &&
              row(7).end.value().source == "2026-01-02T11:00:04+01:00" &&
              row(6).end->utc < row(7).end->utc,
          "end times");
}

void limits_and_policy(const std::string& bytes) {
    std::istringstream plain(bytes);
    auto denied = std::get<Transcript>(import_transcript(plain));
    check(denied.records.size() == 7 && denied.groups().empty(), "default review");
    for (std::size_t n = 1; n <= 7; ++n)
        check(std::get<Rejection>(denied.records.at(n - 1)) == Rejection{n, Reason::excluded},
              "unapproved event");

    const std::string minimal =
        R"({"format":"events-v1","protocol":"sse","stream":"shipping","direction":"received"})";
    Review choices;
    for (std::size_t i = 1; i <= 9; ++i)
        choices[i] = {shipping, Permission::redacted, true};
    choices[2].stream.label = "another";
    choices[3].stream.protocol = Protocol::websocket;
    const auto prefix = minimal.substr(0, minimal.size() - 1);
    std::istringstream extra(minimal + "\r\n" + minimal + "\n" + minimal + "\n" + prefix +
                             R"(,"stream":"shipping"})" + "\n" + prefix +
                             R"(,"at":"2026-01-01T10:00:00Z","end":"2026-01-01T09:00:00Z"})" +
                             "\n" + minimal + " {}\n\n" + std::string(220, 'x') + "\n" + minimal);
    auto rows = std::get<Transcript>(import_transcript(extra, choices, {2000, 9, 200})).records;
    check(rows.size() == 9 && std::get<Event>(rows.at(0)).data == BodyState::removed &&
              std::get<Event>(rows.at(8)).ordinal == 9,
          "CRLF, redaction and final line");
    for (std::size_t n = 2; n <= 8; ++n) {
        const auto reason = n <= 3 ? Reason::excluded : n == 8 ? Reason::oversize : Reason::invalid;
        check(std::get<Rejection>(rows.at(n - 1)) == Rejection{n, reason}, "line recovery");
    }
    std::istringstream exact(bytes);
    exact.exceptions(std::ios::failbit | std::ios::badbit);
    verify(std::get<Transcript>(import_transcript(exact, review, {bytes.size(), 7, 512})));
    std::istringstream invalid(
        R"({"format":"events-v1","protocol":"sse","stream":"shipping","direction":"sent"})"
        "\n" +
        prefix + R"(,"data":false})" + "\n" + prefix + R"(,"at":"unknown"})");
    const Review selected{
        {1, {shipping}}, {2, {shipping}}, {3, {shipping, Permission::omit, true}}};
    const auto rejected = std::get<Transcript>(import_transcript(invalid, selected));
    check(rejected.records == std::vector<Record>{Rejection{1, Reason::invalid},
                                                  Rejection{2, Reason::invalid},
                                                  Rejection{3, Reason::invalid}},
          "invalid direction, data and timing");
}

void exercise(const std::string& bytes, const fs::path& path) {
    EventRevision first, partial;
    {
        Project project(path);
        check(project.event_revisions().empty(), "new project has no event revisions");
        std::istringstream input(bytes);
        first = std::get<EventRevision>(project.import_events(input, review));
        check(first.number == 1 && project.latest_events() == first && !project.latest(),
              "one transcript revision, independent of HAR");
        verify(project.load_events(first));
        for (auto limit :
             {har::Limits{bytes.size() - 1, 7, 512}, har::Limits{bytes.size(), 6, 512}}) {
            std::istringstream over(bytes);
            check(std::get<ArchiveError>(project.import_events(over, review, limit)) ==
                      ArchiveError::limit,
                  "whole-input limit");
        }
        std::istringstream broken(bytes), cancelled(bytes);
        broken.setstate(std::ios::badbit);
        check(std::get<ArchiveError>(project.import_events(broken, review)) ==
                  ArchiveError::read_failure,
              "bad input");
        std::stop_source stop;
        stop.request_stop();
        check(std::get<ArchiveError>(project.import_events(
                  cancelled, review, {}, stop.get_token())) == ArchiveError::cancelled &&
                  project.latest_events() == first,
              "failed import committed");

        auto damaged = bytes;
        const auto start = damaged.find('\n') + 1;
        damaged.replace(start, damaged.find('\n', start) - start, R"({"data":"OMIT_BROKEN",)");
        auto local = review;
        local.erase(1);
        std::istringstream retry(damaged);
        partial = std::get<EventRevision>(project.import_events(retry, local));
        check(partial.number == 2, "one partial revision");
    }
    {
        Project reopened(path, Project::Open::existing);
        verify(reopened.load_events(first));
        check(reopened.latest_events() == partial, "latest transcript");
        check(reopened.event_revisions() == std::vector<EventRevision>{first, partial},
              "only committed transcripts in source order");
        const auto saved = reopened.load_events(partial);
        check(saved.records.size() == 7 &&
                  std::get<Rejection>(saved.records.at(0)) == Rejection{1, Reason::excluded} &&
                  std::get<Rejection>(saved.records.at(1)) == Rejection{2, Reason::invalid} &&
                  reason_code(std::get<Rejection>(saved.records.at(1)).reason) == "entry.invalid" &&
                  saved.groups().at(cart) == std::vector<std::size_t>{3, 5, 7} &&
                  saved.groups().at(shipping) == std::vector<std::size_t>{4, 6},
              "stable malformed line and surviving neighbors");
        try {
            (void)reopened.load_events({"other", first.number});
            throw std::runtime_error("foreign project accepted");
        } catch (const ProjectError&) {
        }
    }
    const auto disk = read(path);
    check(disk.find("add item") != disk.npos && disk.find("OMIT_") == disk.npos &&
              disk.find("1998-01-02") == disk.npos,
          "project field policy");
}
} // namespace

int main(int argc, char** argv) {
    check(argc == 2, "event fixture path required");
    const auto bytes = read(argv[1]);
    limits_and_policy(bytes);
    const auto dir = fs::path(
        "events-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(fs::create_directory(dir), "test directory");
    const auto path = dir / "events.db";
    exercise(bytes, path);
    check(read(argv[1]) == bytes && fs::remove(path) && fs::remove(dir),
          "input preserved and cleanup");
    std::cout
        << "two interleaved streams, end times, data states, limits and ordinal recovery passed\n";
}
