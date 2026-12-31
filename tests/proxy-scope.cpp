#include "mapp/proxy/scope.hpp"

#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

using namespace mapp::proxy;
constexpr std::string_view project = "0123456789abcdef0123456789abcdef";

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

ScopeConfig base() {
    ScopeConfig config;
    config.project_id = project;
    config.generation = 7;
    return config;
}

ScopeInput input(std::string_view host = "service.test", std::uint16_t port = 443,
                 std::optional<std::string_view> path = "/public",
                 std::optional<std::string_view> method = "GET",
                 std::optional<std::uint16_t> status = std::nullopt,
                 std::optional<std::string_view> media = std::nullopt) {
    return {host, port, path, method, status, media};
}

ScopeDecision decide(const ScopePolicy& policy, ScopeKind kind, ScopePhase phase,
                     const ScopeInput& value) {
    return policy.evaluate(kind, phase, project, 7, value);
}

void invalid(const ScopeConfig& config, ScopeConfigError error, const char* message) {
    const ScopePolicy policy(config);
    require(!policy.configured() && policy.configuration_error() == error, message);
    const auto result = decide(policy, ScopeKind::route, ScopePhase::request, input());
    require(!result.include && result.source == ScopeDecisionSource::invalid_policy,
            "invalid policy must fail closed");
}

void test_defaults_and_binding() {
    const ScopePolicy policy(base());
    require(policy.configured() && policy.configuration_error() == ScopeConfigError::none,
            "empty valid policy must configure");
    require(policy.matches_session(project, 7), "policy must match exact project and generation");
    const ScopePolicy copy = policy;
    const auto result = copy.preview(ScopePhase::request, project, 7, input());
    require(result.route.include && result.capture.include && !result.intercept.include,
            "route/capture should default include and intercept should default exclude");
    require(result.route.source == ScopeDecisionSource::default_action &&
                result.capture.source == ScopeDecisionSource::default_action &&
                result.intercept.source == ScopeDecisionSource::default_action,
            "no-match defaults must be explicit in preview");
    const auto wrong_generation = policy.preview(ScopePhase::request, project, 8, input());
    require(!wrong_generation.route.include && !wrong_generation.capture.include &&
                !wrong_generation.intercept.include &&
                wrong_generation.route.source == ScopeDecisionSource::wrong_session,
            "another generation must not inherit scope");
    const auto wrong_project = policy.preview(ScopePhase::request,
                                              "ffffffffffffffffffffffffffffffff", 7, input());
    require(!wrong_project.route.include && !wrong_project.capture.include &&
                !wrong_project.intercept.include &&
                wrong_project.route.source == ScopeDecisionSource::wrong_session,
            "another project must not inherit scope");
    require(!decide(policy, ScopeKind::route, ScopePhase::response,
                    input("service.test", 443, "/public", "GET", 200, "text/plain"))
                 .include,
            "response must never re-evaluate the already chosen route");
}

void test_request_matrix_and_precedence() {
    ScopeConfig config = base();
    ScopeSelector include_selector;
    include_selector.host = "Service.Test";
    include_selector.port = 443;
    include_selector.path_prefix = "/private";
    include_selector.method = "GET";
    config.route.rules.push_back({"allow-private", ScopePhase::request,
                                  ScopeAction::include, include_selector});
    ScopeSelector exclude_selector;
    exclude_selector.path_prefix = "/private/admin";
    config.route.rules.push_back({"deny-admin", ScopePhase::request,
                                  ScopeAction::exclude, exclude_selector});
    config.capture.rules.push_back({"do-not-capture-admin", ScopePhase::request,
                                    ScopeAction::exclude, exclude_selector});
    ScopeSelector intercept_selector;
    intercept_selector.path_prefix = "/private/review";
    config.intercept.rules.push_back({"review", ScopePhase::request,
                                      ScopeAction::include, intercept_selector});
    const ScopePolicy policy(config);
    require(policy.configured(), "request matrix must configure");
    const auto allow = policy.preview(ScopePhase::request, project, 7,
                                      input("SERVICE.TEST", 443, "/private/report", "GET"));
    require(allow.route.include && allow.route.source == ScopeDecisionSource::include_rule &&
                allow.route.rule_id == "allow-private", "exact host/port/path/method must include");
    require(allow.capture.include && allow.capture.source == ScopeDecisionSource::default_action,
            "capture rules must not change route selection");
    require(!allow.intercept.include &&
                allow.intercept.source == ScopeDecisionSource::include_no_match,
            "intercept include should apply only to matching path");
    const auto admin = policy.preview(ScopePhase::request, project, 7,
                                      input("service.test", 443, "/private/admin/log", "GET"));
    require(!admin.route.include && admin.route.source == ScopeDecisionSource::exclude_rule &&
                admin.route.rule_id == "deny-admin", "exclusion must beat matching inclusion");
    require(!admin.capture.include && admin.capture.rule_id == "do-not-capture-admin",
            "capture exclusion must be independent of route");
    const auto review = policy.preview(ScopePhase::request, project, 7,
                                       input("service.test", 443, "/private/review", "GET"));
    require(review.route.include && review.intercept.include &&
                review.intercept.rule_id == "review", "intercept selection must be independent");
    for (const auto& variant : {
             input("other.test", 443, "/private/report", "GET"),
             input("service.test", 444, "/private/report", "GET"),
             input("service.test", 443, "/private/report", "POST"),
             input("service.test", 443, "/private-item", "GET"),
         }) {
        const auto decision = decide(policy, ScopeKind::route, ScopePhase::request, variant);
        require(!decision.include && decision.source == ScopeDecisionSource::include_no_match,
                "a phase with include rules is a whitelist; path boundaries are literal");
    }
    const auto explicit_default = decide(policy, ScopeKind::capture, ScopePhase::request,
                                         input("other.test", 443, "/ordinary", "GET"));
    require(explicit_default.include &&
                explicit_default.source == ScopeDecisionSource::default_action,
            "a set with only exclusions retains its explicit default");
}

