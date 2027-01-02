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
#include <vector>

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

void expiry_purges_only_reviewed_live_data() {
    TempProject temporary;
    const auto other_file = temporary.dir / "other.db";
    {
        Project project(temporary.file);
        Project other(other_file);
        auto policy = project.service_retention();
        check(policy.revision == 1 && policy.history_hours == 720 &&
                  policy.spool_hours == 24 && policy.diagnostic_hours == 168 &&
                  policy.backup_hours == 720,
              "bounded service retention defaults are persisted");
        auto stale_policy = policy;
        policy.history_hours = 48;
        check(project.set_service_retention(policy) && policy.revision == 2 &&
                  !project.set_service_retention(stale_policy),
              "operator-selected policy uses expected revision");
        auto invalid_policy = policy;
        invalid_policy.spool_hours = 73;
        rejected([&] { (void)project.set_service_retention(invalid_policy); },
                 "service spool retention is bounded");
        LiveHistory live(project, project.reserve_live_generation());
        LiveHistory other_live(other, other.reserve_live_generation());
        LiveRevision frozen;
        for (int connection = 1; connection <= 2; ++connection) {
            const auto start = request(project, 1, connection,
                                       connection == 1 ? "/expired-marker" : "/fresh-marker");
            const auto id = live.start(start);
            live.request_transmitted(id, start.original_request);
            live.response_received(id, response(200, 0, 0));
            live.response_delivered(id, response(200, 0, 0));
            live.finish(id, LiveOutcome::complete, 1.0);
            if (connection == 1) frozen = live.freeze();
        }
        const auto unrelated = request(other, 1, 1, "/other-project-marker");
        const auto unrelated_id = other_live.start(unrelated);
        other_live.finish(unrelated_id, LiveOutcome::dropped, std::nullopt);
        auto in_flight = request(project, 1, 3, "/inflight-marker");
        in_flight.started_at -= std::chrono::hours{24};
        const auto active_id = live.start(in_flight);
        const auto plan = project.preview_live_expiry(1800000000002LL);
        check(plan.journal_ids.size() == 1 && plan.frozen_revisions.size() == 1 &&
              plan.frozen_revisions.front() == frozen.number && plan.frozen_rows == 1 &&
              plan.collateral_rows == 0 && plan.previously_expired == 0,
              "expiry preview selects only fully expired revision and excludes active row");
        check(project.purge_live_expiry(plan) && !project.purge_live_expiry(plan),
              "reviewed purge commits once and rejects a stale plan");
        const auto remaining = project.live_journal();
        check(remaining.rows.size() == 2 && remaining.rows.front().start.original_request.target ==
                  "/fresh-marker" && remaining.rows.back().id == active_id &&
                  !project.latest_live(),
              "purge leaves fresh and in-flight rows and removes whole frozen revision");
        check(other.live_journal().rows.size() == 1,
              "one project purge does not alter another project");
    }
    const auto target_bytes = file_bytes(temporary.file);
    check(target_bytes.find("expired-marker") == std::string::npos &&
          target_bytes.find("fresh-marker") != std::string::npos,
          "secure deletion removes expired synthetic payload from local SQLite");
    check(file_bytes(other_file).find("other-project-marker") != std::string::npos,
          "other owned project remains untouched");
    Project reopened(temporary.file, Project::Open::existing);
    check(reopened.service_retention().history_hours == 48 &&
              reopened.service_retention().revision == 2,
          "service retention override persists across restart");
    const auto after_restart = reopened.preview_live_expiry(1800000000002LL);
    check(after_restart.previously_expired == 1 && after_restart.journal_ids.empty(),
          "retention count survives reopen separately from capacity eviction");
}

void mixed_age_frozen_revision_keeps_fresh_history() {
    TempProject temporary;
    Project project(temporary.file);
    LiveHistory live(project, project.reserve_live_generation());
    for (int connection = 1; connection <= 2; ++connection) {
        const auto id = live.start(request(project, 1, connection,
                                           connection == 1 ? "/old" : "/fresh"));
        live.finish(id, LiveOutcome::dropped, std::nullopt);
    }
    const auto frozen = live.freeze();
    const auto partial = project.preview_live_expiry(1800000000002LL);
    check(partial.journal_ids.size() == 1 && partial.frozen_revisions.empty() &&
          partial.held_expired_rows == 1,
          "mixed-age immutable revision is not eligible while a row is fresh");
    check(project.purge_live_expiry(partial) && project.latest_live() == frozen &&
          project.load_live(frozen).rows.size() == 2 &&
          project.load_live(frozen).rows.back().start.original_request.target == "/fresh",
          "purge preserves the newer frozen row and revision identity");
    check(file_bytes(temporary.file).find("/old") != std::string::npos,
          "previewed held-expired count accurately signals the older frozen bytes remain");
    const auto later = project.preview_live_expiry(1800000000003LL);
    check(later.frozen_revisions.size() == 1 && project.purge_live_expiry(later) &&
          !project.latest_live(),
          "whole revision expires only after its newest row reaches the cutoff");
}

