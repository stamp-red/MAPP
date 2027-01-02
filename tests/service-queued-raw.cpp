#include "admin.hpp"
#include "mapp/proxy/listener.hpp"

#include <boost/asio.hpp>

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <grp.h>
#include <iostream>
#include <pwd.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace std::chrono_literals;
using boost::asio::ip::tcp;

void need(bool condition, const char* text) {
    if (!condition)
        throw std::runtime_error(text);
}

std::pair<gid_t, std::string> local_admin_group() {
    const auto* user = ::getpwuid(::getuid());
    need(user && user->pw_name, "local user identity");
    ::setgrent();
    while (auto* group = ::getgrent()) {
        if (group->gr_gid <= 0) continue;
        for (char** member = group->gr_mem; member && *member; ++member) {
            if (std::string_view(*member) == user->pw_name) {
                const auto result = std::make_pair(group->gr_gid, std::string(group->gr_name));
                ::endgrent();
                return result;
            }
        }
    }
    ::endgrent();
    throw std::runtime_error("no direct local test group");
}

struct AdminClient {
    int descriptor = -1;
    explicit AdminClient(const std::string& path) {
        descriptor = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        need(descriptor >= 0, "admin client socket");
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        need(path.size() < sizeof(address.sun_path), "admin socket path bound");
        std::copy(path.begin(), path.end(), address.sun_path);
        need(::connect(descriptor, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0,
             "connect owned admin socket");
    }
    ~AdminClient() { if (descriptor >= 0) ::close(descriptor); }
    std::string call(const std::string& request) {
        need(::send(descriptor, request.data(), request.size(), 0) ==
                 static_cast<ssize_t>(request.size()), "send admin command");
        std::array<char, 65536 + 512> reply{};
        const auto received = ::recv(descriptor, reply.data(), reply.size(), 0);
        need(received > 0, "receive admin result");
        return {reply.data(), static_cast<std::size_t>(received)};
    }
};

std::string command(unsigned n, std::string_view operation, std::string_view id,
                    std::uint64_t generation, std::string_view argument) {
    char key[33]{};
    std::snprintf(key, sizeof(key), "%032x", n);
    return "MAPP/2\n" + std::string(key) + '\n' + std::string(operation) + '\n' +
           std::string(id) + '\n' + std::to_string(generation) + '\n' +
           std::string(argument) + '\n';
}

std::vector<std::string> fields(std::string_view packet, std::size_t count) {
    std::vector<std::string> values;
    std::size_t begin = 0;
    for (std::size_t index = 0; index < count; ++index) {
        const auto end = packet.find('\n', begin);
        need(end != std::string_view::npos, "bounded admin field");
        values.emplace_back(packet.substr(begin, end - begin));
        begin = end + 1;
    }
    values.emplace_back(packet.substr(begin));
    return values;
}
} // namespace

