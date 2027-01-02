#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mapp::proxy {

enum class ScopeKind { route, capture, intercept };
enum class ScopePhase { request, response };
enum class ScopeAction { include, exclude };

// Selectors are exact literals except path_prefix, which matches a path
// segment and its descendants. Paths contain no query, fragment, or escapes.
// An omitted selector is unrestricted. Status and media type are only valid
// on response-phase capture/intercept rules, never on routing rules.
struct ScopeSelector {
    std::optional<std::string> host;
    std::optional<std::uint16_t> port;
    std::optional<std::string> path_prefix;
    std::optional<std::string> method;
    std::optional<std::uint16_t> status;
    std::optional<std::string> media_type;
    bool operator==(const ScopeSelector&) const = default;
};

struct ScopeRule {
    std::string id;
    ScopePhase phase = ScopePhase::request;
    ScopeAction action = ScopeAction::include;
    ScopeSelector selector;
};

struct ScopeRuleSet {
    bool default_include = true;
    std::vector<ScopeRule> rules;
};

struct ScopeConfig {
    std::string project_id;
    std::uint64_t generation = 0;
    ScopeRuleSet route{true, {}};
    ScopeRuleSet capture{true, {}};
    ScopeRuleSet intercept{false, {}};
};

enum class ScopeConfigError {
    none,
    invalid_session,
    too_many_rules,
    duplicate_or_invalid_id,
    invalid_action_or_phase,
    invalid_route_rule,
    invalid_selector_phase,
    invalid_selector,
};

// The caller must supply the canonical authorized outer host and port, plus
// only fields actually observable at this phase. An opaque CONNECT exposes
// the outer CONNECT method but no readable inner path or method. Response
// status/media are absent before headers.
// Do not pass query strings, credentials, or headers into this API.
struct ScopeInput {
    std::string_view host;
    std::uint16_t port = 0;
    std::optional<std::string_view> path;
    std::optional<std::string_view> method;
    std::optional<std::uint16_t> status;
    std::optional<std::string_view> media_type;
};

enum ScopeField : std::uint32_t {
    scope_host = 1u << 0,
    scope_port = 1u << 1,
    scope_path = 1u << 2,
    scope_method = 1u << 3,
    scope_status = 1u << 4,
    scope_media_type = 1u << 5,
};

enum class ScopeDecisionSource {
    invalid_policy,
    wrong_session,
    exclude_rule,
    unavailable_exclusion,
    include_rule,
    include_no_match,
    deferred_inner,
    default_action,
};

struct ScopeDecision {
    bool include = false;
    ScopeDecisionSource source = ScopeDecisionSource::invalid_policy;
    std::string rule_id;
    // Bits for selectors that could not be evaluated. A response-phase rule
    // is pending during request preview and never changes that phase's result.
    std::uint32_t unavailable_fields = 0;
    bool pending_response_rules = false;
    bool pending_inner_rules = false;
};

struct ScopePreview {
    ScopeDecision route;
    ScopeDecision capture;
    ScopeDecision intercept;
};

// Immutable and cheaply copyable. Bad configuration and session mismatch
// fail closed. Scope only narrows AccessGate's authorized destinations; callers
// must run AccessGate first and dial only its returned numeric endpoint.
class ScopePolicy {
  public:
    explicit ScopePolicy(const ScopeConfig& config);

    [[nodiscard]] bool configured() const noexcept;
    [[nodiscard]] ScopeConfigError configuration_error() const noexcept;
    [[nodiscard]] bool matches_session(std::string_view project_id,
                                       std::uint64_t generation) const noexcept;
    [[nodiscard]] ScopeDecision evaluate(ScopeKind kind, ScopePhase phase,
                                         std::string_view project_id,
                                         std::uint64_t generation,
                                         const ScopeInput& input) const;
    // An inspected CONNECT exposes only its outer authority and CONNECT
    // method. Evaluate conclusive outer rules before dialing; path and inner
    // method rules remain pending until the decrypted request is authorized
    // and evaluated with evaluate(route, request, ...). Opaque CONNECT has no
    // inner evaluation and therefore fails closed on unavailable exclusions.
    [[nodiscard]] ScopeDecision evaluate_connect_outer(std::string_view project_id,
                                                       std::uint64_t generation,
                                                       std::string_view host,
                                                       std::uint16_t port,
                                                       bool inspected) const;
    [[nodiscard]] ScopePreview preview(ScopePhase phase, std::string_view project_id,
                                       std::uint64_t generation,
                                       const ScopeInput& input) const;

  private:
    struct Impl;
    std::shared_ptr<const Impl> impl_;
};

} // namespace mapp::proxy
