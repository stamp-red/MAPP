#include "mapp/proxy/rewrite.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <set>

namespace mapp::proxy {
namespace {
constexpr std::size_t max_rules = 16;
constexpr std::size_t max_input = 64 * 1024;
constexpr std::size_t max_replacements = 1024;
constexpr std::size_t max_encoded = 32768;

bool valid_utf8(std::string_view text) {
    for (std::size_t i = 0; i < text.size();) {
        const auto first = static_cast<unsigned char>(text[i]);
        if (first < 0x80) { ++i; continue; }
        const int count = first >= 0xf0 && first <= 0xf4 ? 4
                        : first >= 0xe0 && first <= 0xef ? 3
                        : first >= 0xc2 && first <= 0xdf ? 2 : 0;
        if (!count || i + count > text.size()) return false;
        std::uint32_t code = first & (count == 4 ? 7 : count == 3 ? 15 : 31);
        for (int j = 1; j < count; ++j) {
            const auto next = static_cast<unsigned char>(text[i + j]);
            if ((next & 0xc0) != 0x80) return false;
            code = (code << 6) | (next & 0x3f);
        }
        if ((count == 2 && code < 0x80) || (count == 3 && code < 0x800) ||
            (count == 4 && code < 0x10000) || code > 0x10ffff ||
            (code >= 0xd800 && code <= 0xdfff)) return false;
        i += count;
    }
    return true;
}

bool valid_id(std::string_view value) {
    if (value.empty() || value.size() > 64) return false;
    for (unsigned char c : value)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    return true;
}

std::string lower(std::string_view value) {
    std::string out(value);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
    });
    return out;
}

bool valid_header(std::string_view name) {
    if (name.empty() || name.size() > 128) return false;
    for (unsigned char c : name)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') ||
              std::string_view{"!#$%&'*+-.^_`|~"}.find(c) != std::string_view::npos))
            return false;
    const auto key = lower(name);
    if (key.starts_with("x-forwarded-") || key.starts_with("x-client-ip") ||
        key.starts_with("sec-websocket-")) return false;
    for (auto denied : {"host", "authorization", "proxy-authorization", "proxy-authenticate",
                        "cookie", "set-cookie", "content-length", "transfer-encoding", "trailer",
                        "connection", "proxy-connection", "keep-alive", "upgrade", "te", "expect",
                        "content-encoding", "content-range", "content-type", "location",
                        "www-authenticate", "forwarded", "via", "x-real-ip",
                        "true-client-ip", "cf-connecting-ip", "client-ip"})
        if (key == denied) return false;
    return !key.starts_with(':');
}

bool valid_header_text(std::string_view value, std::size_t limit = 256) {
    if (value.size() > limit) return false;
    for (unsigned char c : value)
        if (c != '\t' && (c < 0x20 || c > 0x7e)) return false;
    return true;
}

bool body_target(RewriteTarget target) {
    return target == RewriteTarget::request_body || target == RewriteTarget::response_body;
}
bool header_target(RewriteTarget target) {
    return target == RewriteTarget::request_header || target == RewriteTarget::response_header;
}
bool response_target(RewriteTarget target) {
    return target == RewriteTarget::response_header || target == RewriteTarget::response_body ||
           target == RewriteTarget::websocket_origin_text;
}
bool text_media(std::optional<std::string_view> media) {
    if (!media) return false;
    auto raw = media->substr(0, media->find(';'));
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t'))
        raw.remove_prefix(1);
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t'))
        raw.remove_suffix(1);
    const auto value = lower(raw);
    if (value == "text/event-stream") return false;
    return value.starts_with("text/") || value == "application/json" ||
           value == "application/xml" || value == "application/javascript" ||
           value == "application/x-www-form-urlencoded";
}

std::string hex(std::string_view bytes) {
    if (bytes.empty()) return "-";
    constexpr std::string_view digits = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (unsigned char c : bytes) { out.push_back(digits[c >> 4]); out.push_back(digits[c & 15]); }
    return out;
}
std::optional<std::string> unhex(std::string_view value) {
    if (value == "-") return std::string{};
    if (value.empty() || value.size() % 2 || value.size() > 8192) return std::nullopt;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    std::string out;
    out.reserve(value.size() / 2);
    for (std::size_t i = 0; i < value.size(); i += 2) {
        const auto a = nibble(value[i]), b = nibble(value[i + 1]);
        if (a < 0 || b < 0) return std::nullopt;
        out.push_back(static_cast<char>((a << 4) | b));
    }
    return out;
}
std::string optional_hex(const std::optional<std::string>& value) {
    return value ? hex(*value) : ".";
}
std::optional<std::optional<std::string>> optional_unhex(std::string_view value) {
    if (value == ".") return std::optional<std::string>{};
    auto parsed = unhex(value);
    if (!parsed) return std::nullopt;
    return std::optional<std::string>{std::move(*parsed)};
}
template <class Integer> std::optional<Integer> decimal(std::string_view value) {
    Integer number{};
    if (value.empty() || (value.size() > 1 && value.front() == '0')) return std::nullopt;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size()) return std::nullopt;
    return number;
}
std::vector<std::string_view> split(std::string_view text, char separator) {
    std::vector<std::string_view> out;
    while (true) {
        const auto pos = text.find(separator);
        out.push_back(text.substr(0, pos));
        if (pos == text.npos) break;
        text.remove_prefix(pos + 1);
    }
    return out;
}
} // namespace