int main() {
    try {
        need(::geteuid() != 0, "native test stays nonroot");
        const char* temporary = ::getenv("TMPDIR");
        std::string root = std::string(temporary ? temporary : "/tmp") +
                           "/mapp-admin-raw-XXXXXX";
        need(::mkdtemp(root.data()) != nullptr, "owned test root");
        const auto runtime = root + "/run";
        const auto state = root + "/state";
        need(::mkdir(runtime.c_str(), 0750) == 0 && ::mkdir(state.c_str(), 0700) == 0,
             "private test directories");
        const int runtime_fd = ::open(runtime.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        const int state_fd = ::open(state.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        need(runtime_fd >= 0 && state_fd >= 0, "private state descriptors");
        const auto [gid, group] = local_admin_group();
        mapp::proxy::ServiceLimits limits;
        limits.retained_bytes = 16;
        mapp::proxy::Listener listener(std::make_shared<mapp::proxy::ServiceBudget>(limits));
        mapp::service::AdminServer admin(runtime_fd, runtime, gid, group, state_fd, state,
                                         &listener);
        need(admin.start() == mapp::service::AdminStartError::none, "start owned project admin");
        AdminClient control(runtime + "/admin.sock");
        const std::string zero(32, '0');
        const auto created = fields(control.call(command(1, "CreateProject", zero, 0, "-")), 8);
        need(created[0] == "MAPP/2" && created[3] == "OK" && created[6].size() == 32,
             "create and own project over real admin socket");
        const std::string id(created[6]);

        boost::asio::io_context origin_io;
        tcp::acceptor origin(origin_io, tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
        const auto port = origin.local_endpoint().port();
        const auto authority = "127.0.0.1:" + std::to_string(port);
        const std::string token(64, 'c');
        mapp::proxy::ListenerConfig config;
        config.project_id = id;
        config.generation = 7;
        config.connection_limit = 16;
        mapp::proxy::AccessConfig access;
        access.project_id = id;
        access.generation = 7;
        access.bearer_token = token;
        access.origins.push_back({"127.0.0.1", port});
        config.forwarding_access = std::move(access);
        mapp::proxy::ScopeConfig scope;
        scope.project_id = id;
        scope.generation = 7;
        mapp::proxy::ScopeSelector selector;
        selector.host = "127.0.0.1";
        selector.port = port;
        selector.path_prefix = "/owned";
        selector.method = "GET";
        scope.intercept.rules.push_back({"owned", mapp::proxy::ScopePhase::request,
                                         mapp::proxy::ScopeAction::include, selector});
        config.scope = std::move(scope);
        const auto started = listener.start(config);
        need(static_cast<bool>(started), "start synthetic loopback listener");
        need(static_cast<bool>(listener.set_interception(7, true)), "turn on owned pause");
        tcp::socket browser(origin_io);
        browser.connect(tcp::endpoint(boost::asio::ip::address_v4::loopback(),
                                      started.status.port));
        const std::string padding(60000, 'p');
        const auto sent = "GET http://" + authority + "/owned HTTP/1.1\r\nHost: " + authority +
                          "\r\nProxy-Authorization: Bearer " + token +
                          "\r\nX-Owned: fictional-marker\r\nX-Pad: " + padding +
                          "\r\nConnection: close\r\n\r\n";
        boost::asio::write(browser, boost::asio::buffer(sent));
        mapp::proxy::InterceptSnapshot queued;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < deadline) {
            queued = listener.interceptions();
            if (queued.pending.size() == 1) break;
            std::this_thread::sleep_for(10ms);
        }
        need(queued.pending.size() == 1, "real authorized request paused");
        const auto item = queued.pending.front();
        const auto live_status = fields(control.call(command(10, "ProjectStatus", id, 0, "-")), 8);
        need(live_status[3] == "OK" && live_status[6] == "running" &&
                 live_status[5] != "0" &&
                 live_status[8].find("fictional-marker") == std::string::npos,
             "project status reports actual listener without queued raw bytes");
        const auto resources = fields(control.call(command(20, "ResourceStatus", id, 0, "-")), 8);
        need(resources[3] == "OK" && resources[6].find("pending=1") != std::string::npos &&
                 resources[6].find("retained_bytes=16,") != std::string::npos &&
                 resources[6].find("fictional-marker") == std::string::npos &&
                 resources[6].find(token) == std::string::npos, "redacted live resource status");
        const auto created_b = fields(control.call(command(21, "CreateProject", zero, 0, "-")), 8);
        need(created_b[3] == "OK" && created_b[6] != id, "second admin project");
        mapp::proxy::Listener second(listener.service_budget());
        mapp::proxy::ListenerConfig config_b;
        config_b.project_id = created_b[6];
        config_b.generation = 1;
        const auto started_b = second.start(config_b);
        need(static_cast<bool>(started_b), "second listener reserves its own partition");
        tcp::socket held(origin_io);
        held.connect({boost::asio::ip::address_v4::loopback(), started_b.status.port});
        const auto limit = std::chrono::steady_clock::now() + 3s;
        while (!second.status().active_connections && std::chrono::steady_clock::now() < limit)
            std::this_thread::sleep_for(10ms);
        const auto counts_b = fields(control.call(command(22, "ResourceStatus", created_b[6], 0, "-")), 8);
        need(counts_b[3] == "OK" && counts_b[6].find("active_connections=1,") != std::string::npos &&
                 counts_b[6].find("pending=0,") != std::string::npos,
             "one admin endpoint samples B independently of paused A");
        held.close();
        need(second.stop() == mapp::proxy::StopOutcome::drained, "release second partition");
        const auto argument = std::to_string(item.id) + ":1:staged:0:65536";
        const auto raw_reply = control.call(command(2, "ReadQueuedRaw", id, 7, argument));
        const auto raw = fields(raw_reply, 8);
        need(raw[0] == "MAPP/2" && raw[1] == "RAW" && raw[3] == "OK" && raw[4] == id &&
                 raw[5] == "1" && std::stoul(std::string(raw[6])) <= 30000,
             "one-shot project-scoped binary raw envelope");
        // The eighth field is byte length; the remainder is the exact binary
        // slice and is never parsed as line-oriented control fields.
        const auto body = raw.back();
        need(body.size() > 60000 && std::stoull(raw[7]) == body.size() &&
                 body.rfind("GET /owned HTTP/1.1\r\n", 0) == 0 &&
                 body.find("X-Owned: fictional-marker") != std::string_view::npos &&
                 body.find("Proxy-Authorization") == std::string_view::npos &&
                 body.find(token) == std::string_view::npos,
             "authorized staged slice omits proxy credential");
        const auto original = fields(control.call(command(
            6, "ReadQueuedRaw", id, 7,
            std::to_string(item.id) + ":1:original:0:65536")), 8);
        need(original[3] == "E_RAW_UNAVAILABLE" && original[8].empty(),
             "discarded original wire octets are never reconstructed");
        const auto wrong_revision = fields(control.call(command(
            7, "ReadQueuedRaw", id, 7,
            std::to_string(item.id) + ":2:staged:0:64")), 8);
        need(wrong_revision[3] == "E_STALE_REVISION" && wrong_revision[8].empty(),
             "raw read requires exact queued revision");
        const auto outside = fields(control.call(command(
            8, "ReadQueuedRaw", id, 7,
            std::to_string(item.id) + ":1:staged:999999:64")), 8);
        need(outside[3] == "E_BAD_REQUEST" && outside[8].empty(),
             "raw read rejects offsets past staged bytes");
        const auto other = std::string(32, 'f');
        const auto denied = fields(control.call(command(3, "ReadQueuedRaw", other, 7,
                                                       argument)), 8);
        need(denied[3] == "E_ACCESS_DENIED", "cross-project queued raw denied");
        const auto stale = fields(control.call(command(4, "ReadQueuedRaw", id, 8,
                                                      argument)), 8);
        need(stale[3] == "E_STALE_GENERATION", "stale generation denied");
        need(static_cast<bool>(listener.decide_interception(
                 7, item.id, mapp::proxy::InterceptDecision::drop)),
             "drop synthetic queued request");
        const auto gone = fields(control.call(command(5, "ReadQueuedRaw", id, 7,
                                                     argument)), 8);
        need(gone[3] == "E_NOT_PAUSED", "decision invalidates admin raw access");
        const auto first_cursor = std::stoull(std::string(live_status[5]));
        listener.emergency_stop();
        config.generation = 8;
        config.forwarding_access->generation = 8;
        config.scope->generation = 8;
        need(static_cast<bool>(listener.start(config)),
             "restart same owned project with new generation");
        const auto next_status = fields(control.call(command(11, "ProjectStatus", id, 0, "-")), 8);
        need(next_status[3] == "OK" && next_status[6] == "running" &&
                 std::stoull(std::string(next_status[5])) > first_cursor,
             "new generation advances project cursor even with unchanged counters");
        listener.emergency_stop();
        need(admin.stop(), "owned runtime spool cleanup on admin stop");
        ::close(runtime_fd);
        ::close(state_fd);
        std::filesystem::remove_all(root);
        std::cout << "installed-wire owner ACL, real paused request, bounded raw, "
                     "project/generation isolation and invalidation passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
