#include "mapp/proxy/access.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <optional>
#include <utility>

namespace mapp::proxy {
namespace {

[[nodiscard]] bool lower_hex(std::string_view value) {
    return std::all_of(value.begin(), value.end(),
                       [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

[[nodiscard]] bool valid_project_id(std::string_view value) {
    return value.size() == 32 && lower_hex(value);
}

[[nodiscard]] bool valid_token(std::string_view value) {
    return value.size() == 64 && lower_hex(value);
}

[[nodiscard]] bool ascii_equal_ignore_case(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        auto fold = [](unsigned char c) {
            return c >= 'A' && c <= 'Z' ? static_cast<unsigned char>(c - 'A' + 'a') : c;
        };
        if (fold(static_cast<unsigned char>(left[index])) !=
            fold(static_cast<unsigned char>(right[index]))) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool constant_time_token_equal(std::string_view candidate,
                                             std::string_view expected) {
    // The required length is public and fixed. Compare all 64 token bytes even
    // if the candidate has the wrong length; never stop at the first mismatch.
    std::size_t difference = candidate.size() ^ expected.size();
    for (std::size_t index = 0; index < 64; ++index) {
        const unsigned char actual =
            index < candidate.size() ? static_cast<unsigned char>(candidate[index]) : 0;
        const unsigned char wanted = static_cast<unsigned char>(expected[index]);
        difference |= static_cast<std::size_t>(actual ^ wanted);
    }
    return difference == 0;
}

// Browser Basic authentication carries the same fixed local token as Bearer.
// This changes only its wire representation, never the project or route grant.
[[nodiscard]] bool valid_credential(std::string_view field, std::string_view token) {
    if (field.size() >= 7 && ascii_equal_ignore_case(field.substr(0, 7), "Bearer "))
        return constant_time_token_equal(field.substr(7), token);
    // "mapp:" plus the 64-byte token is exactly 69 bytes (92 base64 characters,
    // no padding). Reject whitespace, alternate lengths and noncanonical input.
    if (field.size() != 98 || !ascii_equal_ignore_case(field.substr(0, 6), "Basic "))
        return false;
    const auto encoded = field.substr(6);
    for (const char c : encoded)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '+' || c == '/'))
            return false;
    std::array<unsigned char, 70> decoded{};
    if (EVP_DecodeBlock(decoded.data(),
                        reinterpret_cast<const unsigned char*>(encoded.data()), 92) != 69)
        return false;
    const std::string_view credentials(reinterpret_cast<const char*>(decoded.data()), 69);
    const bool matches = constant_time_token_equal(credentials.substr(5), token);
    return credentials.substr(0, 5) == "mapp:" && matches;
}

[[nodiscard]] bool canonical_ipv4(std::string_view address) {
    std::size_t begin = 0;
    for (unsigned int segment = 0; segment < 4; ++segment) {
        const std::size_t end = address.find('.', begin);
        if ((segment < 3 && end == std::string_view::npos) ||
            (segment == 3 && end != std::string_view::npos)) {
            return false;
        }
        const std::string_view part = address.substr(begin, end - begin);
        if (part.empty() || part.size() > 3 || (part.size() > 1 && part.front() == '0')) {
            return false;
        }
        unsigned int value = 0;
        for (char c : part) {
            if (c < '0' || c > '9') {
                return false;
            }
            value = value * 10 + static_cast<unsigned int>(c - '0');
        }
        if (value > 255) {
            return false;
        }
        begin = end + 1;
    }
    return true;
}

[[nodiscard]] std::optional<std::uint16_t> parse_port(std::string_view digits) {
    if (digits.empty() || digits.size() > 5 || (digits.size() > 1 && digits.front() == '0')) {
        return std::nullopt;
    }
    unsigned int port = 0;
    for (char c : digits) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        port = port * 10 + static_cast<unsigned int>(c - '0');
    }
    if (port == 0 || port > 65535) {
        return std::nullopt;
    }
    return static_cast<std::uint16_t>(port);
}

[[nodiscard]] std::optional<AllowedOrigin> parse_authority(std::string_view authority) {
    if (authority.empty()) {
        return std::nullopt;
    }
    std::string_view address;
    std::string_view port_text;
    bool explicit_port = false;
    if (authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos) {
            return std::nullopt;
        }
        address = authority.substr(1, close - 1);
        if (address != "::1") {
            return std::nullopt;
        }
        const std::string_view suffix = authority.substr(close + 1);
        if (!suffix.empty()) {
            if (suffix.front() != ':') {
                return std::nullopt;
            }
            explicit_port = true;
            port_text = suffix.substr(1);
        }
    } else {
        const std::size_t separator = authority.find(':');
        address = authority.substr(0, separator);
        if (!canonical_ipv4(address)) {
            return std::nullopt;
        }
        if (separator != std::string_view::npos) {
            explicit_port = true;
            port_text = authority.substr(separator + 1);
        }
    }
    const std::optional<std::uint16_t> port =
        explicit_port ? parse_port(port_text) : std::optional<std::uint16_t>{80};
    if (!port) {
        return std::nullopt;
    }
    return AllowedOrigin{std::string(address), *port};
}

struct ConnectAuthority {
    std::string_view host;
    std::uint16_t port;
};

[[nodiscard]] bool same_connect_authority(std::string_view left_host, std::uint16_t left_port,
                                          std::string_view right_host, std::uint16_t right_port) {
    return left_port == right_port && ascii_equal_ignore_case(left_host, right_host);
}

[[nodiscard]] bool valid_connect_host(std::string_view host) {
    if (host == "::1") {
        return true;
    }
    if (host.empty() || host.size() > 253) {
        return false;
    }
    std::size_t label_length = 0;
    bool label_end = false;
    for (unsigned char c : host) {
        if (c == '.') {
            if (!label_end) {
                return false;
            }
            label_length = 0;
            label_end = false;
            continue;
        }
        if (++label_length > 63) {
            return false;
        }
        const bool alphanumeric =
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (!alphanumeric && (c != '-' || label_length == 1)) {
            return false;
        }
        label_end = alphanumeric;
    }
    return label_end;
}

[[nodiscard]] bool numeric_like_host(std::string_view host) {
    return !host.empty() &&
           std::all_of(host.begin(), host.end(),
                       [](char c) { return (c >= '0' && c <= '9') || c == '.'; });
}

struct HttpAuthority {
    std::string host;
    std::uint16_t port;
    bool numeric;
};

[[nodiscard]] std::optional<HttpAuthority> parse_http_authority(std::string_view authority) {
    if (const auto numeric = parse_authority(authority))
        return HttpAuthority{numeric->address, numeric->port, true};
    if (authority.empty() || authority.front() == '[')
        return std::nullopt;
    const auto separator = authority.find(':');
    const auto host = authority.substr(0, separator);
    if (!valid_connect_host(host) || numeric_like_host(host))
        return std::nullopt;
    const auto port = separator == std::string_view::npos
                          ? std::optional<std::uint16_t>{80}
                          : parse_port(authority.substr(separator + 1));
    if (!port)
        return std::nullopt;
    return HttpAuthority{std::string(host), *port, false};
}

[[nodiscard]] std::optional<ConnectAuthority> parse_connect_authority(std::string_view authority) {
    std::string_view host;
    std::string_view port_text;
    if (authority.starts_with('[')) {
        const auto close = authority.find(']');
        if (close == std::string_view::npos || authority.substr(close + 1, 1) != ":") {
            return std::nullopt;
        }
        host = authority.substr(1, close - 1);
        if (host != "::1") {
            return std::nullopt;
        }
        port_text = authority.substr(close + 2);
    } else {
        const auto colon = authority.find(':');
        if (colon == std::string_view::npos) {
            return std::nullopt;
        }
        host = authority.substr(0, colon);
        port_text = authority.substr(colon + 1);
    }
    if (!valid_connect_host(host)) {
        return std::nullopt;
    }
    const auto port = parse_port(port_text);
    if (!port) {
        return std::nullopt;
    }
    return ConnectAuthority{host, *port};
}

[[nodiscard]] std::optional<ConnectAuthority> parse_inner_host(std::string_view header,
                                                               std::uint16_t outer_port) {
    if (const auto explicit_host = parse_connect_authority(header)) {
        return explicit_host;
    }
    if (outer_port != 443 || header.empty()) {
        return std::nullopt;
    }
    if (header.front() == '[' && header.back() == ']' &&
        header.substr(1, header.size() - 2) == "::1") {
        return ConnectAuthority{header.substr(1, header.size() - 2), 443};
    }
    if (header.find(':') != std::string_view::npos || !valid_connect_host(header)) {
        return std::nullopt;
    }
    return ConnectAuthority{header, 443};
}

[[nodiscard]] bool valid_origin_form(std::string_view target) {
    if (target.empty() || target.size() > 8192 || target.front() != '/' ||
        target.starts_with("//")) {
        return false;
    }
    for (unsigned char c : target) {
        if (c <= 0x20 || c == 0x7f || c == '\\' || c == '#') {
            return false;
        }
    }
    return true;
}

struct ParsedTarget {
    HttpAuthority authority;
    std::string origin_target;
};

[[nodiscard]] std::optional<ParsedTarget> parse_absolute_http(std::string_view target) {
    constexpr std::string_view prefix = "http://";
    if (target.size() < prefix.size() ||
        !ascii_equal_ignore_case(target.substr(0, prefix.size()), prefix)) {
        return std::nullopt;
    }
    for (unsigned char c : target) {
        if (c <= 0x20 || c == 0x7f || c == '\\' || c == '#') {
            return std::nullopt;
        }
    }
    const std::string_view remainder = target.substr(prefix.size());
    const std::size_t separator = remainder.find_first_of("/?");
    const std::string_view authority = remainder.substr(0, separator);
    const auto parsed_authority = parse_http_authority(authority);
    if (!parsed_authority) {
        return std::nullopt;
    }
    std::string origin_form = "/";
    if (separator != std::string_view::npos) {
        const std::string_view path = remainder.substr(separator);
        if (path.front() == '/') {
            origin_form = std::string(path);
        } else {
            origin_form.append(path);
        }
    }
    return ParsedTarget{*parsed_authority, std::move(origin_form)};
}

[[nodiscard]] bool same_origin(const AllowedOrigin& left, const AllowedOrigin& right) {
    return left.address == right.address && left.port == right.port;
}

[[nodiscard]] bool loopback_origin(const AllowedOrigin& origin) {
    return (origin.address == "127.0.0.1" || origin.address == "::1") && origin.port != 0;
}

[[nodiscard]] bool valid_tls_rule(std::string_view host, std::uint16_t port,
                                  const AllowedOrigin& origin) {
    return valid_connect_host(host) && port != 0 && port == origin.port &&
           loopback_origin(origin) &&
           (!(canonical_ipv4(host) || host == "::1") || host == origin.address);
}

[[nodiscard]] bool valid_http_host_rule(const HttpHostRule& rule) {
    return valid_connect_host(rule.host) && !numeric_like_host(rule.host) &&
           rule.host != "::1" && rule.port != 0 && rule.port == rule.origin.port &&
           loopback_origin(rule.origin);
}

} // namespace

struct AccessGate::Impl {
    std::string project_id;
    std::uint64_t generation = 0;
    std::string token;
    std::vector<AllowedOrigin> origins;
    std::vector<HttpHostRule> http_hosts;
    std::vector<TlsPassthroughRule> tls_passthrough;
    std::vector<TlsInspectionRule> tls_inspection;
    bool valid = false;

