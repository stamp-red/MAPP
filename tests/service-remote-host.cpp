#include "admin.hpp"
#include "remote_ingress.hpp"
#include "mapp/live_history.hpp"
#include "mapp/project.hpp"
#include "mapp/proxy/listener.hpp"
#include "mapp/proxy/ca.hpp"
#include <charconv>
#include <algorithm>
#include <chrono>
#include <fcntl.h>
#include <iostream>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {
constexpr std::string_view token =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
bool port_number(std::string_view text, std::uint16_t& result) {
    unsigned number = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), number);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
        number == 0 || number > 65535) return false;
    result = static_cast<std::uint16_t>(number);
    return true;
}
}

int main(int argc, char** argv) {
    if (argc != 13) return 2;
    const std::string runtime_path(argv[1]);
    const std::string state_path(argv[4]);
    const std::string project_id(argv[5]);
    std::uint16_t origin_port = 0;
    std::uint16_t tunnel_port = 0;
    std::uint16_t websocket_port = 0;
    std::uint16_t h2_port = 0;
    unsigned group = 0;
    const std::string_view group_text(argv[2]);
    const auto parsed_group = std::from_chars(group_text.data(),
                                              group_text.data() + group_text.size(), group);
    if (state_path.empty() || state_path[0] != '/' || project_id.size() != 32 ||
        runtime_path.empty() || runtime_path[0] != '/' ||
        parsed_group.ec != std::errc{} ||
        parsed_group.ptr != group_text.data() + group_text.size() ||
        !std::all_of(project_id.begin(), project_id.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        }) ||
        !port_number(argv[6], origin_port) ||
        !port_number(argv[7], tunnel_port) ||
        !port_number(argv[8], websocket_port) ||
        !port_number(argv[9], h2_port)) return 2;
    int state_fd = ::open(state_path.c_str(), O_RDONLY | O_DIRECTORY |
                          O_NOFOLLOW | O_CLOEXEC);
    const int runtime_fd = ::open(runtime_path.c_str(), O_RDONLY | O_DIRECTORY |
                                   O_NOFOLLOW | O_CLOEXEC);
    if (state_fd < 0 || runtime_fd < 0) {
        if (state_fd >= 0) (void)::close(state_fd);
        if (runtime_fd >= 0) (void)::close(runtime_fd);
        return 2;
    }
    try {
        auto budget = std::make_shared<mapp::proxy::ServiceBudget>();
        mapp::proxy::Listener listener(budget);
        std::unique_ptr<mapp::service::RemoteIngress> ingress;
        mapp::service::AdminServer admin(runtime_fd, runtime_path,
            static_cast<gid_t>(group), argv[3], state_fd, state_path, &listener, 4,
            [&ingress](std::string_view id) {
                return !ingress || ingress->close_client(id);
            }, [&ingress] {
                return ingress ? ingress->status()
                               : mapp::service::RemoteIngressStatus{};
            });
        if (admin.start() != mapp::service::AdminStartError::none) return 1;
        (void)::close(state_fd); state_fd = -1;
        mapp::proxy::ListenerConfig config;
        config.project_id = project_id;
        config.generation = 1;
        config.bind_address = "127.0.0.1";
        config.port = 0;
        config.service_internal_only = true;
        config.connection_limit = 8;
        config.idle_timeout = std::chrono::seconds(10);
        mapp::proxy::AccessConfig access;
        access.project_id = project_id;
        access.generation = config.generation;
        access.bearer_token = std::string(token);
        access.origins.push_back({"127.0.0.1", origin_port});
        access.origins.push_back({"127.0.0.1", tunnel_port});
        access.origins.push_back({"127.0.0.1", websocket_port});
        access.origins.push_back({"127.0.0.1", h2_port});
        access.tls_passthrough.push_back(
            {"localhost", tunnel_port, {"127.0.0.1", tunnel_port}});
        access.tls_inspection.push_back(
            {"localhost", h2_port, {"127.0.0.1", h2_port}});
        auto inspection_ca = std::make_shared<mapp::proxy::LocalCa>(
            mapp::proxy::LocalCa::open_or_create(argv[11]));
        config.inspection_ca = inspection_ca;
        config.inspection_origin_ca_pem = argv[10];
        {
            std::ofstream public_ca(argv[12], std::ios::binary | std::ios::trunc);
            public_ca << inspection_ca->public_certificate_pem();
            public_ca.close();
            if (!public_ca) return 1;
        }
        config.forwarding_access = std::move(access);
        mapp::proxy::ScopeConfig scope;
        scope.project_id = project_id;
        scope.generation = config.generation;
        config.scope = scope;
        auto history = admin.capture_for_project(project_id, config.generation);
        if (!history) return 1;
        config.capture = history;
        auto started = listener.start(config);
        if (!started) return 1;
        ingress = std::make_unique<mapp::service::RemoteIngress>(
            admin.client_auth_registry(), listener);
        if (!ingress->start(project_id, config.generation)) return 1;
        std::cout << "READY " << ingress->port() << ' ' << config.generation << '\n'
                  << std::flush;
        std::string command;
        while (std::getline(std::cin, command)) {
            if (command == "COUNTS") {
                const auto status = listener.status();
                const auto remote = ingress->status();
                std::cout << "COUNTS " << history->snapshot().rows.size() << ' '
                          << status.active_connections << ' '
                          << status.capture_failures << ' '
                          << remote.pending_handshakes << ' '
                          << remote.active_bridges << ' '
                          << remote.tls_denials << ' '
                          << remote.identity_denials << ' '
                          << remote.handoff_denials << ' '
                          << remote.capacity_denials << ' '
                          << remote.current_closures << '\n' << std::flush;
            } else if (command == "ROWS") {
                const auto rows = history->snapshot().rows;
                std::cout << "ROWS " << rows.size();
                for (const auto& row : rows)
                    std::cout << ' ' << row.id << ',' << row.start.original_request.method
                              << ',' << row.start.destination << ','
                              << (row.received_response ? row.received_response->status : 0)
                              << ',' << (row.delivered_response ? row.delivered_response->status : 0)
                              << ',' << static_cast<int>(row.outcome) << ','
                              << row.start.protocol << ',' << row.duration_ms.has_value();
                std::cout << '\n' << std::flush;
            } else if (command == "RESTART") {
                ingress->stop();
                if (ingress->start(project_id, config.generation))
                    std::cout << "RESTARTED " << ingress->port() << '\n' << std::flush;
                else
                    std::cout << "RESTART_DENIED\n" << std::flush;
            } else if (command == "STOP") {
                break;
            } else return 1;
        }
        admin.stop_ingress();
        ingress->stop();
        const auto stopped = listener.stop(std::chrono::milliseconds(1500));
        if (stopped == mapp::proxy::StopOutcome::forced) return 1;
        if (!admin.stop()) return 1;
        std::cout << "STOPPED " << history->snapshot().rows.size() << '\n' << std::flush;
        (void)::close(runtime_fd);
        return 0;
    } catch (...) {
        if (state_fd >= 0) (void)::close(state_fd);
        (void)::close(runtime_fd);
        return 1;
    }
}
