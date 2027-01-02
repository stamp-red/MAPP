#include "mapp/project.hpp"
#include "mapp/proxy/rewrite.hpp"

#ifdef _MSC_VER
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace mapp;
using namespace mapp::proxy;
namespace fs = std::filesystem;
constexpr std::string_view project_id = "0123456789abcdef0123456789abcdef";

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

RewriteConfig base() {
    return {std::string(project_id), 7, 1, {}};
}

RewriteRule rule(std::string id, RewriteTarget target, std::string header,
                 std::string needle, std::string replacement) {
    RewriteRule result;
    result.id = std::move(id);
    result.target = target;
    result.header = std::move(header);
    result.needle = std::move(needle);
    result.replacement = std::move(replacement);
    result.selector.host = "127.0.0.1";
    result.selector.port = 12345;
    result.selector.path_prefix = "/owned";
    result.selector.method = "POST";
    return result;
}

ScopeInput input(std::optional<std::string_view> media = "text/plain") {
    return {"127.0.0.1", 12345, "/owned/item", "POST", {}, media};
}

void policy_order_scope_limits() {
    auto config = base();
    config.rules.push_back(rule("first", RewriteTarget::request_header, "X-Owned", "A", "B"));
    config.rules.push_back(rule("second", RewriteTarget::request_header, "X-Owned", "B", "C"));
    const RewritePolicy policy(config);
    check(policy.configured(), "valid ordered policy");
    auto changed = policy.apply(RewriteTarget::request_header, project_id, 7,
                                input(), "X-Owned", "A");
    check(changed && changed.value == "C" && changed.replacements == 2 &&
          changed.changed_rules == std::vector<std::string>({"first", "second"}),
          "noncommutative order and preview IDs");
    check(policy.apply(RewriteTarget::request_header, project_id, 7,
                       {"127.0.0.1", 12345, "/other", "POST", {}, {}},
                       "X-Owned", "A").value == "A", "path scope");
    check(!policy.apply(RewriteTarget::request_header, project_id, 8,
                        input(), "X-Owned", "A"), "wrong generation denied");
    std::swap(config.rules[0], config.rules[1]);
    check(RewritePolicy(config).apply(RewriteTarget::request_header, project_id, 7,
                                      input(), "X-Owned", "A").value == "B",
          "reorder changes actual result");
    config.rules[1].enabled = false;
    check(RewritePolicy(config).apply(RewriteTarget::request_header, project_id, 7,
                                      input(), "X-Owned", "A").value == "A",
          "disable changes actual result");
    config.rules.clear();
    config.rules.push_back(rule("body", RewriteTarget::request_body, {}, "A", "Z"));
    const RewritePolicy body(config);
    check(body.selects(RewriteTarget::request_body, project_id, 7, input()),
          "text body selected");
    check(!body.selects(RewriteTarget::request_body, project_id, 7,
                        input("application/octet-stream")), "binary body skipped");
    check(!body.selects(RewriteTarget::request_body, project_id, 7,
                        input("text/event-stream")), "SSE skipped");
    check(!body.selects(RewriteTarget::request_body, project_id, 7,
                        input("Text/Event-Stream ; charset=utf-8")),
          "SSE with media whitespace skipped");
    check(body.apply(RewriteTarget::request_body, project_id, 7, input(), {}, "A").value == "Z",
          "text body changed");
    auto oversized = body.apply(RewriteTarget::request_body, project_id, 7,
                                input(), {}, std::string(65537, 'A'));
    check(oversized.error == RewriteError::too_large && oversized.value.empty() &&
          oversized.changed_rules.empty(), "oversized selected input fails without partial output");
    auto invalid_utf8 = body.apply(RewriteTarget::request_body, project_id, 7,
                                   input(), {}, std::string{"\xff", 1});
    check(invalid_utf8.error == RewriteError::invalid_text && invalid_utf8.value.empty(),
          "invalid UTF-8 fails before send");
    config.rules[0] = rule("first-body", RewriteTarget::request_body, {}, "A", "B");
    config.rules.push_back(rule("later-limit", RewriteTarget::request_body, {}, "B", "C"));
    const auto partial = RewritePolicy(config).apply(
        RewriteTarget::request_body, project_id, 7, input(), {}, std::string(1024, 'A'));
    check(partial.error == RewriteError::evaluation_limit && partial.value.empty() &&
          partial.changed_rules.empty() && partial.replacements == 0,
          "later rule failure discards earlier staged mutation");
    config.rules.pop_back();
    config.rules[0] = rule("ws", RewriteTarget::websocket_client_text, {}, "A", "B");
    check(RewritePolicy(config).apply(RewriteTarget::websocket_client_text,
                                      project_id, 7, input({}), {}, "A").value == "B",
          "WS text changed");
    config.rules[0].selector.media_type = "text/plain";
    check(!RewritePolicy(config).configured(), "unavailable WS media selector rejected");
    config.rules[0] = rule("locked", RewriteTarget::request_header, "Host", "a", "b");
    check(!RewritePolicy(config).configured(), "route header locked");
    for (auto name : {"Authorization", "Cookie", "Forwarded", "Via", "X-Forwarded-For",
                      "CF-Connecting-IP", "Content-Length", "Content-Type",
                      "Sec-WebSocket-Key", "Sec-WebSocket-Protocol"}) {
        config.rules[0].header = name;
        check(!RewritePolicy(config).configured(), "protected header locked");
    }
    config.rules[0].header = "X-Owned";
    config.rules[0].replacement = config.rules[0].needle;
    check(!RewritePolicy(config).configured(), "no-op rule rejected before preview and save");
    config.rules[0].replacement = "a\r\nb";
    check(!RewritePolicy(config).configured(), "CRLF replacement rejected");
}