void reject_corrupt_service_retention_state() {
    for (const auto* mutation : {"DROP TABLE service_retention;",
                                 "DELETE FROM service_retention;",
                                 "UPDATE live_meta SET expired=-1;"}) {
        TempProject temporary;
        { Project project(temporary.file); }
        sqlite3* db = nullptr;
        check(sqlite3_open(temporary.file.string().c_str(), &db) == SQLITE_OK,
              "open fictional corrupt-state fixture");
        const auto changed = sqlite3_exec(db, mutation, nullptr, nullptr, nullptr);
        check(sqlite3_close(db) == SQLITE_OK && changed == SQLITE_OK,
              "inject one invalid retention state");
        rejected([&] { Project invalid(temporary.file, Project::Open::existing); },
                 "invalid retention metadata denies project writer startup");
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

void response_capture_exclusion_is_durable() {
    TempProject temporary;
    LiveRevision revision;
    std::uint64_t excluded_id = 0;
    {
        Project project(temporary.file);
        const auto generation = project.reserve_live_generation();
        LiveHistory live(project, generation, 3);
        auto start = request(project, generation, 1, "/no-capture");
        excluded_id = live.start(start);
        live.request_transmitted(excluded_id, start.original_request);
        live.mark_response_capture_excluded(excluded_id);
        const auto marked = live.snapshot().rows.front();
        check(marked.response_capture_excluded && !marked.received_response &&
                  !marked.delivered_response,
              "response exclusion marker commits before response metadata");
        auto downgrade = marked;
        downgrade.response_capture_excluded = false;
        rejected([&] { (void)project.update_live(downgrade); },
                 "response capture exclusion must never revert from true to false");
        rejected([&] { live.response_received(excluded_id, response(200, 4, 4)); },
                 "excluded origin response headers must never reach the journal");
        auto origin = response(200, 4, 4);
        origin.headers.clear();
        live.response_received(excluded_id, origin);
        auto delivered = response(200, 4, 4);
        delivered.headers.clear();
        live.response_delivered(excluded_id, delivered);
        live.finish(excluded_id, LiveOutcome::complete, 2.5);
        const auto row = live.snapshot().rows.front();
        check(row.response_capture_excluded && row.received_response &&
                  row.delivered_response && row.received_response->status == 200 &&
                  row.delivered_response->status == 200 &&
                  row.received_response->headers.empty() &&
                  row.delivered_response->headers.empty() &&
                  row.received_response->body.observed_bytes == 4,
              "excluded responses keep paired status/body accounting without headers");
        revision = live.freeze();

        const auto late_id = live.start(request(project, generation, 2, "/late-exclusion"));
        live.response_received(late_id, response(200, 0, 0));
        rejected([&] { live.mark_response_capture_excluded(late_id); },
                 "late exclusion cannot leave earlier response headers in journal");
        live.finish(late_id, LiveOutcome::incomplete, std::nullopt);
    }
    Project reopened(temporary.file, Project::Open::existing);
    const auto journal = reopened.live_journal();
    check(journal.rows.front().id == excluded_id &&
              journal.rows.front().response_capture_excluded &&
              journal.rows.front().received_response->headers.empty() &&
              journal.rows.front().delivered_response->headers.empty(),
          "MXL3 journal retains response exclusion after project reopen");
    const auto frozen = reopened.load_live(revision);
    check(frozen.rows.size() == 1 && frozen.rows.front().response_capture_excluded &&
              frozen.rows.front().received_response->headers.empty(),
          "frozen revision retains response exclusion independently of later journal rows");
}

void transport_stream_identity_is_durable() {
    TempProject temporary;
    LiveRevision frozen;
    {
        Project project(temporary.file);
        const auto generation = project.reserve_live_generation();
        LiveHistory live(project, generation);
        auto h2_to_h2 = request(project, generation, 1, "/h2");
        h2_to_h2.protocol = "HTTP/2";
        h2_to_h2.client_stream_id = 1;
        h2_to_h2.origin_protocol = LiveHopProtocol::http_2;
        h2_to_h2.origin_stream_id = 1;
        const auto first = live.start(h2_to_h2);
        auto changed = project.live_journal().rows.front();
        changed.start.client_stream_id = 5;
        rejected([&] { (void)project.update_live(changed); },
                 "stream identity cannot change after admission");
        live.finish(first, LiveOutcome::incomplete, std::nullopt);

        auto h2_to_h1 = request(project, generation, 1, "/h1-origin");
        h2_to_h1.protocol = "HTTP/2";
        h2_to_h1.client_stream_id = 3;
        h2_to_h1.normalization = LiveNormalization::h2_to_h1;
        const auto second = live.start(h2_to_h1);
        live.finish(second, LiveOutcome::incomplete, std::nullopt);

        auto h1_to_h2 = request(project, generation, 2, "/h2-origin");
        h1_to_h2.origin_protocol = LiveHopProtocol::http_2;
        h1_to_h2.origin_stream_id = 1;
        h1_to_h2.normalization = LiveNormalization::h1_to_h2;
        const auto third = live.start(h1_to_h2);
        live.finish(third, LiveOutcome::incomplete, std::nullopt);

        auto provisional = request(project, generation, 3, "/before-dial");
        provisional.protocol = "HTTP/2";
        provisional.client_stream_id = 5;
        provisional.origin_protocol = LiveHopProtocol::unknown;
        provisional.origin_stream_id = 0;
        provisional.normalization = LiveNormalization::unknown;
        const auto fourth = live.start(provisional);
        check(project.live_journal().rows.back().start.origin_protocol ==
                  LiveHopProtocol::unknown,
              "provisional H2 client is durable before origin dial");
        rejected([&] { live.origin_negotiated(fourth, LiveHopProtocol::unknown, 0,
                                              LiveNormalization::unknown); },
                 "provisional origin is not a verified hop transition");
        rejected([&] { live.origin_negotiated(fourth, LiveHopProtocol::http_2, 2,
                                              LiveNormalization::none); },
                 "HTTP/2 origin stream ID must be odd");
        rejected([&] { live.origin_negotiated(fourth, LiveHopProtocol::http_1_1, 0,
                                              LiveNormalization::none); },
                 "cross-protocol origin requires normalization");
        live.origin_negotiated(fourth, LiveHopProtocol::http_2, 1,
                               LiveNormalization::none);
        rejected([&] { live.origin_negotiated(fourth, LiveHopProtocol::http_1_1, 0,
                                              LiveNormalization::h2_to_h1); },
                 "origin hop may be committed only once");
        live.finish(fourth, LiveOutcome::incomplete, std::nullopt);

        auto no_origin = provisional;
        no_origin.client_stream_id = 7;
        no_origin.original_request.target = "/origin-failed";
        const auto fifth = live.start(no_origin);
        live.finish(fifth, LiveOutcome::incomplete, std::nullopt);
        frozen = live.freeze();

        auto invalid = h2_to_h1;
        invalid.client_stream_id = 2;
        rejected([&] { (void)live.start(invalid); },
                 "even HTTP/2 client stream ID is rejected");
        invalid = h1_to_h2;
        invalid.normalization = LiveNormalization::none;
        rejected([&] { (void)live.start(invalid); },
                 "missing protocol normalization is rejected");
    }
    Project reopened(temporary.file, Project::Open::existing);
    const auto journal = reopened.live_journal();
    const auto saved = reopened.load_live(frozen);
    check(journal.rows.size() == 5 && saved.rows == journal.rows &&
              journal.rows[0].start.client_stream_id == 1 &&
              journal.rows[0].start.origin_stream_id == 1 &&
              journal.rows[0].start.normalization == LiveNormalization::none &&
              journal.rows[1].start.client_stream_id == 3 &&
              journal.rows[1].start.origin_protocol == LiveHopProtocol::http_1_1 &&
              journal.rows[1].start.normalization == LiveNormalization::h2_to_h1 &&
              journal.rows[2].start.client_stream_id == 0 &&
              journal.rows[2].start.origin_stream_id == 1 &&
              journal.rows[2].start.normalization == LiveNormalization::h1_to_h2 &&
              journal.rows[3].start.client_stream_id == 5 &&
              journal.rows[3].start.origin_protocol == LiveHopProtocol::http_2 &&
              journal.rows[4].start.client_stream_id == 7 &&
              journal.rows[4].start.origin_protocol == LiveHopProtocol::unknown,
          "MXL3 journal and freeze preserve provisional and verified hop identity");
}

void provisional_h2_crash_reopen() {
    TempProject temporary;
    std::uint64_t admitted = 0;
    {
        Project project(temporary.file);
        const auto generation = project.reserve_live_generation();
        LiveHistory live(project, generation);
        auto provisional = request(project, generation, 1, "/provisional-crash");
        provisional.protocol = "HTTP/2";
        provisional.client_stream_id = 1;
        provisional.origin_protocol = LiveHopProtocol::unknown;
        provisional.origin_stream_id = 0;
        provisional.normalization = LiveNormalization::unknown;
        admitted = live.start(provisional);
        check(project.live_journal().rows.front().outcome == LiveOutcome::in_flight,
              "provisional H2 row is durable while connection remains active");
    }
    Project reopened(temporary.file, Project::Open::existing);
    const auto before_recovery = reopened.live_journal().rows.front();
    check(before_recovery.id == admitted &&
              before_recovery.outcome == LiveOutcome::in_flight &&
              before_recovery.start.origin_protocol == LiveHopProtocol::unknown &&
              before_recovery.start.origin_stream_id == 0,
          "reopened project preserves exact provisional H2 row before recovery");
    LiveHistory recovered(reopened, reopened.reserve_live_generation());
    const auto row = recovered.snapshot().rows.front();
    check(row.id == admitted && row.outcome == LiveOutcome::incomplete &&
              row.start.origin_protocol == LiveHopProtocol::unknown,
          "new writer recovers interrupted provisional H2 row without invented hop");
}

std::vector<unsigned char> payload(sqlite3* db, const char* query_text) {
    sqlite3_stmt* statement = nullptr;
    check(sqlite3_prepare_v2(db, query_text, -1, &statement, nullptr) == SQLITE_OK,
          "prepare legacy payload read");
    check(sqlite3_step(statement) == SQLITE_ROW, "read legacy payload row");
    const auto count = sqlite3_column_bytes(statement, 0);
    check(count > 5, "legacy payload must contain header and fields");
    const auto* bytes = static_cast<const unsigned char*>(sqlite3_column_blob(statement, 0));
    check(bytes != nullptr, "legacy payload bytes must exist");
    std::vector<unsigned char> result(bytes, bytes + count);
    check(sqlite3_step(statement) == SQLITE_DONE &&
              sqlite3_finalize(statement) == SQLITE_OK,
          "complete legacy payload read");
    return result;
}

void rewrite_as_legacy(sqlite3* db, const char* query_text, const char* update_text,
                       char version) {
    auto bytes = payload(db, query_text);
    check(bytes[0] == 'M' && bytes[1] == 'X' && bytes[2] == 'L' &&
              bytes[3] == '4' && bytes.size() > 34 && bytes[bytes.size() - 35] == 0 &&
              (version == '1' || version == '2'),
          "current fixture must contain an unexcluded MXL4 row");
    bytes.resize(bytes.size() - 34); // MXL1/2 had no hop or replay-link fields.
    bytes[3] = static_cast<unsigned char>(version);
    if (version == '1')
        bytes.pop_back(); // MXL1 also had no response exclusion field.
    sqlite3_stmt* statement = nullptr;
    check(sqlite3_prepare_v2(db, update_text, -1, &statement, nullptr) == SQLITE_OK,
          "prepare legacy payload write");
    check(sqlite3_bind_blob(statement, 1, bytes.data(), static_cast<int>(bytes.size()),
                            SQLITE_TRANSIENT) == SQLITE_OK &&
              sqlite3_step(statement) == SQLITE_DONE &&
              sqlite3_changes(db) == 1 &&
              sqlite3_finalize(statement) == SQLITE_OK,
          "write one legacy live payload");
}

void reopen_legacy_history_without_transport(char version, const char* protocol) {
    TempProject temporary;
    LiveRevision old_revision;
    {
        Project project(temporary.file);
        const auto generation = project.reserve_live_generation();
        LiveHistory live(project, generation);
        auto start = request(project, generation, 1, "/legacy");
        start.protocol = protocol;
        if (start.protocol != "HTTP/1.1") {
            start.origin_protocol = LiveHopProtocol::unknown;
            start.normalization = LiveNormalization::unknown;
        }
        const auto id = live.start(start);
        live.request_transmitted(id, start.original_request);
        live.response_received(id, response(200, 2, 2));
        live.response_delivered(id, response(200, 2, 2));
        live.finish(id, LiveOutcome::complete, 1.25);
        old_revision = live.freeze();
    }
    sqlite3* db = nullptr;
    check(sqlite3_open(temporary.file.string().c_str(), &db) == SQLITE_OK,
          "open legacy live migration fixture");
    rewrite_as_legacy(db, "SELECT payload FROM live_journal LIMIT 1",
                      "UPDATE live_journal SET payload=?", version);
    rewrite_as_legacy(db, "SELECT payload FROM live_revision_entry LIMIT 1",
                      "UPDATE live_revision_entry SET payload=?", version);
    check(sqlite3_close(db) == SQLITE_OK, "close legacy live migration fixture");
    Project reopened(temporary.file, Project::Open::existing);
    const auto journal = reopened.live_journal();
    const auto frozen = reopened.load_live(old_revision);
    check(journal.rows.size() == 1 && frozen.rows.size() == 1 &&
              !journal.rows.front().response_capture_excluded &&
              !frozen.rows.front().response_capture_excluded &&
              journal.rows.front().received_response &&
              journal.rows.front().received_response->headers.size() == 5 &&
              frozen.rows.front().received_response->status == 200 &&
              journal.rows.front().start.client_stream_id == 0 &&
              journal.rows.front().start.protocol == protocol &&
              journal.rows.front().start.origin_stream_id == 0 &&
              journal.rows.front().start.origin_protocol ==
                  (std::string_view{protocol} == "HTTP/1.1" ? LiveHopProtocol::http_1_1
                                                             : LiveHopProtocol::unknown) &&
              journal.rows.front().start.normalization ==
                  (std::string_view{protocol} == "HTTP/1.1" ? LiveNormalization::none
                                                             : LiveNormalization::unknown),
          "legacy journal and frozen rows reopen without inventing origin transport");
    const auto next_generation = reopened.reserve_live_generation();
    LiveHistory live(reopened, next_generation);
    const auto rewritten = live.freeze();
    check(reopened.load_live(rewritten).rows.front() == journal.rows.front(),
          "legacy row can be frozen into the current MXL4 format without data loss");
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
    reject("DROP TABLE replay_intent;",
           "an empty current-schema project missing one-use receipts cannot reopen");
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
    const auto rc = sqlite3_exec(db,
                                 "DROP TABLE replay_intent;"
                                 "DROP TABLE proxy_rule_snapshot;"
                                 "DROP TABLE proxy_rule_meta;"
                                 "DROP TABLE live_ws_message;"
                                 "DROP TABLE live_ws_meta;"
                                 "DROP TABLE live_revision_entry;"
                                 "DROP TABLE live_revision;"
                                 "DROP TABLE live_journal;"
                                 "DROP TABLE live_meta;"
                                 "DROP TABLE saved_case_id;"
                                 "DROP TABLE event_record;"
                                 "DROP TABLE event_revision;"
                                 "DROP TABLE comparison_note;"
                                 "PRAGMA user_version=5;",
                                 nullptr, nullptr, nullptr);
    check(sqlite3_close(db) == SQLITE_OK && rc == SQLITE_OK,
          "restore a valid v5 fixture");
    Project upgraded(temporary.file, Project::Open::existing);
    check(!upgraded.latest_events(), "existing project starts with no event transcripts");
    check(upgraded.notes().empty(), "migration creates an empty notebook");
    const auto saved = upgraded.load(old).rows.front();
    check(upgraded.latest() == old && saved.text == "old" && saved.request_fields.size() == 2 &&
              saved.request_fields[0].value == "first" &&
              saved.request_fields[1].value == "second" &&
              saved.original_bytes() == std::optional<std::string_view>{"old"} &&
              saved.timing == expected_timing && !saved.case_id &&
              upgraded.live_journal().rows.empty() && !upgraded.latest_live(),
          "v5 project gains live tables without altering saved fields, body or timing");
}

void websocket_journal_is_project_scoped_and_durable() {
    TempProject temporary;
    std::string project_id;
    std::uint64_t connection = 0;
    {
        Project project(temporary.file);
        project_id = project.id();
        const auto generation = project.reserve_live_generation();
        LiveHistory live(project, generation);
        const auto parent = live.start(request(project, generation, 9, "/owned-ws"));
        live.request_transmitted(parent,
            request(project, generation, 9, "/owned-ws").original_request);
        live.response_received(parent, response(101, 0, 0));
        live.response_delivered(parent, response(101, 0, 0));
        LiveWsMessage message;
        message.project_id = project.id();
        message.generation = generation;
        message.connection_id = 9;
        message.exchange_id = parent;
        message.ordinal = 1;
        message.direction = LiveWsDirection::client_to_origin;
        message.text = false;
        message.original_size = 4;
        message.original_availability = LiveWsAvailability::retained;
        message.original_content = std::string("a\0b!", 4);
        message.started_at = std::chrono::sys_time<std::chrono::milliseconds>{
            std::chrono::milliseconds{1800000000100LL}};
        const auto id = live.ws_begin(message);
        message.id = id;
        message.transmitted_size = 4;
        message.transmitted_availability = LiveWsAvailability::retained;
        message.transmitted_content = std::string("x\0y!", 4);
        message.outcome = LiveWsOutcome::forwarded;
        message.duration_ms = 1.0;
        live.ws_finish(id, message);
        auto dishonest_drop = message;
        dishonest_drop.outcome = LiveWsOutcome::dropped;
        rejected([&] { (void)project.update_live_ws(dishonest_drop); },
                 "dropped WS message cannot claim transmitted content");
        auto omitted = message;
        omitted.id = 0;
        omitted.ordinal = 2;
        omitted.direction = LiveWsDirection::origin_to_client;
        omitted.text = true;
        omitted.original_size = 7;
        omitted.original_availability = LiveWsAvailability::omitted_by_policy;
        omitted.original_content.clear();
        omitted.transmitted_size = 0;
        omitted.transmitted_availability = LiveWsAvailability::none;
        omitted.transmitted_content.clear();
        omitted.outcome = LiveWsOutcome::in_flight;
        omitted.duration_ms.reset();
        const auto omitted_id = live.ws_begin(omitted);
        omitted.id = omitted_id;
        omitted.transmitted_size = 7;
        omitted.transmitted_availability = LiveWsAvailability::omitted_by_policy;
        omitted.outcome = LiveWsOutcome::forwarded;
        live.ws_finish(omitted_id, omitted);
        auto pending = omitted;
        pending.id = 0;
        pending.ordinal = 3;
        pending.outcome = LiveWsOutcome::in_flight;
        pending.transmitted_size = 0;
        pending.transmitted_availability = LiveWsAvailability::none;
        (void)live.ws_begin(pending);
        auto bounded = message;
        bounded.id = 0;
        bounded.ordinal = 4;
        bounded.original_size = 33;
        bounded.original_availability = LiveWsAvailability::truncated_by_limit;
        bounded.original_content = std::string(16, 'x');
        bounded.transmitted_size = 0;
        bounded.transmitted_availability = LiveWsAvailability::none;
        bounded.transmitted_content.clear();
        bounded.outcome = LiveWsOutcome::in_flight;
        bounded.duration_ms.reset();
        auto invalid = bounded;
        invalid.original_content.clear();
        rejected([&] { (void)live.ws_begin(invalid); },
                 "WS truncated content requires a nonempty retained prefix");
        const auto bounded_id = live.ws_begin(bounded);
        bounded.id = bounded_id;
        bounded.transmitted_size = 33;
        bounded.transmitted_availability = LiveWsAvailability::truncated_by_limit;
        bounded.transmitted_content = std::string(16, 'y');
        bounded.outcome = LiveWsOutcome::forwarded;
        bounded.duration_ms = 1.0;
        live.ws_finish(bounded_id, bounded);
        check(live.ws_snapshot().messages.size() == 4,
              "WS live snapshot contains distinct ordered message rows");
        connection = parent;
    }
    Project reopened(temporary.file, Project::Open::existing);
    const auto persisted = reopened.live_ws_journal();
    check(persisted.messages.size() == 4 &&
          persisted.messages[0].project_id == project_id &&
          persisted.messages[0].exchange_id == connection &&
          persisted.messages[0].original_content == std::string("a\0b!", 4) &&
          persisted.messages[0].transmitted_content == std::string("x\0y!", 4) &&
          persisted.messages[1].original_content.empty() &&
          persisted.messages[1].transmitted_content.empty() &&
          persisted.messages[2].outcome == LiveWsOutcome::in_flight &&
          persisted.messages[3].original_content == std::string(16, 'x') &&
          persisted.messages[3].transmitted_content == std::string(16, 'y') &&
          persisted.messages[3].original_availability == LiveWsAvailability::truncated_by_limit,
          "WS binary, omission, incomplete and reduced-limit prefixes survive reopen");
    const auto next_generation = reopened.reserve_live_generation();
    LiveHistory recovered(reopened, next_generation);
    check(recovered.ws_snapshot().messages[2].outcome == LiveWsOutcome::incomplete,
          "new capture owner terminalizes a crashed WS message");
}

void websocket_parent_retention_clears_live_and_durable_content() {
    TempProject temporary;
    {
        Project project(temporary.file);
        const auto generation = project.reserve_live_generation();
        LiveHistory live(project, generation, 1);
        const auto parent = live.start(request(project, generation, 1, "/ws-old"));
        live.request_transmitted(parent,
            request(project, generation, 1, "/ws-old").original_request);
        live.response_received(parent, response(101, 0, 0));
        live.response_delivered(parent, response(101, 0, 0));
        LiveWsMessage message;
        message.project_id = project.id();
        message.generation = generation;
        message.connection_id = 1;
        message.exchange_id = parent;
        message.ordinal = 1;
        message.original_size = 6;
        message.original_availability = LiveWsAvailability::retained;
        message.original_content = "secret";
        message.started_at = std::chrono::sys_time<std::chrono::milliseconds>{
            std::chrono::milliseconds{1800000000100LL}};
        message.id = live.ws_begin(message);
        message.transmitted_size = 6;
        message.transmitted_availability = LiveWsAvailability::retained;
        message.transmitted_content = "secret";
        message.outcome = LiveWsOutcome::forwarded;
        live.ws_finish(message.id, message);
        live.finish(parent, LiveOutcome::complete, 1.0);
        check(live.ws_snapshot().messages.size() == 1,
              "WS message visible before HTTP parent eviction");
        const auto next = live.start(request(project, generation, 2, "/new"));
        check(live.ws_snapshot().messages.empty() &&
              live.ws_snapshot().evicted == 1 &&
              project.live_ws_journal() == live.ws_snapshot(),
              "HTTP eviction cascades and reconciles WS content in memory and SQLite");
        live.finish(next, LiveOutcome::incomplete, std::nullopt);
    }
    Project reopened(temporary.file, Project::Open::existing);
    check(reopened.live_ws_journal().messages.empty() &&
          reopened.live_ws_journal().evicted == 1,
          "evicted WS content cannot reappear after project reopen");
}

void migrate_v11_http_history_to_ws_schema() {
    TempProject temporary;
    std::uint64_t parent = 0;
    {
        Project project(temporary.file);
        const auto generation = project.reserve_live_generation();
        LiveHistory live(project, generation);
        parent = live.start(request(project, generation, 1, "/v11"));
        live.finish(parent, LiveOutcome::incomplete, std::nullopt);
    }
    sqlite3* db = nullptr;
    check(sqlite3_open(temporary.file.string().c_str(), &db) == SQLITE_OK,
          "open v11 migration fixture");
    const auto rc = sqlite3_exec(db,
        "DROP TABLE replay_intent;"
        "DROP TABLE proxy_rule_snapshot;"
        "DROP TABLE proxy_rule_meta;"
        "DROP TABLE live_ws_message;"
        "DROP TABLE live_ws_meta;"
        "PRAGMA user_version=11;", nullptr, nullptr, nullptr);
    check(sqlite3_close(db) == SQLITE_OK && rc == SQLITE_OK,
          "restore a valid v11 project with HTTP history");
    Project reopened(temporary.file, Project::Open::existing);
    check(reopened.live_journal().rows.size() == 1 &&
          reopened.live_journal().rows.front().id == parent &&
          reopened.live_ws_journal().messages.empty(),
          "v11 HTTP history survives v12 WS journal migration");
}

void migrate_v12_history_to_project_rules() {
    TempProject temporary;
    std::uint64_t parent = 0;
    {
        Project project(temporary.file);
        const auto generation = project.reserve_live_generation();
        LiveHistory live(project, generation);
        parent = live.start(request(project, generation, 1, "/v12-owned"));
        live.finish(parent, LiveOutcome::incomplete, std::nullopt);
    }
    sqlite3* db = nullptr;
    check(sqlite3_open(temporary.file.string().c_str(), &db) == SQLITE_OK,
          "open v12 migration fixture");
    const auto rc = sqlite3_exec(db,
        "DROP TABLE replay_intent;"
        "DROP TABLE proxy_rule_snapshot;"
        "DROP TABLE proxy_rule_meta;"
        "PRAGMA user_version=12;", nullptr, nullptr, nullptr);
    check(sqlite3_close(db) == SQLITE_OK && rc == SQLITE_OK,
          "restore valid v12 history before rule migration");
    Project reopened(temporary.file, Project::Open::existing);
    check(reopened.live_journal().rows.size() == 1 &&
          reopened.live_journal().rows.front().id == parent &&
          reopened.proxy_rules().revision == 1 && reopened.proxy_rules().encoded.empty(),
          "v12 HTTP history and project identity survive v13 rule migration");
}

void migrate_v13_history_to_replay_intents() {
    TempProject temporary;
    std::uint64_t source = 0;
    {
        Project project(temporary.file);
        LiveHistory live(project, project.reserve_live_generation());
        source = live.start(request(project, 1, 1, "/v13-owned"));
        live.finish(source, LiveOutcome::cancelled, std::nullopt);
    }
    sqlite3* db = nullptr;
    check(sqlite3_open(temporary.file.string().c_str(), &db) == SQLITE_OK,
          "open v13 migration fixture");
    const auto rc = sqlite3_exec(db,
        "DROP TABLE replay_intent; PRAGMA user_version=13;", nullptr, nullptr, nullptr);
    check(sqlite3_close(db) == SQLITE_OK && rc == SQLITE_OK,
          "restore valid v13 history before replay-intent migration");
    Project reopened(temporary.file, Project::Open::existing);
    check(reopened.live_journal().rows.size() == 1 &&
          reopened.live_journal().rows.front().id == source &&
          reopened.proxy_rules().revision == 1,
          "v13 paired history and rule configuration survive v14 migration");
    const auto intent = reopened.reserve_replay_intent(std::string(32, 'a'), source);
    check(intent.state == Project::ReplayIntentState::reserved,
          "v14 replay intent is available after historical project migration");
}

void replay_intent_is_durable_and_keeps_source_on_capacity() {
    TempProject temporary;
    std::uint64_t source = 0;
    std::uint64_t linked = 0;
    {
        Project project(temporary.file);
        LiveHistory live(project, project.reserve_live_generation(), 2);
        source = live.start(request(project, 1, 1, "/source?private=marker"));
        live.finish(source, LiveOutcome::cancelled, std::nullopt);
        const auto pending = live.start(request(project, 1, 2, "/pending"));
        check(live.reserve_replay_intent(std::string(32, 'a'), source).state ==
                  Project::ReplayIntentState::reserved,
              "operator intent is durable before replay admission");
        const auto pending_receipt = live.replay_intent(std::string(32, 'a'));
        check(pending_receipt && pending_receipt->source_id == source &&
              pending_receipt->exchange_id == 0 &&
              !live.replay_intent(std::string(32, 'b')),
              "status lookup reads a reserved intent without creating another command");
        auto replay = request(project, 1, 3, "/chosen?fictional=yes");
        replay.source_label = "replay";
        replay.replay_of = source;
        replay.replay_command_id = std::string(32, 'a');
        rejected([&] { (void)live.start(replay); },
                 "full in-flight journal cannot evict replay source before admission");
        check(live.snapshot().rows.size() == 2 && live.snapshot().rows.front().id == source &&
              live.reserve_replay_intent(std::string(32, 'a'), source).state ==
                  Project::ReplayIntentState::outcome_unknown,
              "failed admission leaves source and uncertain one-use intent intact");
        live.finish(pending, LiveOutcome::cancelled, std::nullopt);
        linked = live.start(replay);
        live.finish(linked, LiveOutcome::cancelled, std::nullopt);
        const auto rows = live.snapshot().rows;
        check(rows.size() == 2 && rows.front().id == source && rows.back().id == linked &&
              rows.back().start.replay_of == source && rows.back().start.source_label == "replay" &&
              rows.back().start.replay_command_id == std::string(32, 'a'),
              "bounded admission evicts a different terminal row and links source before send");
        check(live.reserve_replay_intent(std::string(32, 'a'), source).state ==
                  Project::ReplayIntentState::linked &&
              live.reserve_replay_intent(std::string(32, 'a'), linked).state ==
                  Project::ReplayIntentState::conflict,
              "same command cannot relink or choose another source");
        const auto raw = file_bytes(temporary.file);
        check(raw.find("fictional=yes") == std::string::npos &&
              raw.find("private=marker") == std::string::npos,
              "durable intent and history do not retain query values");
    }
    Project reopened(temporary.file, Project::Open::existing);
    const auto rows = reopened.live_journal().rows;
    check(rows.size() == 2 && rows.front().id == source && rows.back().id == linked &&
          rows.back().start.replay_of == source &&
          reopened.reserve_replay_intent(std::string(32, 'a'), source).state ==
              Project::ReplayIntentState::linked &&
          reopened.replay_intent(std::string(32, 'a')) &&
          reopened.replay_intent(std::string(32, 'a'))->exchange_id == linked,
          "MXL4 provenance and one-use result survive project reopen");
}

void websocket_expiry_purge_disposes_private_content() {
    TempProject temporary;
    {
        Project project(temporary.file);
        const auto generation = project.reserve_live_generation();
        LiveHistory live(project, generation);
        const auto parent = live.start(request(project, generation, 1, "/ws-expired"));
        live.request_transmitted(parent,
            request(project, generation, 1, "/ws-expired").original_request);
        live.response_received(parent, response(101, 0, 0));
        live.response_delivered(parent, response(101, 0, 0));
        LiveWsMessage message;
        message.project_id = project.id();
        message.generation = generation;
        message.connection_id = 1;
        message.exchange_id = parent;
        message.ordinal = 1;
        message.original_size = 7;
        message.original_availability = LiveWsAvailability::retained;
        message.original_content = "private";
        message.started_at = std::chrono::sys_time<std::chrono::milliseconds>{
            std::chrono::milliseconds{1800000000100LL}};
        message.id = live.ws_begin(message);
        message.transmitted_size = 7;
        message.transmitted_availability = LiveWsAvailability::retained;
        message.transmitted_content = "private";
        message.outcome = LiveWsOutcome::forwarded;
        live.ws_finish(message.id, message);
        live.finish(parent, LiveOutcome::complete, 1.0);
        const auto reviewed = project.preview_live_expiry(1800000001000LL);
        check(reviewed.journal_ids.size() == 1 && reviewed.journal_ids.front() == parent,
              "expiry review names completed WS parent");
        check(project.purge_live_expiry(reviewed), "reviewed expiry purge succeeds");
        check(project.live_ws_journal().messages.empty() &&
              project.live_ws_journal().evicted == 0,
              "explicit expiry removes WS payload without claiming capacity eviction");
    }
    Project reopened(temporary.file, Project::Open::existing);
    check(reopened.live_ws_journal().messages.empty() &&
          reopened.live_ws_journal().evicted == 0,
          "expiry disposal remains private after reopen");
}

void websocket_journal_bounds_and_inflight_admission() {
    TempProject temporary;
    {
        Project project(temporary.file);
        const auto generation = project.reserve_live_generation();
        LiveHistory live(project, generation);
        const auto parent = live.start(request(project, generation, 1, "/ws-cap"));
        live.response_received(parent, response(101, 0, 0));
        live.response_delivered(parent, response(101, 0, 0));
        LiveWsMessage message;
        message.project_id = project.id();
        message.generation = generation;
        message.connection_id = 1;
        message.exchange_id = parent;
        message.original_availability = LiveWsAvailability::omitted_by_policy;
        message.started_at = std::chrono::sys_time<std::chrono::milliseconds>{
            std::chrono::milliseconds{1800000000100LL}};
        for (std::uint64_t ordinal = 1; ordinal <= 513; ++ordinal) {
            message.id = 0;
            message.ordinal = ordinal;
            message.outcome = LiveWsOutcome::in_flight;
            message.transmitted_size = 0;
            message.transmitted_availability = LiveWsAvailability::none;
            message.duration_ms.reset();
            message.id = live.ws_begin(message);
            message.outcome = LiveWsOutcome::forwarded;
            message.transmitted_availability = LiveWsAvailability::omitted_by_policy;
            live.ws_finish(message.id, message);
        }
        const auto snapshot = live.ws_snapshot();
        check(snapshot.messages.size() == 512 && snapshot.evicted == 1 &&
              snapshot.messages.front().ordinal == 2 &&
              snapshot.messages.back().ordinal == 513 &&
              project.live_ws_journal() == snapshot,
              "513th completed WS message evicts oldest with exact durable accounting");
    }
    Project reopened(temporary.file, Project::Open::existing);
    check(reopened.live_ws_journal().messages.size() == 512 &&
          reopened.live_ws_journal().evicted == 1,
          "bounded WS journal survives reopen");

    TempProject exhausted;
    Project project(exhausted.file);
    const auto generation = project.reserve_live_generation();
    LiveHistory live(project, generation);
    const auto parent = live.start(request(project, generation, 1, "/ws-inflight"));
    live.response_received(parent, response(101, 0, 0));
    live.response_delivered(parent, response(101, 0, 0));
    LiveWsMessage message;
    message.project_id = project.id();
    message.generation = generation;
    message.connection_id = 1;
    message.exchange_id = parent;
    message.original_availability = LiveWsAvailability::omitted_by_policy;
    message.started_at = std::chrono::sys_time<std::chrono::milliseconds>{
        std::chrono::milliseconds{1800000000100LL}};
    for (std::uint64_t ordinal = 1; ordinal <= 512; ++ordinal) {
        message.ordinal = ordinal;
        (void)live.ws_begin(message);
    }
    message.ordinal = 513;
    rejected([&] { (void)live.ws_begin(message); },
             "all-in-flight WS journal rejects admission before onward forwarding");
    check(live.ws_snapshot().messages.size() == 512 &&
          live.ws_snapshot().evicted == 0 &&
          project.live_ws_journal() == live.ws_snapshot(),
          "failed all-in-flight admission leaves durable and live state identical");
}
} // namespace

int main() {
    try {
        exercise_live_project();
        expiry_purges_only_reviewed_live_data();
        mixed_age_frozen_revision_keeps_fresh_history();
        reject_corrupt_service_retention_state();
        refine_streamed_original_without_rewriting_identity();
        admission_limit_and_recovery();
        recover_after_failed_finish();
        generation_without_requests();
        frozen_revision_limit();
        generated_proxy_error();
        response_capture_exclusion_is_durable();
        transport_stream_identity_is_durable();
        provisional_h2_crash_reopen();
        reopen_legacy_history_without_transport('1', "HTTP/1.1");
        reopen_legacy_history_without_transport('2', "HTTP/1.0");
        reopen_legacy_history_without_transport('2', "HTTP/2");
        reject_incomplete_live_schema();
        migrate_v5_without_losing_saved_history();
        websocket_journal_is_project_scoped_and_durable();
        websocket_parent_retention_clears_live_and_durable_content();
        migrate_v11_http_history_to_ws_schema();
        migrate_v12_history_to_project_rules();
        migrate_v13_history_to_replay_intents();
        replay_intent_is_durable_and_keeps_source_on_capacity();
        websocket_expiry_purge_disposes_private_content();
        websocket_journal_bounds_and_inflight_admission();
        std::cout << "live pairs, MXL4 replay links, MXL1/2 reopen and migrations passed\n";
    } catch (const std::exception& error) {
        std::cerr << "live_history: " << error.what() << '\n';
        return 1;
    }
}
