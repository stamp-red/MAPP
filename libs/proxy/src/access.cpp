#include "mapp/proxy/access.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <utility>

namespace mapp::proxy {
namespace {

[[nodiscard]] bool lower_hex(std::string_view value) {
    return std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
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
        const unsigned char actual = index < candidate.size()
                                         ? static_cast<unsigned char>(candidate[index])
                                         : 0;
        const unsigned char wanted = static_cast<unsigned char>(expected[index]);
        difference |= static_cast<std::size_t>(actual ^ wanted);
    }
    return difference == 0;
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
    if (digits.empty() || digits.size() > 5 ||
        (digits.size() > 1 && digits.front() == '0')) {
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
    const std::optional<std::uint16_t> port = explicit_port
                                                  ? parse_port(port_text)
                                                  : std::optional<std::uint16_t>{80};
    if (!port) {
        return std::nullopt;
    }
    return AllowedOrigin{std::string(address), *port};
}

struct ConnectAuthority {
    std::string_view host;
    std::uint16_t port;
};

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
        const bool alphanumeric = (c >= 'A' && c <= 'Z') ||
                                  (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (!alphanumeric && (c != '-' || label_length == 1)) {
            return false;
        }
        label_end = alphanumeric;
    }
    return label_end;
}

[[nodiscard]] std::optional<ConnectAuthority> parse_connect_authority(
    std::string_view authority) {
    std::string_view host;
    std::string_view port_text;
    if (authority.starts_with('[')) {
        const auto close = authority.find(']');
        if (close == std::string_view::npos ||
            authority.substr(close + 1, 1) != ":") {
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

struct ParsedTarget {
    AllowedOrigin origin;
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
    const std::optional<AllowedOrigin> origin = parse_authority(authority);
    if (!origin) {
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
    return ParsedTarget{*origin, std::move(origin_form)};
}

[[nodiscard]] bool same_origin(const AllowedOrigin& left, const AllowedOrigin& right) {
    return left.address == right.address && left.port == right.port;
}

[[nodiscard]] bool loopback_origin(const AllowedOrigin& origin) {
    return (origin.address == "127.0.0.1" || origin.address == "::1") &&
           origin.port != 0;
}

} // namespace

struct AccessGate::Impl {
    std::string project_id;
    std::uint64_t generation = 0;
    std::string token;
    std::vector<AllowedOrigin> origins;
    std::vector<TlsPassthroughRule> tls_passthrough;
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
    impl->tls_passthrough = config.tls_passthrough;
    impl->valid = valid_project_id(impl->project_id) && impl->generation != 0 &&
                  valid_token(impl->token) &&
                  (!impl->origins.empty() || !impl->tls_passthrough.empty()) &&
                  impl->origins.size() <= 64 && impl->tls_passthrough.size() <= 64;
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
        for (std::size_t index = 0; index < impl->tls_passthrough.size(); ++index) {
            const auto& rule = impl->tls_passthrough[index];
            if (!valid_connect_host(rule.host) || rule.port == 0 ||
                rule.port != rule.origin.port ||
                !loopback_origin(rule.origin)) {
                impl->valid = false;
                break;
            }
            // Numeric authority text cannot alias a different pinned address.
            if ((canonical_ipv4(rule.host) || rule.host == "::1") &&
                rule.host != rule.origin.address) {
                impl->valid = false;
                break;
            }
            for (std::size_t prior = 0; prior < index; ++prior) {
                const auto& earlier = impl->tls_passthrough[prior];
                if (rule.port == earlier.port &&
                    ascii_equal_ignore_case(rule.host, earlier.host)) {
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

Authorization AccessGate::authorize_http(
    std::string_view project_id, std::uint64_t generation,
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
    if (field.size() < 7 || !ascii_equal_ignore_case(field.substr(0, 6), "Bearer") ||
        field[6] != ' ' ||
        !constant_time_token_equal(field.substr(7), impl_->token)) {
        return {AccessError::invalid_credential, {}, {}};
    }
    const std::optional<ParsedTarget> target = parse_absolute_http(absolute_target);
    if (!target) {
        return {AccessError::malformed_target, {}, {}};
    }
    const std::optional<AllowedOrigin> host = parse_authority(host_header);
    if (!host || !same_origin(*host, target->origin)) {
        return {AccessError::authority_mismatch, {}, {}};
    }
    const auto match = std::find_if(impl_->origins.begin(), impl_->origins.end(),
                                    [&](const AllowedOrigin& origin) {
                                        return same_origin(origin, target->origin);
                                    });
    if (match == impl_->origins.end()) {
        return {AccessError::destination_denied, {}, {}};
    }
    return {AccessError::none, target->origin_target, *match};
}

Authorization AccessGate::authorize_connect(
    std::string_view project_id, std::uint64_t generation,
    std::span<const std::string_view> proxy_authorization_values,
    std::string_view connect_authority, std::string_view host_header) const {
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
    if (field.size() < 7 || !ascii_equal_ignore_case(field.substr(0, 6), "Bearer") ||
        field[6] != ' ' ||
        !constant_time_token_equal(field.substr(7), impl_->token)) {
        return {AccessError::invalid_credential, {}, {}};
    }
    const auto target = parse_connect_authority(connect_authority);
    if (!target) {
        return {AccessError::malformed_target, {}, {}};
    }
    const auto host = parse_connect_authority(host_header);
    if (!host || host->port != target->port ||
        !ascii_equal_ignore_case(host->host, target->host)) {
        return {AccessError::authority_mismatch, {}, {}};
    }
    const auto match = std::find_if(impl_->tls_passthrough.begin(),
                                    impl_->tls_passthrough.end(),
                                    [&](const TlsPassthroughRule& rule) {
                                        return rule.port == target->port &&
                                               ascii_equal_ignore_case(rule.host, target->host);
                                    });
    if (match == impl_->tls_passthrough.end()) {
        return {AccessError::destination_denied, {}, {}};
    }
    return {AccessError::none, {}, match->origin};
}

} // namespace mapp::proxy