void storage_and_codec() {
    auto config = base();
    config.rules.push_back(rule("one", RewriteTarget::request_header, "X-Owned", "A", "B"));
    const auto encoded = encode_rewrite_rules(config.rules);
    check(encoded.has_value(), "encode rules");
    check(decode_rewrite_rules(*encoded) == config.rules, "canonical round trip");
    check(!decode_rewrite_rules(*encoded + "junk"), "partial payload rejected");
    const auto directory = fs::temp_directory_path() /
        ("mapp-rules-" + std::to_string(std::chrono::steady_clock::now()
                                            .time_since_epoch().count()));
    check(fs::create_directory(directory), "private fixture directory");
    const auto file = directory / "project.db";
    try {
        {
            Project project(file);
            auto state = project.proxy_rules();
            check(state.revision == 1 && state.encoded.empty() && !state.can_undo,
                  "fresh rule state");
            auto stale = state;
            check(project.set_proxy_rules(state, *encoded) && state.revision == 2 &&
                  state.can_undo, "atomic rule save");
            check(!project.set_proxy_rules(stale, *encoded), "stale revision rejected");
            check(project.undo_proxy_rules(state) && state.encoded.empty() &&
                  state.can_redo, "undo snapshot");
            check(project.redo_proxy_rules(state) && state.encoded == *encoded &&
                  state.revision == 4, "redo snapshot");
            check(project.undo_proxy_rules(state), "undo before branch");
            check(project.set_proxy_rules(state, *encoded) && !state.can_redo,
                  "new edit removes redo branch");
            for (int i = 0; i < 70; ++i)
                check(project.set_proxy_rules(state, *encoded), "bounded revision save");
            check(state.can_undo, "bounded undo remains");
        }
        {
            Project reopened(file, Project::Open::existing);
            check(reopened.proxy_rules().encoded == *encoded, "project-local reopen");
        }
        sqlite3* db = nullptr;
        check(sqlite3_open(file.string().c_str(), &db) == SQLITE_OK, "open test DB");
        sqlite3_stmt* query = nullptr;
        check(sqlite3_prepare_v2(db, "SELECT count(*) FROM proxy_rule_snapshot", -1,
                                 &query, nullptr) == SQLITE_OK, "snapshot count query");
        check(sqlite3_step(query) == SQLITE_ROW && sqlite3_column_int(query, 0) == 64,
              "bounded snapshot count");
        sqlite3_finalize(query);
        sqlite3_close(db);
        const auto gap = directory / "gap.db";
        check(fs::copy_file(file, gap), "copy private malformed-history fixture");
        db = nullptr;
        check(sqlite3_open(gap.string().c_str(), &db) == SQLITE_OK, "open gap fixture");
        check(sqlite3_exec(db, "DELETE FROM proxy_rule_snapshot WHERE id=("
                               "SELECT max(id)-1 FROM proxy_rule_snapshot)",
                           nullptr, nullptr, nullptr) == SQLITE_OK, "create bounded gap");
        sqlite3_close(db);
        bool refused_gap = false;
        try { Project malformed(gap, Project::Open::existing); }
        catch (const ProjectError&) { refused_gap = true; }
        check(refused_gap, "nonadjacent revision history refused before mutation");
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(directory, ignored);
        throw;
    }
    std::error_code ignored;
    fs::remove_all(directory, ignored);
}
} // namespace

int main() {
    policy_order_scope_limits();
    storage_and_codec();
}