struct RewritePolicy::Impl {
    RewriteConfig config;
    std::vector<ScopePolicy> scopes;
    bool valid = false;
};

RewritePolicy::RewritePolicy(const RewriteConfig& input) : impl_(std::make_shared<Impl>()) {
    auto state = std::make_shared<Impl>();
    state->config = input;
    if (input.project_id.size() != 32 ||
        !std::all_of(input.project_id.begin(), input.project_id.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        }) || input.generation == 0 || input.revision == 0 ||
        input.rules.size() > max_rules) { impl_ = std::move(state); return; }
    std::set<std::string> ids;
    for (const auto& rule : input.rules) {
        if (!valid_id(rule.id) || !ids.insert(rule.id).second ||
            static_cast<unsigned>(rule.target) > static_cast<unsigned>(RewriteTarget::websocket_origin_text) ||
            rule.needle.empty() || rule.needle == rule.replacement ||
            rule.needle.size() > 256 || rule.replacement.size() > 256 ||
            (header_target(rule.target) ? (!valid_header(rule.header) ||
                 !valid_header_text(rule.needle) || !valid_header_text(rule.replacement))
                 : (!rule.header.empty() || !valid_utf8(rule.needle) ||
                    !valid_utf8(rule.replacement))) ||
            ((rule.target == RewriteTarget::websocket_origin_text ||
              rule.target == RewriteTarget::websocket_client_text) &&
             (rule.selector.status || rule.selector.media_type))) {
            impl_ = std::move(state); return;
        }
        ScopeConfig scoped;
        scoped.project_id = input.project_id;
        scoped.generation = input.generation;
        scoped.capture.default_include = false;
        scoped.capture.rules.push_back({rule.id, response_target(rule.target)
                    ? ScopePhase::response : ScopePhase::request,
                    ScopeAction::include, rule.selector});
        ScopePolicy policy(scoped);
        if (!policy.configured()) { impl_ = std::move(state); return; }
        state->scopes.push_back(std::move(policy));
    }
    state->valid = true;
    impl_ = std::move(state);
}

bool RewritePolicy::configured() const noexcept { return impl_->valid; }
std::uint64_t RewritePolicy::revision() const noexcept { return impl_->config.revision; }
const std::vector<RewriteRule>& RewritePolicy::rules() const noexcept { return impl_->config.rules; }

bool RewritePolicy::selects(RewriteTarget target, std::string_view project_id,
                            std::uint64_t generation, const ScopeInput& input) const {
    if (!impl_->valid || project_id != impl_->config.project_id ||
        generation != impl_->config.generation) return false;
    if (body_target(target) && !text_media(input.media_type)) return false;
    for (std::size_t i = 0; i < impl_->config.rules.size(); ++i) {
        const auto& rule = impl_->config.rules[i];
        if (rule.enabled && rule.target == target &&
            impl_->scopes[i].evaluate(ScopeKind::capture,
                response_target(target) ? ScopePhase::response : ScopePhase::request,
                project_id, generation, input).include) return true;
    }
    return false;
}

RewriteResult RewritePolicy::apply(RewriteTarget target, std::string_view project_id,
                                    std::uint64_t generation, const ScopeInput& input,
                                    std::string_view header, std::string_view value) const {
    RewriteResult result;
    const auto fail = [&result](RewriteError error) {
        result.error = error;
        result.value.clear();
        result.changed_rules.clear();
        result.replacements = 0;
        return result;
    };
    if (!impl_->valid) return fail(RewriteError::invalid_config);
    if (project_id != impl_->config.project_id || generation != impl_->config.generation) {
        return fail(RewriteError::wrong_session);
    }
    result.value.assign(value);
    for (std::size_t i = 0; i < impl_->config.rules.size(); ++i) {
        const auto& rule = impl_->config.rules[i];
        if (!rule.enabled || rule.target != target ||
            (header_target(target) && lower(header) != lower(rule.header))) continue;
        const auto phase = response_target(target) ? ScopePhase::response : ScopePhase::request;
        const auto decision = impl_->scopes[i].evaluate(ScopeKind::capture, phase,
                                                        project_id, generation, input);
        if (!decision.include) continue;
        if (body_target(target) && !text_media(input.media_type)) continue;
        if (value.size() > max_input || result.value.size() > max_input) {
            return fail(RewriteError::too_large);
        }
        if (!header_target(target) && !valid_utf8(result.value)) {
            return fail(RewriteError::invalid_text);
        }
        std::string next;
        next.reserve(result.value.size());
        std::size_t start = 0, count = 0;
        while (true) {
            const auto found = result.value.find(rule.needle, start);
            if (found == std::string::npos) break;
            if (++result.replacements > max_replacements) {
                return fail(RewriteError::evaluation_limit);
            }
            next.append(result.value, start, found - start);
            next.append(rule.replacement);
            if (next.size() > max_input) {
                return fail(RewriteError::too_large);
            }
            start = found + rule.needle.size();
            ++count;
        }
        if (count) {
            next.append(result.value, start, std::string::npos);
            if (next.size() > max_input ||
                (header_target(target) && !valid_header_text(next, 4096))) {
                return fail(RewriteError::too_large);
            }
            result.value = std::move(next);
            result.changed_rules.push_back(rule.id);
        }
    }
    return result;
}

