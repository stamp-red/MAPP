#include "mapp/proxy/access.hpp"

#include <openssl/evp.h>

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

void expect_connect(mapp::proxy::AccessError expected, const mapp::proxy::AccessGate& gate,
                    std::string_view project_id, std::uint64_t generation,
                    std::span<const std::string_view> credentials, std::string_view authority,
                    std::string_view host, const char* message) {
    require(gate.authorize_connect(project_id, generation, credentials, authority, host).error ==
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

        mapp::proxy::AccessConfig config{
            std::string(project), 7, token, {{"127.0.0.1", 31337}, {"::1", 31337}}, {}};
        config.http_hosts.push_back({"fixture.invalid", 31337, {"127.0.0.1", 31337}});
        config.tls_passthrough.push_back({"service.test", 443, {"127.0.0.1", 443}});
        config.tls_inspection.push_back({"Inspect.Test", 443, {"127.0.0.1", 443}});
        const mapp::proxy::AccessGate gate(config);
        auto basicHeader = [](const std::string& value) {
            std::string encoded(4 * ((value.size() + 2) / 3) + 1, '\0');
            const int size = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()),
                reinterpret_cast<const unsigned char*>(value.data()), static_cast<int>(value.size()));
            encoded.resize(static_cast<std::size_t>(size));
            return "Basic " + encoded;
        };
        const auto basic = basicHeader("mapp:" + token);
        const std::array<std::string_view, 1> browser{basic};
        expect(mapp::proxy::AccessError::none, gate, project, 7, browser,
               "http://127.0.0.1:31337/browser", "127.0.0.1:31337", "browser Basic must authorize");
        expect_connect(mapp::proxy::AccessError::none, gate, project, 7, browser,
                       "inspect.test:443", "inspect.test:443", "browser Basic CONNECT must authorize");
        expect(mapp::proxy::AccessError::wrong_session, gate, project, 8, browser,
               "http://127.0.0.1:31337/", "127.0.0.1:31337", "Basic cannot cross session");
        expect(mapp::proxy::AccessError::destination_denied, gate, project, 7, browser,
               "http://127.0.0.1:31338/", "127.0.0.1:31338", "Basic cannot widen route");
        const std::array<std::string_view, 2> mixed{basic, header};
        expect(mapp::proxy::AccessError::missing_or_duplicate_credential, gate, project, 7, mixed,
               "http://127.0.0.1:31337/", "127.0.0.1:31337", "mixed credentials must deny");
        for (const auto& bad : {basicHeader("user:" + token), basicHeader("mapp:" + std::string(64, 'b')),
                               basicHeader("mapp:short"), basic + "=", basic + " ",
                               std::string("Basic ") + std::string(92, '!')}) {
            const std::array<std::string_view, 1> credential{bad};
            expect(mapp::proxy::AccessError::invalid_credential, gate, project, 7, credential,
                   "http://127.0.0.1:31337/", "127.0.0.1:31337", "bad browser credential must deny");
            expect_connect(mapp::proxy::AccessError::invalid_credential, gate, project, 7, credential,
                           "inspect.test:443", "inspect.test:443", "bad browser CONNECT must deny");
        }

        require(gate.configured(), "valid access gate should be configured");
        const mapp::proxy::AccessGate copy = gate;
        const auto allowed = copy.authorize_http(
            project, 7, valid, "http://127.0.0.1:31337/ok?case=one", "127.0.0.1:31337");
        require(static_cast<bool>(allowed), "granted request should authorize");
        require(allowed.origin.address == "127.0.0.1" && allowed.origin.port == 31337,
                "authorization must return the exact permitted dial endpoint");
        require(allowed.origin_target == "/ok?case=one",
                "authorization must return the origin-form target");
        require(allowed.logical_host == "127.0.0.1",
                "numeric HTTP authority must retain its logical host");
        const auto overridden = copy.authorize_http(
            project, 7, valid, "http://FIXTURE.INVALID:31337/ok", "fixture.invalid:31337");
        require(static_cast<bool>(overridden) && overridden.origin.address == "127.0.0.1" &&
                    overridden.origin.port == 31337 &&
                    overridden.logical_host == "fixture.invalid" &&
                    overridden.origin_target == "/ok",
                "an explicit HTTP hostname must resolve only to its authorized loopback pin");
        expect(mapp::proxy::AccessError::authority_mismatch, gate, project, 7, valid,
               "http://fixture.invalid:31337/ok", "other.invalid:31337",
               "override target and Host must agree");
        expect(mapp::proxy::AccessError::destination_denied, gate, project, 7, valid,
               "http://other.invalid:31337/ok", "other.invalid:31337",
               "an unconfigured hostname cannot dial");

        expect(mapp::proxy::AccessError::missing_or_duplicate_credential, gate, project, 7, missing,
               "http://127.0.0.1:31337/ok", "127.0.0.1:31337", "missing credential must deny");
        expect(mapp::proxy::AccessError::missing_or_duplicate_credential, gate, project, 7,
               duplicate, "http://127.0.0.1:31337/ok", "127.0.0.1:31337",
               "duplicate credential must deny");
        expect(mapp::proxy::AccessError::invalid_credential, gate, project, 7, invalid,
               "http://127.0.0.1:31337/ok", "127.0.0.1:31337", "wrong credential must deny");
        expect(mapp::proxy::AccessError::wrong_session, gate, project, 8, valid,
               "http://127.0.0.1:31337/ok", "127.0.0.1:31337", "different generation must deny");
        expect(mapp::proxy::AccessError::wrong_session, gate, "ffffffffffffffffffffffffffffffff", 7,
               valid, "http://127.0.0.1:31337/ok", "127.0.0.1:31337",
               "different project must deny");
        expect(mapp::proxy::AccessError::authority_mismatch, gate, project, 7, valid,
               "http://127.0.0.1:31337/ok", "127.0.0.1:31338",
               "Host and absolute target must match");
        expect(mapp::proxy::AccessError::destination_denied, gate, project, 7, valid,
               "http://127.0.0.1:31338/ok", "127.0.0.1:31338", "ungranted port must deny");
        expect(mapp::proxy::AccessError::destination_denied, gate, project, 7, valid,
               "http://127.0.0.2:31337/ok", "127.0.0.2:31337",
               "another loopback address must deny");
        expect(mapp::proxy::AccessError::destination_denied, gate, project, 7, valid,
               "http://localhost:31337/ok", "localhost:31337",
               "an unconfigured DNS name must not trigger resolution");
        expect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
               "http://127.0.0.01:31337/ok", "127.0.0.01:31337",
               "ambiguous numeric hostname must not become an override");
        expect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
               "http://user@127.0.0.1:31337/ok", "127.0.0.1:31337", "userinfo must deny");
        expect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
               "http://127.0.0.1:031337/ok", "127.0.0.1:31337", "ambiguous port must deny");
        expect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
               "http://127.0.0.1:/ok", "127.0.0.1:31337", "empty explicit port must deny");
        expect(mapp::proxy::AccessError::authority_mismatch, gate, project, 7, valid,
               "http://127.0.0.1:31337/ok", "127.0.0.1:", "empty explicit Host port must deny");
        expect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
               "https://127.0.0.1:31337/ok", "127.0.0.1:31337",
               "HTTPS must not bypass the HTTP-only gate");
        expect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
               "http://127.0.0.1:31337/ok\r\nInjected: yes", "127.0.0.1:31337",
               "control characters must deny");

        const auto ipv6 =
            gate.authorize_http(project, 7, valid, "http://[::1]:31337/repeat", "[::1]:31337");
        require(static_cast<bool>(ipv6) && ipv6.origin.address == "::1" &&
                    ipv6.origin.port == 31337 && ipv6.origin_target == "/repeat",
                "explicitly granted IPv6 loopback must work");

        const auto tunnel =
            copy.authorize_connect(project, 7, valid, "service.test:443", "service.test:443");
        require(static_cast<bool>(tunnel), "explicit outer CONNECT host and port must authorize");
        require(tunnel.origin.address == "127.0.0.1" && tunnel.origin.port == 443,
                "CONNECT must return the pinned numeric dial endpoint, not the outer authority");
        require(tunnel.origin_target.empty(), "opaque CONNECT has no readable HTTP target");
        require(tunnel.connect_mode == mapp::proxy::ConnectMode::passthrough,
                "opaque CONNECT must remain a passthrough route");

        const auto inspected =
            gate.authorize_connect(project, 7, valid, "inspect.test:443", "INSPECT.TEST:443");
        require(static_cast<bool>(inspected) &&
                    inspected.connect_mode == mapp::proxy::ConnectMode::inspect &&
                    inspected.tls_hostname == "Inspect.Test" &&
                    inspected.origin.address == "127.0.0.1" && inspected.origin.port == 443,
                "inspection CONNECT must return the configured SNI name and pinned endpoint");
        const auto inner =
            gate.authorize_inspected_http(inspected, missing, "/ok?x=1", "inspect.test");
        require(static_cast<bool>(inner) && inner.origin_target == "/ok?x=1" &&
                    inner.origin.address == "127.0.0.1" && inner.origin.port == 443,
                "decrypted origin-form request needs no second bearer and keeps its pin");
        require(static_cast<bool>(gate.authorize_inspected_http(inspected, missing, "/upload",
                                                                "INSPECT.TEST:443")),
                "matching explicit inner Host port must authorize");
        require(gate.authorize_inspected_http(inspected, valid, "/ok", "inspect.test").error ==
                    mapp::proxy::AccessError::invalid_credential,
                "inner Proxy-Authorization must be rejected, never forwarded");
        require(gate.authorize_inspected_http(inspected, duplicate, "/ok", "inspect.test").error ==
                    mapp::proxy::AccessError::invalid_credential,
                "duplicate inner Proxy-Authorization must be rejected");
        for (std::string_view wrong_host : {"other.test", "other.test:443", "inspect.test:444",
                                            "inspect.test:0443", "inspect.test,other.test"}) {
            require(gate.authorize_inspected_http(inspected, missing, "/ok", wrong_host).error ==
                        mapp::proxy::AccessError::authority_mismatch,
                    "inner Host must match the authorized outer CONNECT authority");
        }
        for (std::string_view wrong_target :
             {"http://inspect.test/ok", "//other.test/ok", "*", "/ok#fragment", "/ok\\evil",
              "/ok\r\nInjected: yes"}) {
            require(gate.authorize_inspected_http(inspected, missing, wrong_target, "inspect.test")
                            .error == mapp::proxy::AccessError::malformed_target,
                    "inner request must use safe origin-form only");
        }
        require(gate.authorize_inspected_http(tunnel, missing, "/ok", "service.test").error ==
                    mapp::proxy::AccessError::destination_denied,
                "opaque passthrough grant must not authorize readable inner HTTP");
        mapp::proxy::Authorization forged{mapp::proxy::AccessError::none,
                                          {},
                                          {"127.0.0.1", 443},
                                          mapp::proxy::ConnectMode::inspect,
                                          "Inspect.Test"};
        require(gate.authorize_inspected_http(forged, missing, "/ok", "inspect.test").error ==
                    mapp::proxy::AccessError::destination_denied,
                "public result fields cannot synthesize a successful outer bearer grant");
        const mapp::proxy::AccessGate other_gate(config);
        require(
            other_gate.authorize_inspected_http(inspected, missing, "/ok", "inspect.test").error ==
                mapp::proxy::AccessError::destination_denied,
            "inspection grant cannot cross access-gate instances");
        auto tampered = inspected;
        tampered.tls_hostname = "other.test";
        require(gate.authorize_inspected_http(tampered, missing, "/ok", "inspect.test").error ==
                    mapp::proxy::AccessError::destination_denied,
                "altered outer inspection result must not redirect the inner request");
        require(gate.authorize_connect(project, 8, valid, "inspect.test:443", "inspect.test:443")
                        .error == mapp::proxy::AccessError::wrong_session,
                "inspection CONNECT must reject stale project generation");
        require(gate.authorize_connect(project, 7, invalid, "inspect.test:443", "inspect.test:443")
                        .error == mapp::proxy::AccessError::invalid_credential,
                "inspection CONNECT must reject a wrong outer bearer");

        expect_connect(mapp::proxy::AccessError::missing_or_duplicate_credential, gate, project, 7,
                       missing, "service.test:443", "service.test:443",
                       "missing CONNECT credential must deny");
        expect_connect(mapp::proxy::AccessError::missing_or_duplicate_credential, gate, project, 7,
                       duplicate, "service.test:443", "service.test:443",
                       "duplicate CONNECT credential must deny");
        expect_connect(mapp::proxy::AccessError::invalid_credential, gate, project, 7, invalid,
                       "service.test:443", "service.test:443",
                       "wrong CONNECT credential must deny");
        expect_connect(mapp::proxy::AccessError::wrong_session, gate, project, 8, valid,
                       "service.test:443", "service.test:443",
                       "different CONNECT generation must deny");
        expect_connect(mapp::proxy::AccessError::wrong_session, gate,
                       "ffffffffffffffffffffffffffffffff", 7, valid, "service.test:443",
                       "service.test:443", "different CONNECT project must deny");
        expect_connect(mapp::proxy::AccessError::authority_mismatch, gate, project, 7, valid,
                       "service.test:443", "other.test:443",
                       "CONNECT Host must match its outer authority");
        expect_connect(mapp::proxy::AccessError::authority_mismatch, gate, project, 7, valid,
                       "service.test:443", "service.test:444",
                       "CONNECT Host port must match its outer authority");
        expect_connect(mapp::proxy::AccessError::authority_mismatch, gate, project, 7, valid,
                       "service.test:443", "service.test",
                       "CONNECT Host must include an explicit port");
        expect_connect(mapp::proxy::AccessError::destination_denied, gate, project, 7, valid,
                       "other.test:443", "other.test:443", "ungranted CONNECT host must deny");
        expect_connect(mapp::proxy::AccessError::destination_denied, gate, project, 7, valid,
                       "service.test:444", "service.test:444", "ungranted CONNECT port must deny");
        expect_connect(mapp::proxy::AccessError::destination_denied, gate, project, 7, valid,
                       "127.0.0.1:31337", "127.0.0.1:31337",
                       "an HTTP origin grant must not authorize CONNECT");
        expect(mapp::proxy::AccessError::destination_denied, gate, project, 7, valid,
               "http://127.0.0.1:443/ok", "127.0.0.1:443",
               "a TLS pin must not grant readable HTTP access");

        for (const std::string_view malformed :
             {"service.test", "service.test:", "service.test:0443", "service.test:0",
              "service.test:65536", "https://service.test:443", "user@service.test:443",
              "service.test:443/path", "service..test:443", "::1:443",
              "[::1]:", "service.test:443\r\nInjected: yes"}) {
            expect_connect(mapp::proxy::AccessError::malformed_target, gate, project, 7, valid,
                           malformed, malformed, "malformed CONNECT authority must deny");
        }

        mapp::proxy::AccessConfig tls_only{std::string(project), 7, token, {}, {}};
        tls_only.tls_passthrough.push_back({"service.test", 443, {"::1", 443}});
        const mapp::proxy::AccessGate tls_gate(tls_only);
        require(tls_gate.configured(), "a valid TLS-only rule must configure the gate");
        const auto ipv6_pin =
            tls_gate.authorize_connect(project, 7, valid, "service.test:443", "service.test:443");
        require(static_cast<bool>(ipv6_pin) && ipv6_pin.origin.address == "::1" &&
                    ipv6_pin.origin.port == 443,
                "a TLS-only gate must return its pinned IPv6 loopback endpoint");
        expect(mapp::proxy::AccessError::destination_denied, tls_gate, project, 7, valid,
               "http://[::1]:443/ok", "[::1]:443",
               "a TLS-only gate must not authorize readable HTTP");
        tls_only.tls_passthrough.front().origin.port = 444;
        require(!mapp::proxy::AccessGate(tls_only).configured(),
                "TLS rule must reject a pin with a different port");
        tls_only.tls_passthrough.front().origin = {"192.0.2.1", 443};
        require(!mapp::proxy::AccessGate(tls_only).configured(),
                "non-loopback TLS pin configuration must fail closed");

        auto overlap = config;
        overlap.tls_inspection.push_back({"SERVICE.TEST", 443, {"127.0.0.1", 443}});
        require(!mapp::proxy::AccessGate(overlap).configured(),
                "inspection and passthrough cannot overlap on outer host and port");
        auto bad_inspection = config;
        bad_inspection.tls_inspection.front().origin = {"192.0.2.1", 443};
        require(!mapp::proxy::AccessGate(bad_inspection).configured(),
                "inspection must reject a non-loopback pin");
        auto duplicate_override = config;
        duplicate_override.http_hosts.push_back(
            {"FIXTURE.INVALID", 31337, {"127.0.0.1", 31337}});
        require(!mapp::proxy::AccessGate(duplicate_override).configured(),
                "duplicate HTTP authority overrides must fail closed");
        auto remote_override = config;
        remote_override.http_hosts.front().origin.address = "192.0.2.1";
        require(!mapp::proxy::AccessGate(remote_override).configured(),
                "HTTP override must reject a non-loopback pin");
        auto wrong_override_port = config;
        wrong_override_port.http_hosts.front().origin.port = 31338;
        require(!mapp::proxy::AccessGate(wrong_override_port).configured(),
                "HTTP override cannot silently change the authorized port");
        auto extra_override = config;
        extra_override.http_hosts.front() =
            {"extra.example.test", 31338, {"127.0.0.1", 31338}};
        require(!mapp::proxy::AccessGate(extra_override).configured(),
                "HTTP override cannot grant a second unapproved origin port");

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
