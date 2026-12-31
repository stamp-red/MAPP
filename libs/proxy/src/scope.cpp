#include "mapp/proxy/scope.hpp"

#include <array>
#include <cstddef>
#include <set>
#include <utility>

namespace mapp::proxy {
namespace {

constexpr std::size_t max_rules = 64;
constexpr std::size_t max_id_length = 64;
constexpr std::size_t max_host_length = 253;
constexpr std::size_t max_path_length = 1024;
constexpr std::size_t max_method_length = 32;
constexpr std::size_t max_media_length = 127;

[[nodiscard]] bool ascii_lower_hex(char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
}

[[nodiscard]] bool ascii_digit(char ch) { return ch >= '0' && ch <= '9'; }

[[nodiscard]] bool ascii_alpha(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

[[nodiscard]] bool ascii_hex(char ch) {
    return ascii_digit(ch) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

[[nodiscard]] char ascii_lower(char ch) {
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

[[nodiscard]] bool ascii_equal_ignore_case(std::string_view lhs, std::string_view rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (std::size_t index = 0; index < lhs.size(); ++index) {
        if (ascii_lower(lhs[index]) != ascii_lower(rhs[index])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool valid_project_id(std::string_view id) {
    if (id.size() != 32) {
        return false;
    }
    for (const char ch : id) {
        if (!ascii_lower_hex(ch)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool valid_rule_id(std::string_view id) {
    if (id.empty() || id.size() > max_id_length) {
        return false;
    }
    for (const char ch : id) {
        if (!ascii_alpha(ch) && !ascii_digit(ch) && ch != '-' && ch != '_' && ch != '.') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool valid_ipv6(std::string_view host) {
    if (host.find(":::") != std::string_view::npos) {
        return false;
    }
    if ((host.front() == ':' && (host.size() < 2 || host[1] != ':')) ||
        (host.back() == ':' && (host.size() < 2 || host[host.size() - 2] != ':'))) {
        return false;
    }
    const auto compressed = host.find("::");
    if (compressed != std::string_view::npos &&
        host.find("::", compressed + 2) != std::string_view::npos) {
        return false;
    }
    if (compressed == std::string_view::npos &&
        (host.front() == ':' || host.back() == ':')) {
        return false;
    }
    std::size_t groups = 0;
    for (std::size_t start = 0; start < host.size();) {
        const auto end = host.find(':', start);
        const std::string_view group = host.substr(start, end - start);
        if (!group.empty()) {
            if (group.size() > 4) {
                return false;
            }
            for (const char ch : group) {
                if (!ascii_hex(ch)) {
                    return false;
                }
            }
            ++groups;
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return compressed == std::string_view::npos ? groups == 8 : groups < 8;
}

[[nodiscard]] bool valid_host(std::string_view host) {
    if (host.empty() || host.size() > max_host_length) {
        return false;
    }
    if (host.find(':') != std::string_view::npos) {
        return valid_ipv6(host);
    }
    if (host.front() == '.' || host.back() == '.') {
        return false;
    }
    std::size_t label_size = 0;
    for (std::size_t index = 0; index < host.size(); ++index) {
        const char ch = host[index];
        if (ch == '.') {
            if (label_size == 0 || label_size > 63 || host[index - 1] == '-') {
                return false;
            }
            label_size = 0;
        } else if (ascii_alpha(ch) || ascii_digit(ch) || ch == '-') {
            if (label_size == 0 && ch == '-') {
                return false;
            }
            ++label_size;
        } else {
            return false;
        }
    }
    return label_size != 0 && label_size <= 63 && host.back() != '-';
}

[[nodiscard]] bool valid_path(std::string_view path) {
    if (path.empty() || path.size() > max_path_length || path.front() != '/') {
        return false;
    }
    for (const char ch : path) {
        if (ch < '!' || ch > '~' || ch == '?' || ch == '#' || ch == '\\' || ch == '%' ||
            ch == '*') {
            return false;
        }
    }
    if (path.find("//") != std::string_view::npos) {
        return false;
    }
    for (std::size_t start = 1; start < path.size();) {
        const auto end = path.find('/', start);
        const auto segment = path.substr(start, end - start);
        if (segment == "." || segment == "..") {
            return false;
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return true;
}

[[nodiscard]] bool valid_method(std::string_view method) {
    if (method.empty() || method.size() > max_method_length) {
        return false;
    }
    for (const char ch : method) {
        if ((ch >= 'A' && ch <= 'Z') || ascii_digit(ch)) {
            continue;
        }
        switch (ch) {
        case '!':
        case '#':
        case '$':
        case '&':
        case '\'':
        case '+':
        case '-':
        case '.':
        case '^':
        case '_':
        case '`':
        case '|':
        case '~':
            continue;
        default:
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool valid_media_token(std::string_view token) {
    if (token.empty()) {
        return false;
    }
    for (const char ch : token) {
        if (ascii_alpha(ch) || ascii_digit(ch)) {
            continue;
        }
        switch (ch) {
        case '!':
        case '#':
        case '$':
        case '&':
        case '^':
        case '_':
        case '.':
        case '+':
        case '-':
            continue;
        default:
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool valid_media(std::string_view media) {
    if (media.empty() || media.size() > max_media_length) {
        return false;
    }
    const auto slash = media.find('/');
    return slash != std::string_view::npos &&
           media.find('/', slash + 1) == std::string_view::npos &&
           valid_media_token(media.substr(0, slash)) &&
           valid_media_token(media.substr(slash + 1));
}

[[nodiscard]] std::optional<std::string_view> parsed_media(std::string_view header) {
    header = header.substr(0, header.find(';'));
    while (!header.empty() && (header.front() == ' ' || header.front() == '\t')) {
        header.remove_prefix(1);
    }
    while (!header.empty() && (header.back() == ' ' || header.back() == '\t')) {
        header.remove_suffix(1);
    }
    if (!valid_media(header)) {
        return std::nullopt;
    }
    return header;
}

[[nodiscard]] bool path_prefix_matches(std::string_view prefix, std::string_view path) {
    if (prefix == "/") {
        return true;
    }
    if (!path.starts_with(prefix)) {
        return false;
    }
    return path.size() == prefix.size() || prefix.back() == '/' || path[prefix.size()] == '/';
}

[[nodiscard]] ScopeConfigError validate_rule(ScopeKind kind, const ScopeRule& rule) {
    if (rule.phase != ScopePhase::request && rule.phase != ScopePhase::response) {
        return ScopeConfigError::invalid_action_or_phase;
    }
    if (rule.action != ScopeAction::include && rule.action != ScopeAction::exclude) {
        return ScopeConfigError::invalid_action_or_phase;
    }
    if (kind == ScopeKind::route &&
        (rule.phase != ScopePhase::request || rule.selector.status || rule.selector.media_type)) {
        return ScopeConfigError::invalid_route_rule;
    }
    if (kind == ScopeKind::route && rule.selector.path_prefix &&
        rule.selector.method && *rule.selector.method == "CONNECT") {
        return ScopeConfigError::invalid_route_rule;
    }
    if (rule.phase == ScopePhase::request &&
        (rule.selector.status || rule.selector.media_type)) {
        return ScopeConfigError::invalid_selector_phase;
    }
    const auto& selector = rule.selector;
    if ((selector.host && !valid_host(*selector.host)) ||
        (selector.port && *selector.port == 0) ||
        (selector.path_prefix && !valid_path(*selector.path_prefix)) ||
        (selector.method && !valid_method(*selector.method)) ||
        (selector.status && (*selector.status < 100 || *selector.status > 599)) ||
        (selector.media_type && !valid_media(*selector.media_type))) {
        return ScopeConfigError::invalid_selector;
    }
    return ScopeConfigError::none;
}

enum class Match { no, yes, potential };

struct RuleMatch {
    Match match = Match::yes;
    std::uint32_t unavailable_fields = 0;
};

[[nodiscard]] RuleMatch match_rule(const ScopeSelector& selector, const ScopeInput& input,
                                   bool before_response = false) {
    RuleMatch result;
    bool mismatch = false;
    if (selector.host) {
        if (!valid_host(input.host)) {
            result.unavailable_fields |= scope_host;
        } else if (!ascii_equal_ignore_case(*selector.host, input.host)) {
            mismatch = true;
        }
    }
    if (selector.port) {
        if (input.port == 0) {
            result.unavailable_fields |= scope_port;
        } else if (*selector.port != input.port) {
            mismatch = true;
        }
    }
    if (selector.path_prefix) {
        if (!input.path || !valid_path(*input.path)) {
            result.unavailable_fields |= scope_path;
        } else if (!path_prefix_matches(*selector.path_prefix, *input.path)) {
            mismatch = true;
        }
    }
    if (selector.method) {
        if (!input.method || !valid_method(*input.method)) {
            result.unavailable_fields |= scope_method;
        } else if (*selector.method != *input.method) {
            mismatch = true;
        }
    }
    if (selector.status) {
        if (before_response || !input.status || *input.status < 100 || *input.status > 599) {
            result.unavailable_fields |= scope_status;
        } else if (*selector.status != *input.status) {
            mismatch = true;
        }
    }
    if (selector.media_type) {
        const auto media = !before_response && input.media_type
                               ? parsed_media(*input.media_type)
                               : std::nullopt;
        if (before_response || !media) {
            result.unavailable_fields |= scope_media_type;
        } else if (!ascii_equal_ignore_case(*selector.media_type, *media)) {
            mismatch = true;
        }
    }
    if (mismatch) {
        result.match = Match::no;
        result.unavailable_fields = 0;
    } else if (result.unavailable_fields != 0) {
        result.match = Match::potential;
    }
    return result;
}

[[nodiscard]] ScopeDecision evaluate_set(const ScopeRuleSet& set, ScopePhase phase,
                                         const ScopeInput& input) {
    ScopeDecision decision;
    if (phase == ScopePhase::request) {
        for (const auto& rule : set.rules) {
            if (rule.phase == ScopePhase::response) {
                const auto match = match_rule(rule.selector, input, true);
                if (match.match == Match::no) {
                    continue;
                }
                decision.pending_response_rules = true;
                decision.unavailable_fields |= match.unavailable_fields;
            }
        }
    }
    const ScopeRule* exact_exclude = nullptr;
    const ScopeRule* potential_exclude = nullptr;
    const ScopeRule* exact_include = nullptr;
    bool has_include = false;
    for (const auto& rule : set.rules) {
        if (rule.phase != phase) {
            continue;
        }
        has_include |= rule.action == ScopeAction::include;
        const RuleMatch match = match_rule(rule.selector, input);
        if (match.match == Match::no) {
            continue;
        }
        decision.unavailable_fields |= match.unavailable_fields;
        if (rule.action == ScopeAction::exclude) {
            if (match.match == Match::yes && exact_exclude == nullptr) {
                exact_exclude = &rule;
            } else if (match.match == Match::potential && potential_exclude == nullptr) {
                potential_exclude = &rule;
            }
        } else if (match.match == Match::yes && exact_include == nullptr) {
            exact_include = &rule;
        }
    }
    if (exact_exclude != nullptr) {
        decision.source = ScopeDecisionSource::exclude_rule;
        decision.rule_id = exact_exclude->id;
    } else if (potential_exclude != nullptr) {
        decision.source = ScopeDecisionSource::unavailable_exclusion;
        decision.rule_id = potential_exclude->id;
    } else if (exact_include != nullptr) {
        decision.include = true;
        decision.source = ScopeDecisionSource::include_rule;
        decision.rule_id = exact_include->id;
    } else if (has_include) {
        decision.source = ScopeDecisionSource::include_no_match;
    } else {
        decision.include = set.default_include;
        decision.source = ScopeDecisionSource::default_action;
    }
    return decision;
}

} // namespace

struct ScopePolicy::Impl {
    ScopeConfigError error = ScopeConfigError::none;
    std::string project_id;
    std::uint64_t generation = 0;
    std::array<ScopeRuleSet, 3> sets;
};

ScopePolicy::ScopePolicy(const ScopeConfig& config) {
    auto impl = std::make_shared<Impl>();
    if (!valid_project_id(config.project_id) || config.generation == 0) {
        impl->error = ScopeConfigError::invalid_session;
    } else if (config.route.rules.size() > max_rules ||
               config.capture.rules.size() > max_rules ||
               config.intercept.rules.size() > max_rules ||
               config.route.rules.size() + config.capture.rules.size() +
                       config.intercept.rules.size() >
                   max_rules) {
        impl->error = ScopeConfigError::too_many_rules;
    } else {
        std::set<std::string> ids;
        const std::array<const ScopeRuleSet*, 3> sets = {&config.route, &config.capture,
                                                        &config.intercept};
        for (std::size_t index = 0; index < sets.size() &&
                                    impl->error == ScopeConfigError::none;
             ++index) {
            const ScopeKind kind = static_cast<ScopeKind>(index);
            for (const auto& rule : sets[index]->rules) {
                if (!valid_rule_id(rule.id) || !ids.insert(rule.id).second) {
                    impl->error = ScopeConfigError::duplicate_or_invalid_id;
                    break;
                }
                impl->error = validate_rule(kind, rule);
                if (impl->error != ScopeConfigError::none) {
                    break;
                }
            }
        }
        if (impl->error == ScopeConfigError::none) {
            impl->project_id = config.project_id;
            impl->generation = config.generation;
            impl->sets = {config.route, config.capture, config.intercept};
        }
    }
    impl_ = std::move(impl);
}

bool ScopePolicy::configured() const noexcept {
    return impl_ && impl_->error == ScopeConfigError::none;
}

ScopeConfigError ScopePolicy::configuration_error() const noexcept {
    return impl_ ? impl_->error : ScopeConfigError::invalid_session;
}

bool ScopePolicy::matches_session(std::string_view project_id,
                                  std::uint64_t generation) const noexcept {
    return configured() && impl_->project_id == project_id && impl_->generation == generation;
}

ScopeDecision ScopePolicy::evaluate(ScopeKind kind, ScopePhase phase,
                                     std::string_view project_id,
                                     std::uint64_t generation,
                                     const ScopeInput& input) const {
    if (!configured() || (phase != ScopePhase::request && phase != ScopePhase::response)) {
        return {};
    }
    if (!matches_session(project_id, generation)) {
        ScopeDecision decision;
        decision.source = ScopeDecisionSource::wrong_session;
        return decision;
    }
    const std::size_t index = static_cast<std::size_t>(kind);
    if (index >= impl_->sets.size() ||
        (kind == ScopeKind::route && phase == ScopePhase::response)) {
        return {};
    }
    ScopeDecision decision = evaluate_set(impl_->sets[index], phase, input);
    if (!valid_host(input.host)) {
        decision.include = false;
        decision.source = ScopeDecisionSource::unavailable_exclusion;
        decision.unavailable_fields |= scope_host;
        decision.rule_id.clear();
    }
    if (input.port == 0) {
        decision.include = false;
        decision.source = ScopeDecisionSource::unavailable_exclusion;
        decision.unavailable_fields |= scope_port;
        decision.rule_id.clear();
    }
    return decision;
}

ScopeDecision ScopePolicy::evaluate_connect_outer(std::string_view project_id,
                                                   std::uint64_t generation,
                                                   std::string_view host,
                                                   std::uint16_t port,
                                                   bool inspected) const {
    const ScopeInput outer{host, port, std::nullopt, std::string_view{"CONNECT"},
                           std::nullopt, std::nullopt};
    if (!inspected) {
        return evaluate(ScopeKind::route, ScopePhase::request, project_id, generation, outer);
    }
    if (!configured()) {
        return {};
    }
    if (!matches_session(project_id, generation)) {
        ScopeDecision decision;
        decision.source = ScopeDecisionSource::wrong_session;
        return decision;
    }
    if (!valid_host(host) || port == 0) {
        ScopeDecision decision;
        decision.source = ScopeDecisionSource::unavailable_exclusion;
        decision.unavailable_fields = (valid_host(host) ? 0u : scope_host) |
                                      (port == 0 ? scope_port : 0u);
        return decision;
    }
    ScopeDecision decision;
    const auto& set = impl_->sets[static_cast<std::size_t>(ScopeKind::route)];
    const ScopeRule* exact_exclude = nullptr;
    const ScopeRule* exact_include = nullptr;
    const ScopeRule* deferred_include = nullptr;
    bool has_include = false;
    for (const auto& rule : set.rules) {
        has_include |= rule.action == ScopeAction::include;
        ScopeSelector visible = rule.selector;
        std::uint32_t pending = 0;
        if (visible.path_prefix) {
            visible.path_prefix.reset();
            pending |= scope_path;
        }
        if (visible.method && *visible.method != "CONNECT") {
            visible.method.reset();
            pending |= scope_method;
        }
        const auto match = match_rule(visible, outer);
        if (match.match == Match::no) {
            continue;
        }
        if (pending != 0) {
            decision.pending_inner_rules = true;
            decision.unavailable_fields |= pending;
            if (rule.action == ScopeAction::include && deferred_include == nullptr) {
                deferred_include = &rule;
            }
        } else if (rule.action == ScopeAction::exclude && exact_exclude == nullptr) {
            exact_exclude = &rule;
        } else if (rule.action == ScopeAction::include && exact_include == nullptr) {
            exact_include = &rule;
        }
    }
    if (exact_exclude != nullptr) {
        decision.source = ScopeDecisionSource::exclude_rule;
        decision.rule_id = exact_exclude->id;
    } else if (exact_include != nullptr) {
        decision.include = true;
        decision.source = ScopeDecisionSource::include_rule;
        decision.rule_id = exact_include->id;
    } else if (deferred_include != nullptr) {
        decision.include = true;
        decision.source = ScopeDecisionSource::deferred_inner;
        decision.rule_id = deferred_include->id;
    } else if (has_include) {
        decision.source = ScopeDecisionSource::include_no_match;
    } else {
        decision.include = set.default_include;
        decision.source = ScopeDecisionSource::default_action;
    }
    return decision;
}

ScopePreview ScopePolicy::preview(ScopePhase phase, std::string_view project_id,
                                  std::uint64_t generation, const ScopeInput& input) const {
    return {evaluate(ScopeKind::route, phase, project_id, generation, input),
            evaluate(ScopeKind::capture, phase, project_id, generation, input),
            evaluate(ScopeKind::intercept, phase, project_id, generation, input)};
}

} // namespace mapp::proxy
