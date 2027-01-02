#include "mapp/proxy/access.hpp"
#include "mapp/proxy/ca.hpp"
#include "mapp/proxy/listener.hpp"

#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

constexpr std::string_view project_id = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
// Public fixture data, never a production credential.
constexpr std::string_view test_token =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

// A synthetic sink refuses its first large range after admission. The
// transfer must still finish byte-for-byte, with an incomplete capture.
struct ExhaustedCapture final : mapp::LiveCapture {
    std::uint64_t next = 0;
    std::uint64_t failed = 0;
    std::atomic<bool> incomplete{false};

    std::atomic<bool> deny{false};
    std::atomic<bool> invalid_callback{false};
    std::mutex ws_mutex;
    std::vector<mapp::LiveWsMessage> ws_rows;
    std::uint64_t start(mapp::LiveExchangeStart) override {
        return deny.load() ? 0 : ++next;
    }
    void origin_negotiated(std::uint64_t, mapp::LiveHopProtocol, std::uint32_t,
                           mapp::LiveNormalization) override {}
    void request_observed(std::uint64_t, mapp::LiveBody) override {}
    void request_transmitted(std::uint64_t, mapp::LiveRequest) override {}
    void response_received(std::uint64_t id, mapp::LiveResponse response) override {
        if (!failed && response.body.observed_bytes > 16) {
            failed = id;
            throw std::runtime_error("synthetic capture full");
        }
    }
    void response_delivered(std::uint64_t, mapp::LiveResponse) override {}
    void mark_response_capture_excluded(std::uint64_t) override {}
    void finish(std::uint64_t id, mapp::LiveOutcome outcome, std::optional<double>) override {
        if (!id) invalid_callback = true;
        if (id == failed) incomplete = outcome == mapp::LiveOutcome::incomplete;
    }
    std::uint64_t ws_begin(mapp::LiveWsMessage) override { return ++next; }
    void ws_finish(std::uint64_t id, mapp::LiveWsMessage message) override {
        if (!id || message.id != id) invalid_callback = true;
        std::lock_guard lock(ws_mutex);
        ws_rows.push_back(std::move(message));
    }
};

std::string_view state_name(mapp::proxy::ListenerState state) {
    using mapp::proxy::ListenerState;
    switch (state) {
    case ListenerState::stopped:
        return "stopped";
    case ListenerState::running:
        return "running";
    case ListenerState::draining:
        return "draining";
    case ListenerState::faulted:
        return "faulted";
    }
    return "unknown";
}

std::string_view stop_name(mapp::proxy::StopOutcome outcome) {
    using mapp::proxy::StopOutcome;
    switch (outcome) {
    case StopOutcome::already_stopped:
        return "already_stopped";
    case StopOutcome::drained:
        return "drained";
    case StopOutcome::forced:
        return "forced";
    }
    return "unknown";
}

std::string_view diagnostic_name(mapp::proxy::TlsDiagnostic diagnostic) {
    using mapp::proxy::TlsDiagnostic;
    switch (diagnostic) {
    case TlsDiagnostic::none:
        return "none";
    case TlsDiagnostic::origin_untrusted:
        return "origin_untrusted";
    case TlsDiagnostic::origin_expired:
        return "origin_expired";
    case TlsDiagnostic::origin_name_mismatch:
        return "origin_name_mismatch";
    case TlsDiagnostic::origin_handshake_failed:
        return "origin_handshake_failed";
    case TlsDiagnostic::client_handshake_failed:
        return "client_handshake_failed";
    case TlsDiagnostic::local_certificate_unavailable:
        return "local_certificate_unavailable";
    }
    return "unknown";
}

void print_status(const mapp::proxy::ListenerStatus& status, std::string_view prefix) {
    std::cout << prefix << ' ' << state_name(status.state) << ' ' << status.active_connections
              << ' ' << status.port << std::endl;
}

} // namespace

