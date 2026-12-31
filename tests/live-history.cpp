#include "mapp/live_history.hpp"
#include "mapp/project.hpp"

#ifdef _MSC_VER
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {
using namespace mapp;
namespace fs = std::filesystem;

void check(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

template <class Function> void rejected(Function operation, const char* message) {
    try {
        operation();
    } catch (const ProjectError&) {
        return;
    }
    check(false, message);
}

struct TempProject {
    fs::path dir = fs::temp_directory_path() /
        ("mapp-live-" + std::to_string(std::chrono::steady_clock::now()
                                          .time_since_epoch().count()));
    fs::path file = dir / "project.db";
    TempProject() { check(fs::create_directory(dir), "create temporary project directory"); }
    ~TempProject() {
        std::error_code ignored;
        fs::remove_all(dir, ignored);
    }
};

LiveExchangeStart request(const Project& project, std::uint64_t generation,
                          std::uint64_t connection, std::string target) {
    LiveExchangeStart start;
    start.project_id = project.id();
    start.generation = generation;
    start.connection_id = connection;
    start.source_label = "proxy";
    start.protocol = "HTTP/1.1";
    start.scheme = connection % 2 ? LiveScheme::http : LiveScheme::https;
    start.destination = connection % 2 ? "127.0.0.1:8080" : "localhost:8443";
    start.started_at = std::chrono::sys_time<std::chrono::milliseconds>{
        std::chrono::milliseconds{1800000000000LL + static_cast<std::int64_t>(connection)}};
    start.original_request = {"GET", std::move(target),
                              {{"Proxy-Authorization", "Bearer PROXY_PRIVATE_41"},
                               {"Authorization", "Bearer APP_PRIVATE_42"},
                               {"Cookie", "session=COOKIE_PRIVATE_43"},
                               {"X-Api-Key", "API_PRIVATE_44"},
                               {"X-Auth-Token", "AUTH_PRIVATE_45"},
                               {"Content-Type", "text/plain"},
                               {"Content-Length", "2"},
                               {"Accept", "text/plain"},
                               {"User-Agent", "MAPP-owned-client"},
                               {"X-Fixture-ID", "fixture-7"},
                               {"X-Unknown", "UNKNOWN_PRIVATE_46"}},
                              {LiveBodyAvailability::omitted_by_policy, 2, 0, 2, {}}};
    return start;
}

LiveResponse response(int status, std::uint64_t observed,
                      std::optional<std::uint64_t> expected = {}) {
    LiveResponse result;
    result.status = status;
    result.headers = {{"Set-Cookie", "SESSION_PRIVATE_47"},
                      {"Content-Type", "text/plain"},
                      {"X-Repeat", "first"}, {"X-Repeat", "second"},
                      {"Content-Length", expected ? std::to_string(*expected)
                                                   : std::to_string(observed)}};
    result.body = {LiveBodyAvailability::omitted_by_policy, observed, 0, expected, {}};
    return result;
}

std::string file_bytes(const fs::path& path) {
    std::ifstream source(path, std::ios::binary);
    return {std::istreambuf_iterator<char>{source}, std::istreambuf_iterator<char>{}};
}

void check_projection(const LiveExchange& row) {
    const auto& original = row.start.original_request;
    check(original.target.find("QUERY_PRIVATE") == std::string::npos &&
          original.target.find("?[redacted]") != std::string::npos,
          "query value is redacted in live history");
    bool saw_proxy = false, saw_auth = false, saw_cookie = false, saw_type = false;
    bool saw_length = false, saw_fixture = false, saw_unknown = false;
    for (const auto& header : original.headers) {
        saw_proxy |= header.name == "Proxy-Authorization";
        if (header.name == "Authorization") {
            saw_auth = header.value == "[redacted]";
        } else if (header.name == "Cookie") {
            saw_cookie = header.value == "[redacted]";
        } else if (header.name == "Content-Type") {
            saw_type = header.value == "text/plain";
        } else if (header.name == "Content-Length") {
            saw_length = header.value == "2";
        } else if (header.name == "X-Fixture-ID") {
            saw_fixture = header.value == "fixture-7";
        } else if (header.name == "X-Unknown") {
            saw_unknown = header.value == "[redacted]";
        }
    }
    check(!saw_proxy && saw_auth && saw_cookie && saw_type && saw_length && saw_fixture &&
          saw_unknown, "header projection retains safe fields and masks credentials");
    check(original.body.retained_bytes == 0 && original.body.omitted_ranges.size() == 1 &&
          original.body.omitted_ranges.front() == LiveOmittedRange{0, 2},
          "body metadata records omitted range without bytes");
}

void refine_streamed_original_without_rewriting_identity() {
    TempProject temporary;
    LiveRevision revision;
    {
        Project project(temporary.file);
        LiveHistory live(project, project.reserve_live_generation());
        auto admitted = request(project, 1, 1, "/stream");
        admitted.original_request.body =
            {LiveBodyAvailability::incomplete_transfer, 0, 0, 2, {}};
        const auto id = live.start(admitted);
        live.request_observed(id, {LiveBodyAvailability::incomplete_transfer, 1, 0, 2, {}});
        check(live.snapshot().rows.front().start.original_request.body.observed_bytes == 1,
              "live original body counter advances before upload completion");
        auto altered = live.snapshot().rows.front();
        altered.start.original_request.method = "DELETE";
        rejected([&] { (void)project.update_live(altered); },
                 "stream progress cannot rewrite original request identity");
        live.request_observed(id, {LiveBodyAvailability::omitted_by_policy, 2, 0, 2, {}});
        live.request_transmitted(id, admitted.original_request);
        live.response_received(id, response(200, 0, 0));
        live.response_delivered(id, response(200, 0, 0));
        live.finish(id, LiveOutcome::complete, 1.0);
        check(live.snapshot().rows.front().start.original_request.body.observed_bytes == 2,
              "completed original body count stays separate from sent revision");
        revision = live.freeze();
    }
    Project reopened(temporary.file, Project::Open::existing);
    const auto row = reopened.load_live(revision).rows.front();
    check(row.start.original_request.body.observed_bytes == 2 &&
          row.start.original_request.body.availability ==
              LiveBodyAvailability::omitted_by_policy &&
          row.start.original_request.method == "GET",
          "streamed original progress survives frozen offline reopen");
}

void exercise_live_project() {
    TempProject temporary;
    LiveRevision frozen;
    std::uint64_t first_id = 0, second_id = 0, fourth_id = 0;
    {
        Project project(temporary.file);
        check(project.reserve_live_generation() == 1,
              "first listener generation is durably allocated");
        LiveHistory live(project, 1, 3);
        auto initial = request(project, 1, 1,
                               "http://127.0.0.1:8080/ok?token=QUERY_PRIVATE_40");
        first_id = live.start(initial);
        check(first_id > 0 && live.snapshot().rows.size() == 1 &&
              live.snapshot().rows.front().outcome == LiveOutcome::in_flight,
              "durable admission has one stable in-flight row");
        check_projection(live.snapshot().rows.front());
        rejected([&] { (void)live.freeze(); }, "cannot freeze an in-flight exchange");
        auto transmitted = initial.original_request;
        transmitted.target = "/ok?token=QUERY_PRIVATE_40";
        live.request_transmitted(first_id, transmitted);
        live.response_received(first_id, response(200, 2, 2));
        live.response_delivered(first_id, response(200, 2, 2));
        live.finish(first_id, LiveOutcome::complete, 12.5);
        const auto completed = live.snapshot().rows.front();
        check(completed.id == first_id && completed.duration_ms == 12.5 &&
              completed.transmitted_request && completed.received_response &&
              completed.delivered_response &&
              completed.start.original_request.target !=
                  completed.transmitted_request->target,
              "request revisions, response pair, identity and timing stay separate");
        check(completed.transmitted_request->target == "/ok?[redacted]",
              "transmitted target query is redacted independently");
        const auto& response_headers = completed.received_response->headers;
        check(response_headers.size() == 5 &&
              response_headers[0] == LiveHeader{"Set-Cookie", "[redacted]"} &&
              response_headers[2] == LiveHeader{"X-Repeat", "first"} &&
              response_headers[3] == LiveHeader{"X-Repeat", "second"},
              "duplicate response headers retain their ordered benign values");
        rejected([&] { live.finish(first_id, LiveOutcome::complete, 13.0); },
                 "terminal exchange cannot be committed twice");

        auto partial = request(project, 1, 2, "/disconnect?key=QUERY_PRIVATE_40");
        second_id = live.start(partial);
        live.request_transmitted(second_id, partial.original_request);
        auto origin_partial = response(200, 0, 12);
        origin_partial.body.availability = LiveBodyAvailability::incomplete_transfer;
        live.response_received(second_id, origin_partial);
        origin_partial.body.observed_bytes = 4;
        live.response_received(second_id, origin_partial); // Monotonic body observation.
        live.response_delivered(second_id, response(502, 27, 27));
        live.finish(second_id, LiveOutcome::incomplete, 3.75);
        const auto disconnect = live.snapshot().rows.back();
        check(disconnect.received_response && disconnect.delivered_response &&
              disconnect.received_response->status == 200 &&
              disconnect.delivered_response->status == 502 &&
              disconnect.received_response->body.availability ==
                  LiveBodyAvailability::incomplete_transfer &&
              disconnect.received_response->body.observed_bytes == 4 &&
              disconnect.received_response->body.omitted_ranges.front() ==
                  LiveOmittedRange{0, 12},
              "partial origin response remains incomplete beside generated client response");

        const auto third_id = live.start(request(project, 1, 3, "/drop"));
        live.finish(third_id, LiveOutcome::dropped, std::nullopt);
        auto shown = live.snapshot([](const LiveExchange& row) {
            return row.outcome == LiveOutcome::complete;
        });
        check(shown.rows.size() == 1 && shown.rows.front().id == first_id,
              "filter selects one stable source row");
        rejected([&] { (void)project.save_live(shown); },
                 "filtered subset cannot be frozen as the full project journal");
        check(live.snapshot().rows.size() == 3,
              "clearing filter restores all paired and incomplete rows");

        fourth_id = live.start(request(project, 1, 4, "/binary"));
        live.request_transmitted(fourth_id, request(project, 1, 4, "/binary").original_request);
        live.response_received(fourth_id, response(200, 0, 0));
        live.response_delivered(fourth_id, response(200, 0, 0));
        live.finish(fourth_id, LiveOutcome::complete, 0.0);
        auto bounded = live.snapshot();
        check(bounded.evicted == 1 && bounded.rows.size() == 3 &&
              bounded.rows.front().id == second_id && bounded.rows.back().id == fourth_id,
              "durable and memory limits evict oldest terminal row without reusing IDs");
        frozen = live.freeze();
        check(project.latest_live() == frozen && project.load_live(frozen) == bounded,
              "frozen revision preserves all unfiltered retained pairs");

        const auto fifth_id = live.start(request(project, 1, 5, "/events"));
        check(fifth_id > fourth_id, "IDs increase after durable eviction");
        live.finish(fifth_id, LiveOutcome::cancelled, std::nullopt);
        check(live.snapshot().evicted == 2 && project.load_live(frozen) == bounded,
              "later evictions cannot alter a frozen revision");
        rejected([&] { (void)project.update_live(completed); },
                 "terminal journal row cannot be rewritten after eviction");
    }
    {
        Project reopened(temporary.file, Project::Open::existing);
        check(reopened.reserve_live_generation() == 2,
              "listener generation advances across process reopen");
        const auto saved = reopened.load_live(frozen);
        check(saved.evicted == 1 && saved.rows.size() == 3 &&
              saved.rows.front().id == second_id && saved.rows.back().id == fourth_id &&
              reopened.latest_live() == frozen,
              "offline reopen keeps frozen counts, ordering and stable IDs");
        check_projection(saved.rows.front());
        LiveHistory restarted(reopened, 2, 3);
        check(restarted.snapshot().evicted == 2 && restarted.snapshot().rows.size() == 3,
              "new listener generation sees prior project journal rows");
        auto wrong = request(reopened, 1, 6, "/wrong-generation");
        rejected([&] { (void)restarted.start(wrong); },
                 "stale generation cannot write to current capture");
        Project other(temporary.dir / "other.db");
        rejected([&] { (void)other.load_live(frozen); },
                 "another project cannot open the saved revision");
        rejected([&] { (void)restarted.start(request(other, 2, 6, "/other")); },
                 "another project's request cannot enter this journal");
    }
    const auto raw = file_bytes(temporary.file);
    for (std::string_view secret : {"PROXY_PRIVATE_41", "APP_PRIVATE_42",
                                    "COOKIE_PRIVATE_43", "API_PRIVATE_44",
                                    "AUTH_PRIVATE_45", "UNKNOWN_PRIVATE_46",
                                    "SESSION_PRIVATE_47", "QUERY_PRIVATE_40"}) {
        check(raw.find(secret) == std::string::npos,
              "live journal and frozen snapshot must not contain a secret marker");
    }
}

void admission_limit_and_recovery() {
    TempProject temporary;
    Project project(temporary.file);
    std::uint64_t first = 0;
    {
        LiveHistory live(project, 1, 1);
        first = live.start(request(project, 1, 1, "/one"));
        rejected([&] { (void)live.start(request(project, 1, 2, "/two")); },
                 "all-in-flight capacity rejects before new admission");
        check(live.snapshot().rows.size() == 1, "failed admission never invents a row");
    }
    LiveHistory recovered(project, 2, 1);
    check(recovered.snapshot().rows.front().id == first &&
          recovered.snapshot().rows.front().outcome == LiveOutcome::incomplete,
          "new capture owner recovers unfinished prior exchange as incomplete");
    const auto revision = recovered.freeze();
    check(project.load_live(revision).rows.front().outcome == LiveOutcome::incomplete,
          "recovered incomplete outcome is durable offline");
}

void recover_after_failed_finish() {
    TempProject temporary;
    Project project(temporary.file);
    LiveHistory live(project, 1, 2);
    const auto id = live.start(request(project, 1, 1, "/abandoned"));
    live.request_transmitted(id, request(project, 1, 1, "/abandoned").original_request);
    rejected([&] { (void)live.freeze(); },
             "active capture cannot freeze an unfinished request");
    // The listener has stopped and its terminal callback failed to persist.
    live.recover_inflight();
    const auto recovered = live.snapshot().rows.front();
    check(recovered.id == id && recovered.outcome == LiveOutcome::incomplete &&
          !recovered.delivered_response,
          "same-process recovery retains the pair without inventing a response");
    const auto revision = live.freeze();
    check(project.load_live(revision).rows.front() == recovered,
          "recovered incomplete request reopens offline");
}

void generation_without_requests() {
    TempProject temporary;
    {
        Project first(temporary.file);
        check(first.reserve_live_generation() == 1,
              "first empty session receives generation one");
    }
    {
        Project second(temporary.file, Project::Open::existing);
        check(second.reserve_live_generation() == 2,
              "generation advances after a zero-request process restart");
    }
}

void frozen_revision_limit() {
    TempProject temporary;
    Project project(temporary.file);
    LiveHistory live(project, 1, 1);
    for (int index = 0; index < 64; ++index)
        check(live.freeze().number == index + 1,
              "frozen live revision remains stable inside the bounded limit");
    rejected([&] { (void)live.freeze(); },
             "repeated FREEZE cannot grow immutable project copies without bound");
}

void generated_proxy_error() {
    TempProject temporary;
    Project project(temporary.file);
    LiveHistory live(project, 1, 2);
    const auto id = live.start(request(project, 1, 7, "/origin-unavailable"));
    live.response_delivered(id, response(503, 19, 19));
    live.finish(id, LiveOutcome::failed, 1.25);
    const auto row = live.snapshot().rows.front();
    check(!row.received_response && row.delivered_response &&
          row.delivered_response->status == 503 && row.outcome == LiveOutcome::failed,
          "generated proxy error has a delivered response but no origin response");
    const auto revision = live.freeze();
    check(!project.load_live(revision).rows.front().received_response,
          "frozen generated error never invents an origin response");
}

void reject_incomplete_live_schema() {
    const auto reject = [](const char* damage, const char* message) {
        TempProject temporary;
        { Project initial(temporary.file); }
        sqlite3* db = nullptr;
        check(sqlite3_open(temporary.file.string().c_str(), &db) == SQLITE_OK,
              "open current-schema corruption fixture");
        const auto rc = sqlite3_exec(db, damage, nullptr, nullptr, nullptr);
        check(sqlite3_close(db) == SQLITE_OK && rc == SQLITE_OK,
              "modify current-schema corruption fixture");
        rejected([&] { Project reopened(temporary.file, Project::Open::existing); }, message);
    };
    reject("DROP TABLE live_revision_entry;",
           "an empty current-schema project missing a live table cannot reopen");
    reject("DELETE FROM live_meta;",
           "an empty current-schema project missing live metadata cannot reopen");
    reject("UPDATE live_meta SET evicted=-1;",
           "an empty current-schema project with negative live metadata cannot reopen");
}

void migrate_v5_without_losing_saved_history() {
    TempProject temporary;
    Revision old;
    har::Timing expected_timing;
    expected_timing.start = har::parse_start_time("2024-03-01T01:00:00.123000+01:00");
    check(expected_timing.start.has_value(), "create approved timing migration fixture");
    expected_timing.phases_ms[static_cast<std::size_t>(har::Phase::blocked)] = 0;
    expected_timing.phases_ms[static_cast<std::size_t>(har::Phase::dns)] = 1.25;
    {
        Project project(temporary.file);
        har::Snapshot source;
        har::Record row{1, "GET", "legacy", 200, 1.0,
                        har::MediaType::text_plain, har::BodyState::present, "old"};
        row.request_fields = {{1, "x-fixture", har::FieldState::present, "first"},
                              {2, "x-fixture", har::FieldState::present, "second"}};
        row.evidence = har::PreservedBytes{"old"};
        row.timing = expected_timing;
        source.rows.push_back(std::move(row));
        old = *project.save(source);
    }
    sqlite3* db = nullptr;
    check(sqlite3_open(temporary.file.string().c_str(), &db) == SQLITE_OK,
          "open migration fixture");
    const auto rc = sqlite3_exec(db, "DROP TABLE live_revision_entry;"
                                    "DROP TABLE live_revision;"
                                    "DROP TABLE live_journal;"
                                    "DROP TABLE live_meta;"
                                    "PRAGMA user_version=5;", nullptr, nullptr, nullptr);
    check(sqlite3_close(db) == SQLITE_OK && rc == SQLITE_OK,
          "restore a valid v5 fixture");
    Project upgraded(temporary.file, Project::Open::existing);
    const auto saved = upgraded.load(old).rows.front();
    check(upgraded.latest() == old && saved.text == "old" &&
          saved.request_fields.size() == 2 &&
          saved.request_fields[0].value == "first" &&
          saved.request_fields[1].value == "second" &&
          saved.original_bytes() == std::optional<std::string_view>{"old"} &&
          saved.timing == expected_timing &&
          upgraded.live_journal().rows.empty() && !upgraded.latest_live(),
          "v5 project gains live tables without altering saved fields, body or timing");
}
} // namespace

int main() {
    try {
        exercise_live_project();
        refine_streamed_original_without_rewriting_identity();
        admission_limit_and_recovery();
        recover_after_failed_finish();
        generation_without_requests();
        frozen_revision_limit();
        generated_proxy_error();
        reject_incomplete_live_schema();
        migrate_v5_without_losing_saved_history();
        std::cout << "live pairs, redaction, durable eviction, freeze/reopen, recovery and v5 migration passed\n";
    } catch (const std::exception& error) {
        std::cerr << "live_history: " << error.what() << '\n';
        return 1;
    }
}
