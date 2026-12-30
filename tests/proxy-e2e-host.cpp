#include "mapp/proxy/access.hpp"
#include "mapp/proxy/listener.hpp"

#include <charconv>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>

namespace {

constexpr std::string_view project_id = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
// Public fixture data, never a production credential.
constexpr std::string_view test_token =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

std::string_view state_name(mapp::proxy::ListenerState state) {
    using mapp::proxy::ListenerState;
    switch (state) {
    case ListenerState::stopped: return "stopped";
    case ListenerState::running: return "running";
    case ListenerState::draining: return "draining";
    case ListenerState::faulted: return "faulted";
    }
    return "unknown";
}

std::string_view stop_name(mapp::proxy::StopOutcome outcome) {
    using mapp::proxy::StopOutcome;
    switch (outcome) {
    case StopOutcome::already_stopped: return "already_stopped";
    case StopOutcome::drained: return "drained";
    case StopOutcome::forced: return "forced";
    }
    return "unknown";
}

void print_status(const mapp::proxy::ListenerStatus& status, std::string_view prefix) {
    std::cout << prefix << ' ' << state_name(status.state) << ' '
              << status.active_connections << ' ' << status.port << std::endl;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: proxy-e2e-host <owned-http-origin-port>\n";
        return 2;
    }
    unsigned port_number = 0;
    const std::string_view port_arg(argv[1]);
    const auto parsed = std::from_chars(port_arg.data(), port_arg.data() + port_arg.size(),
                                        port_number);
    if (parsed.ec != std::errc{} || parsed.ptr != port_arg.data() + port_arg.size() ||
        port_number == 0 || port_number > 65535) {
        std::cerr << "invalid owned origin port\n";
        return 2;
    }

    mapp::proxy::Listener listener;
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
    config.forwarding_access = access;

    auto started = listener.start(config);
    if (!started) {
        std::cerr << "listener start failed: " << static_cast<int>(started.error) << '\n';
        return 1;
    }
    const auto chosen_port = started.status.port;
    print_status(started.status, "READY");

    std::string command;
    while (std::getline(std::cin, command)) {
        if (command == "STATUS") {
            print_status(listener.status(), "STATUS");
        } else if (command == "STOP") {
            const auto outcome = listener.stop(std::chrono::milliseconds(1000));
            const auto status = listener.status();
            std::cout << "STOPPED " << stop_name(outcome) << ' ' << status.active_connections
                      << ' ' << status.port << std::endl;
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
