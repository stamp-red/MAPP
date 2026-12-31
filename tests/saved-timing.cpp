#include "mapp/import_revision.hpp"
#include "mapp/saved_view.hpp"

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
        throw std::runtime_error("saved timing mismatch");
}

int main() {
    check(parse_start_time("1970-01-01T00:00:00Z").value().utc == Instant{0, 0});
    check(parse_start_time("1969-12-31T23:59:59.000000001Z").value().utc == Instant{-1, 1});
    check(parse_start_time("2000-02-29T00:00:00+05:30").value().utc ==
          parse_start_time("2000-02-28T18:30:00Z").value().utc);
    check(parse_start_time("2024-01-01T00:00:00.123000001Z").value().utc >
          parse_start_time("2024-01-01T00:00:00.123Z").value().utc);
    for (auto invalid : {"", "2021-02-29T00:00:00Z", "2020-02-30T00:00:00Z", "2020-01-01T24:00:00Z",
                         "2020-01-01T00:00:60Z", "2020-01-01T00:00:00", "2020-01-01T00:00:00+04:60",
                         "2020-01-01T00:00:00+24:00", "2020-01-01T00:00:00.Z",
                         "2020-01-01T00:00:00.1234567890Z", "2020-01-01T00:00:00Zsuffix"})
        check(!parse_start_time(invalid));

    const std::string archive = R"({"log":{"version":"1.2","entries":[
        {"request":{"method":"GET"},"response":{"status":200},"time":12.5,
          "startedDateTime":"2024-03-01T01:00:00.123000+01:00",
          "timings":{"dns":0,"blocked":1,"connect":5,"ssl":3,"send":1.5,"wait":3,"receive":2,"comment":"OMIT_PRIVATE"}},
        {"request":{"method":"GET"},"response":{"status":200},"time":12.5,
          "timings":{"dns":-1,"connect":5,"ssl":3,"send":0,"wait":2,"receive":0},
          "startedDateTime":"2024-02-29T19:00:00.123-05:00"},
        {"request":{"method":"GET"},"response":{"status":200},"time":0,
          "timings":{"ssl":-1,"dns":0,"blocked":0,"connect":0,"send":0,"wait":0,"receive":0}},
        {"request":{"method":"GET"},"response":{"status":200},"time":1,
          "startedDateTime":"2024-03-01T00:00:00.122999999Z"},
        {"request":{"method":"GET"},"response":{"status":200},"time":1,
          "startedDateTime":"1998-12-31T23:59:59Z","timings":{"wait":8}},
        {"request":{"method":"GET"},"response":{"status":200},"time":1,"timings":{"wait":-2}},
        {"request":{"method":"GET"},"response":{"status":200},"time":1,"startedDateTime":"OMIT_INVALID"},
        {"request":{"method":"GET"},"response":{"status":200},"time":1,"timings":{"send":"OMIT_BAD"}},
        {"request":{"method":"GET"},"response":{"status":200},"time":1,"startedDateTime":"1997-12-31T23:59:59Z"}
    ]}})";
    const Review review = [](std::size_t n) -> std::optional<Approval> {
        if (n == 9)
            return {};
        return Approval{"GET", "delivery"};
    };
    DetailReview details;
    for (std::size_t i = 1; i <= 9; ++i)
        if (i != 5)
            details[i].timing = true;
    std::istringstream plain(archive), selected(archive);
    const auto unselected = std::get<Snapshot>(import_archive(plain, review));
    check(unselected.rows.size() == 8);
    for (const auto& row : unselected.rows)
        check(!row.timing);
    const auto expected = std::get<Snapshot>(import_archive(selected, review, {}, details));

    const auto dir = fs::path(
        "timing-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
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
        auto& rows = saved.rows;
        check(rows == expected.rows && rows.size() == 5 && !rows[4].timing);
        check(saved.skipped == std::vector<Rejection>{{6, Reason::invalid},
                                                      {7, Reason::invalid},
                                                      {8, Reason::invalid},
                                                      {9, Reason::excluded}});
        const auto& first = rows[0].timing.value();
        const auto& second = rows[1].timing.value();
        const auto& zero = rows[2].timing.value();
        check(first.start.value().utc == second.start.value().utc &&
              first.start->utc.nanoseconds == 123000000 && first.start->offset_minutes == 60 &&
              second.start->offset_minutes == -300 && first.start->fractional_digits == 6 &&
              second.start->fractional_digits == 3 &&
              first.start->source == "2024-03-01T01:00:00.123000+01:00");
        check(first.phase_ms(Phase::dns) == 0 && first.phase_ms(Phase::ssl) == 3 &&
              first.phase_ms(Phase::connect) == 5 && first.phase_total_ms() == 12.5 &&
              rows[0].duration_ms == 12.5);
        check(!second.phase_ms(Phase::dns) && !second.phase_ms(Phase::blocked) &&
              !second.phase_total_ms() && second.phase_ms(Phase::send) == 0 &&
              rows[1].duration_ms == 12.5);
        check(!zero.start && zero.phase_total_ms() == 0 && !zero.phase_ms(Phase::ssl));
        SavedView view(project, key);
        check(view.timeline().ordinals == std::vector<std::size_t>{4, 1, 2, 3, 5});
        check(view.timeline([](const Record& row) { return row.ordinal != 1; }).ordinals ==
              std::vector<std::size_t>{4, 2, 3, 5});
        check(view.select().ordinals == std::vector<std::size_t>{1, 2, 3, 4, 5});
        auto rejected = [&] {
            try {
                (void)project.save(saved);
                return false;
            } catch (const ProjectError&) {
                return project.latest() == key;
            }
        };
        rows[1].timing->start->utc.nanoseconds++;
        check(rejected());
        rows[1].timing = expected.rows[1].timing;
        rows[1].timing->phases_ms[0] = -1;
        check(rejected());
    }
    std::ifstream file(path, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(file), {}};
    check(!bytes.empty() && bytes.find("OMIT_") == std::string::npos &&
          bytes.find("1998-12-31") == std::string::npos &&
          bytes.find("1997-12-31") == std::string::npos);
    file.close();
    fs::remove(path);
    check(fs::remove(dir));
    std::cout << "timing precision, offsets, phase availability, nested totals, ordering and "
                 "rollback passed\n";
}
