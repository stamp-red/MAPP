#include "mapp/proxy/access.hpp"

#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void expect(mapp::proxy::AccessError expected, const mapp::proxy::AccessGate& gate,
            std::string_view project_id, std::uint64_t generation,
            std::span<const std::string_view> credentials, std::string_view target,
            std::string_view host, const char* message) {
    require(gate.authorize_http(project_id, generation, credentials, target, host).error ==
                expected,
            message);
}

} // namespace

int main() {
    try {
        constexpr std::string_view project = "0123456789abcdef0123456789abcdef";
        const std::string token(64, 'a'); // Synthetic test credential, never a product secret.
        const std::string header = "Bearer " + token;
        const std::array<std::string_view, 1> valid{header};
        const std::array<std::string_view, 2> duplicate{header, header};
        const std::array<std::string_view, 0> missing{};
        const std::string invalid_header = "Bearer " + std::string(64, 'b');
        const std::array<std::string_view, 1> invalid{invalid_header};

        mapp::proxy::AccessConfig config{std::string(project), 7, token,
                                         {{"127.0.0.1", 31337}, {"::1", 31337}}};
        const mapp::proxy::AccessGate gate(config);
        require(gate.configured(), "valid access gate should be configured");
        const mapp::proxy::AccessGate copy = gate;
        const auto allowed = copy.authorize_http(project, 7, valid,
                                                  "http://127.0.0.1:31337/ok?case=one",
                                                  "127.0.0.1:31337");
        require(static_cast<bool>(allowed), "granted request should authorize");
        require(allowed.origin.address == "127.0.0.1" && allowed.origin.port == 31337,
                "authorization must return the exact permitted dial endpoint");
        require(allowed.origin_target == "/ok?case=one",
                "authorization must return the origin-form target");

        expect(mapp::proxy::AccessError::missing_or_duplicate_credential, gate, project, 7,
               missing, "http://127.0.0.1:31337/ok", "127.0.0.1:31337",
               "missing credential must deny");
        expect(mapp::proxy::AccessError::missing_or_duplicate_credential, gate, project, 7,
               duplicate, "http://127.0.0.1:31337/ok", "127.0.0.1:31337",
               "duplicate credential must deny");
        expect(mapp::proxy::AccessError::invalid_credential, gate, project, 7, invalid,
               "http://127.0.0.1:31337/ok", "127.0.0.1:31337",
               "wrong credential must deny");
        expect(mapp::proxy::AccessError::wrong_session, gate, project, 8, valid,
               "http://127.0.0.1:31337/ok", "127.0.0.1:31337",
               "different generation must deny");
        expect(mapp::proxy::AccessError::wrong_session, gate,
               "ffffffffffffffffffffffffffffffff", 7, valid,
               "http://127.0.0.1:31337/ok", "127.0.0.1:31337",
               "different project must deny");
        expect(mapp::proxy::AccessError::authority_mismatch, gate, project, 7, valid,
               "http://127.0.0.1:31337/ok", "127.0.0.1:31338",
               "Host and absolute target must match");
        expect(mapp::proxy::AccessError::destination_denied, gate, project, 7, valid,
               "http://127.0.0.1:31338/ok", "127.0.0.1:31338",
               "ungranted port must deny");
        expect(mapp::proxy::AccessError::destination_denied, gate, project, 7, valid,
               "http://127.0.0.2:31337/ok", "127.0.0.2:31337",
               "another loopback address must deny");
        expect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
               "http://localhost:31337/ok", "localhost:31337",
               "DNS name must not trigger resolution");
        expect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
               "http://user@127.0.0.1:31337/ok", "127.0.0.1:31337",
               "userinfo must deny");
        expect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
               "http://127.0.0.1:031337/ok", "127.0.0.1:31337",
               "ambiguous port must deny");
        expect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
               "http://127.0.0.1:/ok", "127.0.0.1:31337",
               "empty explicit port must deny");
        expect(mapp::proxy::AccessError::authority_mismatch, gate, project, 7, valid,
               "http://127.0.0.1:31337/ok", "127.0.0.1:",
               "empty explicit Host port must deny");
        expect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
               "https://127.0.0.1:31337/ok", "127.0.0.1:31337",
               "HTTPS must not bypass the HTTP-only gate");
        expect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
               "http://127.0.0.1:31337/ok\r\nInjected: yes", "127.0.0.1:31337",
               "control characters must deny");

        const auto ipv6 = gate.authorize_http(project, 7, valid,
                                               "http://[::1]:31337/repeat", "[::1]:31337");
        require(static_cast<bool>(ipv6) && ipv6.origin.address == "::1" &&
                    ipv6.origin.port == 31337 && ipv6.origin_target == "/repeat",
                "explicitly granted IPv6 loopback must work");

        config.bearer_token = "short";
        const mapp::proxy::AccessGate weak(config);
        require(!weak.configured(), "short credential configuration must fail closed");
        config.bearer_token = token;
        config.origins = {{"192.0.2.1", 31337}};
        const mapp::proxy::AccessGate remote(config);
        require(!remote.configured(), "remote origin configuration must fail closed");
        std::cout << "auth_policy: pass\n";
    } catch (const std::exception& error) {
        std::cerr << "auth_policy: " << error.what() << '\n';
        return 1;
    }
}