    ~Impl() {
        // Keep the immutable gate copy-safe while wiping its single owned copy.
        volatile char* bytes = token.data();
        for (std::size_t index = 0; index < token.size(); ++index) {
            bytes[index] = 0;
        }
    }
};

AccessGate::AccessGate(const AccessConfig& config) {
    auto impl = std::make_shared<Impl>();
    impl->project_id = config.project_id;
    impl->generation = config.generation;
    impl->token = config.bearer_token;
    impl->origins = config.origins;
    impl->http_hosts = config.http_hosts;
    impl->tls_passthrough = config.tls_passthrough;
    impl->tls_inspection = config.tls_inspection;
    impl->valid = valid_project_id(impl->project_id) && impl->generation != 0 &&
                  valid_token(impl->token) &&
                  (!impl->origins.empty() || !impl->tls_passthrough.empty() ||
                   !impl->tls_inspection.empty()) &&
                  impl->origins.size() <= 64 && impl->http_hosts.size() <= 64 &&
                  impl->tls_passthrough.size() <= 64 &&
                  impl->tls_inspection.size() <= 64;
    if (impl->valid) {
        for (std::size_t index = 0; index < impl->origins.size(); ++index) {
            if (!loopback_origin(impl->origins[index])) {
                impl->valid = false;
                break;
            }
            for (std::size_t prior = 0; prior < index; ++prior) {
                if (same_origin(impl->origins[index], impl->origins[prior])) {
                    impl->valid = false;
                    break;
                }
            }
        }
        for (std::size_t index = 0; index < impl->http_hosts.size(); ++index) {
            const auto& rule = impl->http_hosts[index];
            if (!valid_http_host_rule(rule) ||
                std::none_of(impl->origins.begin(), impl->origins.end(),
                             [&](const AllowedOrigin& origin) {
                                 return same_origin(origin, rule.origin);
                             })) {
                impl->valid = false;
                break;
            }
            for (std::size_t prior = 0; prior < index; ++prior) {
                const auto& earlier = impl->http_hosts[prior];
                if (same_connect_authority(rule.host, rule.port, earlier.host, earlier.port)) {
                    impl->valid = false;
                    break;
                }
            }
        }
        for (std::size_t index = 0; index < impl->tls_passthrough.size(); ++index) {
            const auto& rule = impl->tls_passthrough[index];
            if (!valid_tls_rule(rule.host, rule.port, rule.origin)) {
                impl->valid = false;
                break;
            }
            for (std::size_t prior = 0; prior < index; ++prior) {
                const auto& earlier = impl->tls_passthrough[prior];
                if (same_connect_authority(rule.host, rule.port, earlier.host, earlier.port)) {
                    impl->valid = false;
                    break;
                }
            }
            if (!impl->valid) {
                break;
            }
        }
        for (std::size_t index = 0; index < impl->tls_inspection.size(); ++index) {
            const auto& rule = impl->tls_inspection[index];
            if (!valid_tls_rule(rule.host, rule.port, rule.origin)) {
                impl->valid = false;
                break;
            }
            for (std::size_t prior = 0; prior < index; ++prior) {
                const auto& earlier = impl->tls_inspection[prior];
                if (same_connect_authority(rule.host, rule.port, earlier.host, earlier.port)) {
                    impl->valid = false;
                    break;
                }
            }
            for (const auto& opaque : impl->tls_passthrough) {
                if (same_connect_authority(rule.host, rule.port, opaque.host, opaque.port)) {
                    impl->valid = false;
                    break;
                }
            }
            if (!impl->valid) {
                break;
            }
        }
    }
    impl_ = std::move(impl);
}

bool AccessGate::configured() const noexcept {
    return impl_ && impl_->valid;
}

Authorization
AccessGate::authorize_http(std::string_view project_id, std::uint64_t generation,
                           std::span<const std::string_view> proxy_authorization_values,
                           std::string_view absolute_target, std::string_view host_header) const {
    if (!configured()) {
        return {AccessError::not_configured, {}, {}};
    }
    if (project_id != impl_->project_id || generation != impl_->generation) {
        return {AccessError::wrong_session, {}, {}};
    }
    if (proxy_authorization_values.size() != 1) {
        return {AccessError::missing_or_duplicate_credential, {}, {}};
    }
    const std::string_view field = proxy_authorization_values.front();
    if (!valid_credential(field, impl_->token)) {
        return {AccessError::invalid_credential, {}, {}};
    }
    const std::optional<ParsedTarget> target = parse_absolute_http(absolute_target);
    if (!target) {
        return {AccessError::malformed_target, {}, {}};
    }
    const auto host = parse_http_authority(host_header);
    if (!host || !same_connect_authority(host->host, host->port, target->authority.host,
                                         target->authority.port)) {
        return {AccessError::authority_mismatch, {}, {}};
    }
    if (target->authority.numeric) {
        const auto match = std::find_if(
            impl_->origins.begin(), impl_->origins.end(), [&](const AllowedOrigin& origin) {
                return origin.address == target->authority.host &&
                       origin.port == target->authority.port;
            });
        if (match == impl_->origins.end())
            return {AccessError::destination_denied, {}, {}};
        return {AccessError::none, target->origin_target, *match, ConnectMode::none, {},
                target->authority.host};
    }
    const auto match = std::find_if(impl_->http_hosts.begin(), impl_->http_hosts.end(),
                                    [&](const HttpHostRule& rule) {
                                        return same_connect_authority(
                                            rule.host, rule.port, target->authority.host,
                                            target->authority.port);
                                    });
    if (match == impl_->http_hosts.end())
        return {AccessError::destination_denied, {}, {}};
    return {AccessError::none, target->origin_target, match->origin, ConnectMode::none, {},
            match->host};
}

Authorization
AccessGate::authorize_connect(std::string_view project_id, std::uint64_t generation,
                              std::span<const std::string_view> proxy_authorization_values,
                              std::string_view connect_authority,
                              std::string_view host_header) const {
    if (!configured()) {
        return {AccessError::not_configured, {}, {}};
    }
    if (project_id != impl_->project_id || generation != impl_->generation) {
        return {AccessError::wrong_session, {}, {}};
    }
    if (proxy_authorization_values.size() != 1) {
        return {AccessError::missing_or_duplicate_credential, {}, {}};
    }
    const std::string_view field = proxy_authorization_values.front();
    if (!valid_credential(field, impl_->token)) {
        return {AccessError::invalid_credential, {}, {}};
    }
    const auto target = parse_connect_authority(connect_authority);
    if (!target) {
        return {AccessError::malformed_target, {}, {}};
    }
    const auto host = parse_connect_authority(host_header);
    if (!host || host->port != target->port || !ascii_equal_ignore_case(host->host, target->host)) {
        return {AccessError::authority_mismatch, {}, {}};
    }
    const auto opaque = std::find_if(impl_->tls_passthrough.begin(), impl_->tls_passthrough.end(),
                                     [&](const TlsPassthroughRule& rule) {
                                         return same_connect_authority(rule.host, rule.port,
                                                                       target->host, target->port);
                                     });
    if (opaque != impl_->tls_passthrough.end()) {
        return {AccessError::none, {}, opaque->origin, ConnectMode::passthrough, opaque->host,
                opaque->host};
    }
    const auto inspect = std::find_if(impl_->tls_inspection.begin(), impl_->tls_inspection.end(),
                                      [&](const TlsInspectionRule& rule) {
                                          return same_connect_authority(rule.host, rule.port,
                                                                        target->host, target->port);
                                      });
    if (inspect == impl_->tls_inspection.end()) {
        return {AccessError::destination_denied, {}, {}};
    }
    Authorization authorized{
        AccessError::none, {}, inspect->origin, ConnectMode::inspect, inspect->host,
        inspect->host};
    authorized.inspection_grant_ = impl_;
    authorized.inspection_rule_index_ =
        static_cast<std::size_t>(std::distance(impl_->tls_inspection.begin(), inspect));
    return authorized;
}

Authorization AccessGate::authorize_inspected_http(
    const Authorization& outer, std::span<const std::string_view> inner_proxy_authorization_values,
    std::string_view origin_form_target, std::string_view host_header) const {
    if (!configured()) {
        return {AccessError::not_configured, {}, {}};
    }
    if (!outer || outer.connect_mode != ConnectMode::inspect ||
        outer.inspection_grant_.get() != impl_.get() ||
        outer.inspection_rule_index_ >= impl_->tls_inspection.size()) {
        return {AccessError::destination_denied, {}, {}};
    }
    // The outer CONNECT credential is the only proxy credential in an inspected flow.
    // Never forward a nested proxy credential to the origin.
    if (!inner_proxy_authorization_values.empty()) {
        return {AccessError::invalid_credential, {}, {}};
    }
    if (!valid_origin_form(origin_form_target)) {
        return {AccessError::malformed_target, {}, {}};
    }
    const auto& rule = impl_->tls_inspection[outer.inspection_rule_index_];
    if (rule.host != outer.tls_hostname || !same_origin(rule.origin, outer.origin)) {
        return {AccessError::destination_denied, {}, {}};
    }
    const auto host = parse_inner_host(host_header, rule.port);
    if (!host || !same_connect_authority(host->host, host->port, rule.host, rule.port)) {
        return {AccessError::authority_mismatch, {}, {}};
    }
    return {AccessError::none, std::string(origin_form_target), rule.origin, ConnectMode::inspect,
            rule.host, rule.host};
}

} // namespace mapp::proxy