void test_response_phase_and_opaque_connect() {
    ScopeConfig config = base();
    ScopeSelector response_selector;
    response_selector.status = 200;
    response_selector.media_type = "text/html";
    config.capture.rules.push_back({"omit-html", ScopePhase::response,
                                    ScopeAction::exclude, response_selector});
    ScopeSelector json_selector;
    json_selector.media_type = "application/json";
    config.intercept.rules.push_back({"review-json", ScopePhase::response,
                                      ScopeAction::include, json_selector});
    ScopeSelector private_selector;
    private_selector.path_prefix = "/private";
    config.route.rules.push_back({"deny-private", ScopePhase::request,
                                  ScopeAction::exclude, private_selector});
    const ScopePolicy policy(config);
    const auto request = policy.preview(ScopePhase::request, project, 7, input());
    require(request.capture.include && request.capture.pending_response_rules &&
                (request.capture.unavailable_fields & (scope_status | scope_media_type)) ==
                    (scope_status | scope_media_type),
            "response-only exclusion must be reported as pending, not suppress request capture");
    require(!request.intercept.include && request.intercept.pending_response_rules &&
                (request.intercept.unavailable_fields & scope_media_type) != 0,
            "pre-response preview must identify deferred media selector");
    const auto html = policy.preview(ScopePhase::response, project, 7,
                                     input("service.test", 443, "/public", "GET", 200,
                                           "TEXT/HTML; charset=utf-8"));
    require(!html.capture.include && html.capture.source == ScopeDecisionSource::exclude_rule &&
                html.capture.rule_id == "omit-html", "status and media must select response");
    require(!html.intercept.include &&
                html.intercept.source == ScopeDecisionSource::include_no_match,
            "response intercept whitelist should reject another media type");
    const auto json = policy.preview(ScopePhase::response, project, 7,
                                     input("service.test", 443, "/public", "GET", 200,
                                           "application/json; charset=utf-8"));
    require(json.capture.include && json.intercept.include &&
                json.intercept.rule_id == "review-json",
            "response media selector must ignore content-type parameters");
    const auto not_200 = decide(policy, ScopeKind::capture, ScopePhase::response,
                                input("service.test", 443, "/public", "GET", 201));
    require(not_200.include && not_200.source == ScopeDecisionSource::default_action &&
                (not_200.unavailable_fields & scope_media_type) == 0,
            "known status mismatch must defeat an otherwise unavailable media selector");
    const auto missing_media = decide(policy, ScopeKind::capture, ScopePhase::response,
                                      input("service.test", 443, "/public", "GET", 200));
    require(!missing_media.include &&
                missing_media.source == ScopeDecisionSource::unavailable_exclusion &&
                (missing_media.unavailable_fields & scope_media_type) != 0,
            "a potentially matching exclusion must fail closed when response media is absent");
    const auto opaque = decide(policy, ScopeKind::route, ScopePhase::request,
                               input("service.test", 443, std::nullopt, std::nullopt));
    require(!opaque.include &&
                opaque.source == ScopeDecisionSource::unavailable_exclusion &&
                (opaque.unavailable_fields & scope_path) != 0,
            "opaque CONNECT cannot claim its unseen inner path is outside an exclusion");
}