int main(int argc, char** argv) {
    const bool ws_limits = argc == 7 && std::string_view(argv[2]) == "ws-limits";
    const bool reduced = argc == 7 &&
        (std::string_view(argv[2]) == "limits" || ws_limits);
    const bool inspect = reduced || (argc >= 3 && std::string_view(argv[2]) == "inspect");
    if ((!inspect && argc != 2 && argc != 3) || (inspect && argc != 7 && argc != 8)) {
        std::cerr << "usage: proxy-e2e-host <http-port> [<passthrough-port>] | "
                     "<http-port> inspect <tls-port> <origin-ca-pem> <ca-store> "
                     "<public-ca-pem> [<passthrough-port>]\n";
        return 2;
    }
    const auto parse_port = [](const char* text, unsigned& port_number) {
        const std::string_view port_arg(text);
        const auto parsed =
            std::from_chars(port_arg.data(), port_arg.data() + port_arg.size(), port_number);
        return parsed.ec == std::errc{} && parsed.ptr == port_arg.data() + port_arg.size() &&
               port_number > 0 && port_number <= 65535;
    };
    unsigned port_number = 0;
    unsigned tls_port_number = 0;
    unsigned passthrough_port_number = 0;
    if (!parse_port(argv[1], port_number) || (inspect && !parse_port(argv[3], tls_port_number)) ||
        (inspect && argc == 8 && !parse_port(argv[7], passthrough_port_number)) ||
        (!inspect && argc == 3 && !parse_port(argv[2], passthrough_port_number))) {
        std::cerr << "invalid owned origin port\n";
        return 2;
    }

    std::shared_ptr<mapp::proxy::LocalCa> inspection_ca;
    const auto export_public_ca = [&](const mapp::proxy::LocalCa& ca) {
        std::ofstream public_pem(argv[6], std::ios::binary | std::ios::trunc);
        public_pem << ca.public_certificate_pem();
        public_pem.close();
        if (!public_pem)
            throw std::runtime_error("public CA test export failed");
    };
    if (inspect) {
        try {
            inspection_ca = std::make_shared<mapp::proxy::LocalCa>(
                mapp::proxy::LocalCa::open_or_create(argv[5]));
            // This is a test-only public certificate export. The CA private
            // state remains in its isolated installation store.
            export_public_ca(*inspection_ca);
        } catch (const std::exception& error) {
            std::cerr << "test CA setup failed: " << error.what() << '\n';
            return 1;
        }
    }

    using namespace mapp::proxy;
    const auto limits = reduced ? ServiceLimits::parse("2,2,1,1,512,16,24,2000,1000,40").value()
                                : ServiceLimits{};
    auto budget = std::make_shared<ServiceBudget>(limits);
    Listener listener(budget);
    Listener other(budget);
    mapp::proxy::ListenerConfig config;
    config.project_id = std::string(project_id);
    config.generation = 1;
    config.bind_address = "127.0.0.1";
    config.port = 0;
    config.connection_limit = 16;
    config.idle_timeout = std::chrono::seconds(5);
    mapp::proxy::AccessConfig access;
    access.project_id = config.project_id;
    access.generation = config.generation;
    access.bearer_token = std::string(test_token);
    access.origins.push_back({"127.0.0.1", static_cast<std::uint16_t>(port_number)});
    if (passthrough_port_number != 0) {
        // The outer CONNECT authority is explicit; the actual dial uses this
        // approved numeric address and never resolves the authority hostname.
        access.tls_passthrough.push_back(
            {"localhost",
             static_cast<std::uint16_t>(passthrough_port_number),
             {"127.0.0.1", static_cast<std::uint16_t>(passthrough_port_number)}});
    }
    if (inspect) {
        access.tls_inspection.push_back(
            {"localhost",
             static_cast<std::uint16_t>(tls_port_number),
             {"127.0.0.1", static_cast<std::uint16_t>(tls_port_number)}});
        config.inspection_ca = std::move(inspection_ca);
        config.inspection_origin_ca_pem = argv[4];
    }
    config.forwarding_access = access;

    auto sink = std::make_shared<ExhaustedCapture>();
    if (reduced) {
        auto second = config;
        second.project_id = std::string(32, 'b');
        second.forwarding_access->project_id = second.project_id;
        second.forwarding_access->bearer_token = std::string(64, 'b');
        second.forwarding_access->tls_inspection.clear();
        second.inspection_ca.reset();
        second.inspection_origin_ca_pem.clear();
        if (!other.start(second)) return 1;
        ScopeConfig scope;
        scope.generation = config.generation;
        scope.project_id = config.project_id;
        ScopeSelector selector;
        selector.path_prefix = "/paused";
        scope.intercept.rules.push_back({"queue", ScopePhase::request,
                                         ScopeAction::include, selector});
        if (ws_limits) {
            ScopeSelector ws_selector;
            ws_selector.path_prefix = "/echo";
            scope.intercept.rules.push_back({"ws-queue", ScopePhase::request,
                                             ScopeAction::include, ws_selector});
            config.websocket_retain_payload = true;
        }
        config.scope = scope;
        config.capture = sink;
    }
    auto started = listener.start(config);
    if (reduced && started && !listener.set_interception(config.generation, true)) return 1;
    if (!started) {
        std::cerr << "listener start failed: " << static_cast<int>(started.error) << '\n';
        return 1;
    }
    const auto chosen_port = started.status.port;
    print_status(started.status, "READY");

    std::string command;
    while (std::getline(std::cin, command)) {
        if (reduced && command == "OTHER") {
            print_status(other.status(), "OTHER");
        } else if (reduced && command == "COUNTS") {
            const auto s = listener.status();
            std::cout << "COUNTS " << s.active_connections << ' ' << s.connection_refusals
                      << ' ' << s.active_streams << ' ' << s.stream_refusals
                      << ' ' << s.pending_intercepts << ' ' << s.queue_refusals
                      << ' ' << s.intercept_expiries << ' ' << s.header_refusals
                      << ' ' << s.idle_expiries << ' ' << s.forced_drains
                      << ' ' << s.transfer_failures << ' ' << s.capture_gaps
                      << ' ' << sink->incomplete.load() << ' ' << s.body_refusals
                      << ' ' << s.capture_admission_failures << ' ' << sink->invalid_callback.load()
                      << std::endl;
        } else if (ws_limits && command == "WS_ROWS") {
            std::lock_guard lock(sink->ws_mutex);
            std::cout << "WS_ROWS " << sink->ws_rows.size();
            for (const auto& row : sink->ws_rows)
                std::cout << ' ' << row.original_size << ',' << row.original_content.size()
                          << ',' << static_cast<int>(row.original_availability)
                          << ',' << row.transmitted_size << ',' << row.transmitted_content.size()
                          << ',' << static_cast<int>(row.transmitted_availability)
                          << ',' << static_cast<int>(row.outcome);
            std::cout << std::endl;
        } else if (ws_limits && command == "WS_INTERCEPT_OFF") {
            if (!listener.set_interception(config.generation, false)) return 1;
            std::cout << "OFF" << std::endl;
        } else if (ws_limits && command == "WS_INTERCEPT_ON") {
            if (!listener.set_interception(config.generation, true)) return 1;
            std::cout << "ON" << std::endl;
        } else if (ws_limits && command == "WS_EDIT_OVER_LIMIT") {
            const auto items = listener.interceptions().pending;
            if (items.size() != 1 || !items.front().websocket) return 1;
            const auto result = listener.edit_interception(config.project_id, config.generation,
                items.front().id, items.front().revision,
                InterceptEdit{InterceptEditKind::replace_body, {}, std::string(17, 'x')});
            if (result.error != InterceptEditError::resource_limit) return 1;
            std::cout << "EDIT_REFUSED" << std::endl;
        } else if (ws_limits && command == "WS_FORWARD") {
            const auto items = listener.interceptions().pending;
            if (items.size() != 1 || !items.front().websocket ||
                !listener.decide_interception(config.generation, items.front().id,
                                              InterceptDecision::forward)) return 1;
            std::cout << "FORWARDED" << std::endl;
        } else if (reduced && (command == "DENY" || command == "ALLOW")) {
            sink->deny = command == "DENY";
            std::cout << "OK" << std::endl;
        } else if (reduced && command == "CHECK_BODY_LIMIT") {
            const auto items = listener.interceptions().pending;
            if (items.size() != 1) return 1;
            const auto& item = items.front();
            const auto result = listener.prepare_intercept_body(config.project_id, config.generation,
                                                                 item.id, item.revision);
            if (result.error != InterceptEditError::resource_limit) return 1;
            std::cout << "REFUSED" << std::endl;
        } else if (command == "STATUS") {
            print_status(listener.status(), "STATUS");
        } else if (command == "TUNNEL") {
            const auto status = listener.status();
            std::cout << "TUNNEL " << status.tls_passthrough_enabled << ' ' << status.active_tunnels
                      << ' ' << status.tunnel_payload_available << ' '
                      << status.opaque_passthrough << std::endl;
        } else if (command == "INSPECT") {
            const auto status = listener.status();
            std::cout << "INSPECT " << status.tls_inspection_enabled << ' '
                      << status.active_inspections << ' ' << status.origin_tls_verification_failures
                      << ' ' << status.origin_tls_handshake_failures << ' '
                      << status.client_tls_handshake_failures << ' '
                      << diagnostic_name(status.last_tls_diagnostic) << std::endl;
        } else if (command == "ROTATE" && inspect) {
            try {
                config.inspection_ca->rotate(std::chrono::system_clock::now());
                export_public_ca(*config.inspection_ca);
                std::cout << "ROTATED " << config.inspection_ca->public_fingerprint_sha256()
                          << std::endl;
            } catch (const std::exception&) {
                std::cout << "ROTATE_ERROR" << std::endl;
            }
        } else if (command == "STOP") {
            const auto outcome = listener.stop(std::chrono::milliseconds(1000));
            const auto status = listener.status();
            std::cout << "STOPPED " << stop_name(outcome) << ' ' << status.active_connections << ' '
                      << status.port << std::endl;
        } else if (command == "RESTART") {
            config.generation += 1;
            config.port = chosen_port;
            config.forwarding_access->generation = config.generation;
            started = listener.start(config);
            if (!started) {
                std::cout << "RESTART_ERROR " << static_cast<int>(started.error) << std::endl;
                return 1;
            }
            print_status(started.status, "READY");
        } else if (command == "QUIT") {
            listener.emergency_stop();
            std::cout << "EXIT" << std::endl;
            return 0;
        } else {
            std::cout << "UNKNOWN_COMMAND" << std::endl;
        }
    }
    listener.emergency_stop();
    return 0;
}