std::optional<std::string> encode_rewrite_rules(const std::vector<RewriteRule>& rules) {
    if (rules.size() > max_rules) return std::nullopt;
    std::string encoded = "MR1\n";
    for (const auto& rule : rules) {
        const auto optional_number = [](const auto& number) {
            return number ? std::to_string(*number) : std::string{"."};
        };
        const std::array<std::string, 12> fields{
            hex(rule.id), rule.enabled ? "1" : "0",
            std::to_string(static_cast<unsigned>(rule.target)), hex(rule.header),
            hex(rule.needle), hex(rule.replacement), optional_hex(rule.selector.host),
            optional_number(rule.selector.port), optional_hex(rule.selector.path_prefix),
            optional_hex(rule.selector.method), optional_number(rule.selector.status),
            optional_hex(rule.selector.media_type)};
        for (std::size_t i = 0; i < fields.size(); ++i) {
            if (i) encoded.push_back('\t');
            encoded += fields[i];
        }
        encoded.push_back('\n');
        if (encoded.size() > max_encoded) return std::nullopt;
    }
    return encoded;
}

std::optional<std::vector<RewriteRule>> decode_rewrite_rules(std::string_view encoded) {
    if (encoded.empty()) return std::vector<RewriteRule>{};
    const auto original = encoded;
    if (encoded.size() > max_encoded || !encoded.starts_with("MR1\n") ||
        encoded.back() != '\n') return std::nullopt;
    encoded.remove_prefix(4);
    std::vector<RewriteRule> rules;
    while (!encoded.empty()) {
        const auto end = encoded.find('\n');
        if (end == encoded.npos || rules.size() >= max_rules) return std::nullopt;
        const auto fields = split(encoded.substr(0, end), '\t');
        if (fields.size() != 12) return std::nullopt;
        RewriteRule rule;
        auto id = unhex(fields[0]), header = unhex(fields[3]),
             needle = unhex(fields[4]), replacement = unhex(fields[5]);
        auto host = optional_unhex(fields[6]), path = optional_unhex(fields[8]),
             method = optional_unhex(fields[9]), media = optional_unhex(fields[11]);
        auto target = decimal<unsigned>(fields[2]);
        if (!id || !header || !needle || !replacement || !host || !path || !method ||
            !media || !target || *target > static_cast<unsigned>(RewriteTarget::websocket_origin_text) ||
            (fields[1] != "0" && fields[1] != "1")) return std::nullopt;
        rule.id = std::move(*id); rule.enabled = fields[1] == "1";
        rule.target = static_cast<RewriteTarget>(*target); rule.header = std::move(*header);
        rule.needle = std::move(*needle); rule.replacement = std::move(*replacement);
        rule.selector.host = std::move(*host); rule.selector.path_prefix = std::move(*path);
        rule.selector.method = std::move(*method); rule.selector.media_type = std::move(*media);
        if (fields[7] != ".") {
            auto port = decimal<unsigned>(fields[7]);
            if (!port || *port == 0 || *port > 65535) return std::nullopt;
            rule.selector.port = static_cast<std::uint16_t>(*port);
        }
        if (fields[10] != ".") {
            auto status = decimal<unsigned>(fields[10]);
            if (!status || *status < 100 || *status > 599) return std::nullopt;
            rule.selector.status = static_cast<std::uint16_t>(*status);
        }
        rules.push_back(std::move(rule));
        encoded.remove_prefix(end + 1);
    }
    auto canonical = encode_rewrite_rules(rules);
    if (!canonical || *canonical != original) return std::nullopt;
    // The caller's project/generation are checked by RewritePolicy. This
    // function still rejects alternate wire encodings and partial records.
    return rules;
}
} // namespace mapp::proxy