void test_response_preview_relevance() {
    ScopeConfig config = base();
    ScopeSelector selector;
    selector.host = "other.test";
    selector.port = 8443;
    selector.path_prefix = "/events";
    selector.method = "POST";
    selector.status = 200;
    selector.media_type = "text/event-stream";
    config.capture.rules.push_back({"other-response", ScopePhase::response,
                                    ScopeAction::exclude, selector});
    const ScopePolicy policy(config);
    for (const auto& known_mismatch : {
             input("service.test", 8443, "/events", "POST"),
             input("other.test", 443, "/events", "POST"),
             input("other.test", 8443, "/other", "POST"),
             input("other.test", 8443, "/events", "GET"),
         }) {
        const auto preview = decide(policy, ScopeKind::capture, ScopePhase::request,
                                    known_mismatch);
        require(preview.include && !preview.pending_response_rules &&
                    preview.unavailable_fields == 0 &&
                    preview.source == ScopeDecisionSource::default_action,
                "known request mismatch must not report unrelated response selectors pending");
    }
    const auto relevant = decide(policy, ScopeKind::capture, ScopePhase::request,
                                 input("OTHER.TEST", 8443, "/events/one", "POST"));
    require(relevant.include && relevant.pending_response_rules &&
                relevant.unavailable_fields == (scope_status | scope_media_type),
            "matching known fields must report only unseen response selectors pending");

    ScopeConfig opaque_config = base();
    ScopeSelector opaque_selector;
    opaque_selector.host = "other.test";
    opaque_selector.path_prefix = "/events";
    opaque_selector.status = 200;
    opaque_config.capture.rules.push_back({"opaque-response", ScopePhase::response,
                                           ScopeAction::exclude, opaque_selector});
    const auto opaque = decide(ScopePolicy(opaque_config), ScopeKind::capture,
                               ScopePhase::request,
                               input("other.test", 8443, std::nullopt, "CONNECT"));
    require(opaque.include && opaque.pending_response_rules &&
                opaque.unavailable_fields == (scope_path | scope_status),
            "unseen inner path and response status remain pending on opaque CONNECT preview");
}

void test_inspected_connect_defers_only_inner_fields() {
    ScopeConfig config = base();
    ScopeSelector include_path;
    include_path.host = "inspect.test";
    include_path.path_prefix = "/public";
    include_path.method = "GET";
    config.route.rules.push_back({"allow-public", ScopePhase::request,
                                  ScopeAction::include, include_path});
    ScopeSelector private_path;
    private_path.host = "inspect.test";
    private_path.path_prefix = "/private";
    config.route.rules.push_back({"deny-private", ScopePhase::request,
                                  ScopeAction::exclude, private_path});
    const ScopePolicy policy(config);
    const auto inspected = policy.evaluate_connect_outer(project, 7, "INSPECT.TEST", 443, true);
    require(inspected.include && inspected.source == ScopeDecisionSource::deferred_inner &&
                inspected.pending_inner_rules &&
                (inspected.unavailable_fields & (scope_path | scope_method)) ==
                    (scope_path | scope_method),
            "inspected outer CONNECT may proceed only provisionally for matching inner rules");
    const auto opaque = policy.evaluate_connect_outer(project, 7, "inspect.test", 443, false);
    require(!opaque.include &&
                opaque.source == ScopeDecisionSource::unavailable_exclusion &&
                (opaque.unavailable_fields & scope_path) != 0,
            "opaque CONNECT must deny an unseen potentially excluded path");
    require(decide(policy, ScopeKind::route, ScopePhase::request,
                   input("inspect.test", 443, "/public/ok", "GET"))
                .include,
            "decrypted inner request must pass its own final route evaluation");
    require(!decide(policy, ScopeKind::route, ScopePhase::request,
                    input("inspect.test", 443, "/private/ok", "GET"))
                 .include,
            "decrypted inner exclusion must deny before forwarding origin request bytes");
    require(!policy.evaluate_connect_outer(project, 7, "other.test", 443, true).include,
            "outer host whitelist mismatch must deny before dial");

    ScopeSelector connect_exclude;
    connect_exclude.host = "inspect.test";
    connect_exclude.port = 443;
    connect_exclude.method = "CONNECT";
    config.route.rules.push_back({"deny-connect", ScopePhase::request,
                                  ScopeAction::exclude, connect_exclude});
    const auto denied = ScopePolicy(config).evaluate_connect_outer(project, 7,
                                                                   "inspect.test", 443, true);
    require(!denied.include && denied.source == ScopeDecisionSource::exclude_rule &&
                denied.rule_id == "deny-connect",
            "conclusive outer CONNECT exclusion must deny before dial");
    ScopeConfig bad = base();
    connect_exclude.path_prefix = "/inner";
    bad.route.rules.push_back({"ambiguous-connect", ScopePhase::request,
                               ScopeAction::exclude, connect_exclude});
    invalid(bad, ScopeConfigError::invalid_route_rule,
            "CONNECT method cannot be combined with unseen inner path");
}

