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
    impl->valid = valid_project_id(impl->project_id) && impl->generation != 0 &&
                  valid_token(impl->token) && !impl->origins.empty() &&
                  impl->origins.size() <= 64;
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

} // namespace mapp::proxy