void test_invalid_configs_and_private_preview() {
    ScopeConfig config = base();
    config.project_id = "NOT-A-PROJECT";
    invalid(config, ScopeConfigError::invalid_session, "project ID must be bounded and canonical");
    config = base();
    config.generation = 0;
    invalid(config, ScopeConfigError::invalid_session, "generation zero must fail closed");
    config = base();
    for (int index = 0; index < 65; ++index) {
        config.route.rules.push_back({"r" + std::to_string(index), ScopePhase::request,
                                      ScopeAction::include, {}});
    }
    invalid(config, ScopeConfigError::too_many_rules, "rule count must be bounded");
    config = base();
    config.route.rules.push_back({"same", ScopePhase::request, ScopeAction::include, {}});
    config.capture.rules.push_back({"same", ScopePhase::request, ScopeAction::include, {}});
    invalid(config, ScopeConfigError::duplicate_or_invalid_id,
            "rule IDs must be unambiguous across sets");
    config = base();
    config.route.rules.push_back({"bad id", ScopePhase::request, ScopeAction::include, {}});
    invalid(config, ScopeConfigError::duplicate_or_invalid_id,
            "rule IDs must not contain headers, whitespace, or controls");
    config = base();
    config.route.rules.push_back({"response-route", ScopePhase::response,
                                  ScopeAction::include, {}});
    invalid(config, ScopeConfigError::invalid_route_rule,
            "routing must not depend on a response phase");
    config = base();
    config.route.rules.push_back({"status-route", ScopePhase::request,
                                  ScopeAction::include, {}});
    config.route.rules.back().selector.status = 200;
    invalid(config, ScopeConfigError::invalid_route_rule,
            "routing must reject response-only selectors");
    config = base();
    config.capture.rules.push_back({"early-status", ScopePhase::request,
                                    ScopeAction::include, {}});
    config.capture.rules.back().selector.status = 200;
    invalid(config, ScopeConfigError::invalid_selector_phase,
            "request-phase capture must reject response-only selectors");

    const auto check_selector = [](ScopeSelector selector, const char* message) {
        ScopeConfig item = base();
        item.capture.rules.push_back({"bad-selector", ScopePhase::response,
                                      ScopeAction::exclude, std::move(selector)});
        invalid(item, ScopeConfigError::invalid_selector, message);
    };
    ScopeSelector selector;
    selector.host = "*.test";
    check_selector(selector, "wildcard host patterns must be rejected");
    selector = {};
    selector.host = "::not-an-ipv6";
    check_selector(selector, "malformed IPv6 must be rejected");
    selector = {};
    selector.port = 0;
    check_selector(selector, "zero port must be rejected");
    selector = {};
    selector.path_prefix = "/private/*";
    check_selector(selector, "wildcard paths must be rejected");
    selector = {};
    selector.path_prefix = "/private/../public";
    check_selector(selector, "path traversal selectors must be rejected");
    selector = {};
    selector.path_prefix = "/private?token=secret";
    check_selector(selector, "query-bearing selectors must be rejected");
    selector = {};
    selector.path_prefix = "/pri%76ate";
    check_selector(selector, "encoded selectors must be rejected to avoid path ambiguity");
    selector = {};
    selector.method = "get";
    check_selector(selector, "method selection must be case-exact");
    selector = {};
    selector.status = 600;
    check_selector(selector, "invalid response status must be rejected");
    selector = {};
    selector.media_type = "text/*";
    check_selector(selector, "wildcard media patterns must be rejected");
    selector = {};
    selector.media_type = "text/html\r\nSecret: x";
    check_selector(selector, "header injection must be rejected");

    config = base();
    config.route.rules.push_back({"safe-id", ScopePhase::request,
                                  ScopeAction::exclude, {}});
    config.route.rules.back().selector.path_prefix = "/private";
    const ScopePolicy policy(config);
    const auto query = decide(policy, ScopeKind::route, ScopePhase::request,
                              input("service.test", 443, "/private?token=fictional-secret"));
    require(!query.include && query.source == ScopeDecisionSource::unavailable_exclusion &&
                query.rule_id == "safe-id" &&
                query.rule_id.find("fictional-secret") == std::string::npos,
            "query-bearing preview input must fail closed without echoing query text");
    const auto ipv6 = decide(ScopePolicy(base()), ScopeKind::route, ScopePhase::request,
                             input("::1", 443));
    require(ipv6.include, "canonical IPv6 outer host must remain selectable");
}

} // namespace

int main() {
    try {
        test_defaults_and_binding();
        test_request_matrix_and_precedence();
        test_response_phase_and_opaque_connect();
        test_response_preview_relevance();
        test_inspected_connect_defers_only_inner_fields();
        test_invalid_configs_and_private_preview();
    } catch (const std::exception& error) {
        std::cerr << "proxy-scope: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
