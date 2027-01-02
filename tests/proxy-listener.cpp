#include "mapp/proxy/listener.hpp"

#include <boost/asio.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace {

using namespace std::chrono_literals;
using boost::asio::ip::tcp;
using mapp::proxy::Listener;
using mapp::proxy::ListenerConfig;
using mapp::proxy::ListenerState;
using mapp::proxy::StartError;
using mapp::proxy::StopOutcome;

constexpr const char* project_a = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr const char* project_b = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

void require(bool value, const std::string& case_name) {
    if (!value)
        throw std::runtime_error("proxy listener: " + case_name);
}

ListenerConfig config(std::string project, std::uint64_t generation = 1,
                      std::string address = "127.0.0.1", std::uint16_t port = 0) {
    ListenerConfig result;
    result.project_id = std::move(project);
    result.generation = generation;
    result.bind_address = std::move(address);
    result.port = port;
    result.idle_timeout = 10s;
    return result;
}

template <class Predicate> void wait_until(Predicate predicate, const std::string& case_name) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate())
            return;
        std::this_thread::sleep_for(10ms);
    }
    require(predicate(), case_name);
}

struct Client {
    boost::asio::io_context io;
    tcp::socket socket{io};

    Client(const std::string& address, std::uint16_t port) {
        socket.connect(tcp::endpoint(boost::asio::ip::make_address(address), port));
    }

    void close() {
        boost::system::error_code ignored;
        socket.close(ignored);
    }
};

void wait_for_peer_close(tcp::socket& socket, const std::string& case_name) {
    boost::system::error_code error;
    socket.non_blocking(true, error);
    require(!error, case_name + ": set nonblocking mode");
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline) {
        char received = 0;
        const auto count = socket.read_some(boost::asio::buffer(&received, 1), error);
        if (error == boost::asio::error::eof || error == boost::asio::error::connection_reset ||
            error == boost::asio::error::connection_aborted)
            return;
        if (error == boost::asio::error::would_block || error == boost::asio::error::try_again) {
            std::this_thread::sleep_for(10ms);
            continue;
        }
        require(!error && count == 0, case_name + ": unexpected bytes or socket error");
        std::this_thread::sleep_for(10ms);
    }
    require(false, case_name + ": peer stayed open beyond two seconds");
}

void invalid_configurations() {
    Listener listener;
    require(listener.status().state == ListenerState::stopped, "initial state");
    auto invalid = config("../project");
    require(listener.start(invalid).error == StartError::invalid_project_id,
            "reject unsafe project id");
    invalid = config(project_a, 0);
    require(listener.start(invalid).error == StartError::invalid_generation,
            "reject zero generation");
    invalid = config(project_a, 1, "localhost");
    require(listener.start(invalid).error == StartError::invalid_address, "reject DNS name");
    invalid = config(project_a, 1, "127.0.0.1:8080");
    require(listener.start(invalid).error == StartError::invalid_address,
            "reject address with embedded port");
    invalid = config(project_a, 1, "127.1");
    require(listener.start(invalid).error == StartError::invalid_address,
            "reject ambiguous shortened IPv4 address");
    invalid = config(project_a, 1, "[::1]:8080");
    require(listener.start(invalid).error == StartError::invalid_address,
            "reject bracketed IPv6 address with embedded port");
    for (const auto& address : {"0.0.0.0", "::", "192.0.2.1", "::ffff:127.0.0.1"}) {
        invalid = config(project_a, 1, address);
        require(listener.start(invalid).error == StartError::remote_auth_unavailable,
                std::string("reject remote or wildcard address ") + address);
    }
    invalid = config(project_a);
    invalid.connection_limit = 0;
    require(listener.start(invalid).error == StartError::invalid_limits,
            "reject zero connection limit");
    invalid = config(project_a);
    invalid.idle_timeout = 0ms;
    require(listener.start(invalid).error == StartError::invalid_limits,
            "reject zero idle timeout");
    require(listener.status().state == ListenerState::stopped && listener.status().port == 0,
            "invalid start never opens listener");
}

void chosen_port_and_collision() {
    Listener first;
    auto started = first.start(config(project_a));
    require(static_cast<bool>(started), "start IPv4 loopback");
    const auto port = started.status.port;
    require(port != 0 && started.status.bind_address == "127.0.0.1" &&
                started.status.requested_port == 0,
            "report effective ephemeral address and port");

    Listener second;
    auto collision = second.start(config(project_b, 1, "127.0.0.1", port));
    require(collision.error == StartError::port_in_use, "typed live port collision");
    require(second.status().state == ListenerState::stopped && first.status().port == port,
            "collision leaves owner running and contender stopped");

    require(first.stop() == StopOutcome::drained, "stop idle listener");
    require(first.status().state == ListenerState::stopped && first.status().port == 0,
            "stopped status releases effective port");
    auto chosen = second.start(config(project_b, 2, "127.0.0.1", port));
    require(static_cast<bool>(chosen) && chosen.status.port == port &&
                chosen.status.requested_port == port,
            "restart on chosen released port");
    second.emergency_stop();
    require(second.status().state == ListenerState::stopped, "emergency stop idle listener");
}

void project_ownership_and_drain() {
    Listener a, b;
    auto a_started = a.start(config(project_a, 11));
    auto b_started = b.start(config(project_b, 22));
    require(static_cast<bool>(a_started) && static_cast<bool>(b_started),
            "start separate project listeners");
    require(a_started.status.port != b_started.status.port, "distinct effective ports");
    auto a_client = std::make_unique<Client>("127.0.0.1", a_started.status.port);
    wait_until([&] { return a.status().active_connections == 1; }, "count A connection");
    require(b.status().active_connections == 0, "B cannot count A connection");
    auto b_client = std::make_unique<Client>("127.0.0.1", b_started.status.port);
    wait_until([&] { return b.status().active_connections == 1; }, "count B connection");

    const auto rejected = a.start(config(project_b, 23));
    require(rejected.error == StartError::already_running, "running listener rejects new owner");
    const auto a_status = a.status();
    require(a_status.project_id == project_a && a_status.generation == 11 &&
                a_status.active_connections == 1,
            "owner and generation remain immutable");
    require(b.status().project_id == project_b && b.status().generation == 22,
            "B keeps its own owner and generation");

    auto stopping = std::async(std::launch::async, [&] { return a.stop(1500ms); });
    wait_until([&] { return a.status().state == ListenerState::draining; },
               "graceful stop exposes draining state");
    require(b.status().state == ListenerState::running && b.status().active_connections == 1,
            "A drain cannot stop B");
    a_client->close();
    require(stopping.get() == StopOutcome::drained, "graceful stop drains closed client");
    require(a.status().state == ListenerState::stopped && a.status().active_connections == 0,
            "A stopped status has no connections");
    require(b.status().active_connections == 1, "B remains connected after A stop");

    b.emergency_stop();
    require(b.status().state == ListenerState::stopped && b.status().active_connections == 0,
            "emergency stop closes B sessions");
    b_client->close();
    auto restarted = a.start(config(project_a, 12));
    require(static_cast<bool>(restarted) && restarted.status.generation == 12,
            "restart after live drain uses new generation");
    a.emergency_stop();
}

void ipv6_and_idle_limit() {
    Listener listener;
    auto settings = config(project_a, 1, "::1");
    settings.idle_timeout = 800ms;
    auto started = listener.start(settings);
    require(static_cast<bool>(started) && started.status.port != 0 &&
                started.status.bind_address == "::1",
            "start IPv6 loopback and report endpoint");
    Client client("::1", started.status.port);
    wait_until([&] { return listener.status().active_connections == 1; }, "count IPv6 connection");
    wait_until([&] { return listener.status().active_connections == 0; },
               "idle connection closes within bound");
    client.close();
    require(listener.stop() == StopOutcome::drained, "stop IPv6 listener");
    auto restarted = listener.start(config(project_a, 2, "::1"));
    require(static_cast<bool>(restarted), "restart IPv6 loopback");
    listener.emergency_stop();
}

void ipv6_chosen_port_and_collision() {
    Listener owner;
    auto started = owner.start(config(project_a, 1, "::1"));
    require(static_cast<bool>(started), "start IPv6 owner without clients");
    const auto port = started.status.port;

    Listener contender;
    auto collision = contender.start(config(project_b, 1, "::1", port));
    require(collision.error == StartError::port_in_use, "typed IPv6 fixed-port collision");
    require(contender.status().state == ListenerState::stopped && owner.status().port == port,
            "IPv6 collision preserves current owner");

    require(owner.stop() == StopOutcome::drained, "stop idle IPv6 owner");
    auto chosen = contender.start(config(project_b, 2, "::1", port));
    require(static_cast<bool>(chosen) && chosen.status.port == port &&
                chosen.status.requested_port == port,
            "rebind released IPv6 fixed port");
    contender.emergency_stop();
}

void service_partitions() {
    using namespace mapp::proxy;
    const auto defaults = ServiceLimits::parse("2,128,1024,64,65536,1048576,268435456,60000,120000,10000");
    require(defaults && defaults->valid(), "published service limits");
    for (const auto* invalid : {"", "2,1,1,1,1,1,1,1,100,1,", "1,1,1,1,1,1,1,1,99,1",
                                "1,1,1,1,1,1,1,1,100,0", "1,1,1,1,1,1,1,1,100,01",
                                "1,4294967296,1,1,1,1,1,1,100,1", "1,1,1,1,1,1,1,1,100,10001"})
        require(!ServiceLimits::parse(invalid), "reject malformed or excessive ceilings");

    auto budget = std::make_shared<ServiceBudget>(*defaults);
    Listener first(budget), second(budget), contender(budget);
    auto settings = config(project_a);
    settings.intercept_queue_limit = 64;
    settings.intercept_timeout = 120s;
    settings.idle_timeout = 60s;
    const auto started = first.start(settings);
    require(started && started.status.connection_limit == 128 &&
                started.status.intercept_queue_limit == 64 &&
                started.status.intercept_timeout == 120s && started.status.idle_timeout == 60s,
            "service accepts published partition");
    require(contender.start(settings).error == StartError::resource_failure,
            "duplicate listeners cannot double a reservation");
    const auto third = config(std::string(32, 'c'));
    require(second.start(config(project_b, 1, "127.0.0.1", started.status.port)).error ==
                StartError::port_in_use, "failed bind rolls back reservation");
    require(second.start(third) &&
                contender.start(config(project_b)).error == StartError::resource_failure &&
                contender.status().port == 0, "total limit rejects before binding");
    require(first.stop() == StopOutcome::drained && contender.start(settings),
            "stopped project releases its partition");
}

void capacity_and_forced_stop() {
    Listener listener;
    auto settings = config(project_a);
    settings.connection_limit = 1;
    auto started = listener.start(settings);
    require(static_cast<bool>(started) && started.status.connection_limit == 1,
            "report one-connection limit");
    Client first("127.0.0.1", started.status.port);
    wait_until([&] { return listener.status().active_connections == 1; },
               "first client occupies capacity");
    Client excess("127.0.0.1", started.status.port);
    wait_for_peer_close(excess.socket, "reject excess client");
    std::this_thread::sleep_for(100ms);
    require(listener.status().active_connections == 1,
            "excess client never acquires a project connection slot");
    require(listener.stop(20ms) == StopOutcome::forced,
            "bounded graceful stop forces remaining idle client closed");
    require(listener.status().state == ListenerState::stopped &&
                listener.status().active_connections == 0,
            "forced stop releases project connections");
    wait_for_peer_close(first.socket, "forced stop closes held client");
    first.close();
    excess.close();
    auto restarted = listener.start(config(project_a, 2));
    require(static_cast<bool>(restarted), "restart after forced stop");
    listener.emergency_stop();
}

void emergency_interrupts_drain() {
    Listener listener;
    auto settings = config(project_a);
    settings.idle_timeout = 60s;
    auto started = listener.start(settings);
    require(static_cast<bool>(started), "start emergency drain test");
    Client client("127.0.0.1", started.status.port);
    wait_until([&] { return listener.status().active_connections == 1; },
               "count held client before drain");
    auto stopping = std::async(std::launch::async, [&] { return listener.stop(30s); });
    wait_until([&] { return listener.status().state == ListenerState::draining; },
               "graceful stop begins before emergency command");
    require(stopping.wait_for(100ms) == std::future_status::timeout,
            "graceful stop waits for held client");

    const auto began = std::chrono::steady_clock::now();
    listener.emergency_stop();
    const auto elapsed = std::chrono::steady_clock::now() - began;
    require(stopping.get() == StopOutcome::forced, "emergency command forces active drain");
    require(elapsed < 2s, "emergency command cannot wait the thirty-second grace period");
    require(listener.status().state == ListenerState::stopped &&
                listener.status().active_connections == 0 && listener.status().port == 0,
            "emergency drain leaves no session or bound port");
    wait_for_peer_close(client.socket, "emergency command closes held client");
    client.close();

    settings.generation = 2;
    started = listener.start(settings);
    require(static_cast<bool>(started), "restart after interrupted drain");
    Client next("127.0.0.1", started.status.port);
    wait_until([&] { return listener.status().active_connections == 1; },
               "count next generation client");
    auto draining = std::async(std::launch::async, [&] { return listener.stop(1500ms); });
    wait_until([&] { return listener.status().state == ListenerState::draining; },
               "next generation begins graceful drain");
    require(draining.wait_for(100ms) == std::future_status::timeout,
            "old emergency command cannot interrupt next generation");
    next.close();
    require(draining.get() == StopOutcome::drained, "next generation drains normally");
}

void graceful_close_race() {
    Listener listener;
    for (std::uint64_t generation = 1; generation <= 48; ++generation) {
        auto started = listener.start(config(project_a, generation));
        require(static_cast<bool>(started), "start graceful close race iteration");
        Client client("127.0.0.1", started.status.port);
        wait_until([&] { return listener.status().active_connections == 1; },
                   "count graceful close race client");
        const auto began = std::chrono::steady_clock::now();
        auto stopping = std::async(std::launch::async, [&] { return listener.stop(3000ms); });
        if (generation % 2 == 0)
            wait_until([&] { return listener.status().state == ListenerState::draining; },
                       "graceful close race reaches draining state");
        else
            std::this_thread::yield();
        client.close();
        const auto outcome = stopping.get();
        const auto elapsed = std::chrono::steady_clock::now() - began;
        require(outcome == StopOutcome::drained, "graceful close race drains client");
        require(elapsed < 2000ms,
                "graceful close race cannot wait the full grace period (" +
                    std::to_string(
                        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()) +
                    " ms)");
        require(listener.status().state == ListenerState::stopped &&
                    listener.status().active_connections == 0,
                "graceful close race releases all owned sessions");
    }
}

void connect_stop_race() {
    Listener listener;
    for (std::uint64_t generation = 1; generation <= 16; ++generation) {
        auto started = listener.start(config(project_a, generation));
        require(static_cast<bool>(started), "start race iteration");
        const auto port = started.status.port;
        std::thread connector([port] {
            boost::asio::io_context io;
            tcp::socket socket(io);
            boost::system::error_code ignored;
            socket.connect(tcp::endpoint(boost::asio::ip::address_v4::loopback(), port), ignored);
            if (!ignored)
                boost::asio::write(socket, boost::asio::buffer("X", 1), ignored);
            socket.close(ignored);
        });
        listener.emergency_stop();
        connector.join();
        require(listener.status().state == ListenerState::stopped &&
                    listener.status().active_connections == 0 && listener.status().port == 0,
                "connect/stop race leaves no owned session or bound port");
    }
}

void no_origin_forwarding() {
    boost::asio::io_context origin_io;
    tcp::acceptor origin(origin_io, tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
    bool origin_connected = false;
    origin.async_accept([&](const boost::system::error_code& error, tcp::socket socket) {
        if (!error)
            origin_connected = true;
        boost::system::error_code ignored;
        socket.close(ignored);
    });

    Listener listener;
    auto started = listener.start(config(project_a));
    require(static_cast<bool>(started), "start listener for no-forward check");
    Client client("127.0.0.1", started.status.port);
    const auto request = "GET http://127.0.0.1:" + std::to_string(origin.local_endpoint().port()) +
                         "/ok HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    boost::system::error_code ignored;
    boost::asio::write(client.socket, boost::asio::buffer(request), ignored);
    wait_for_peer_close(client.socket, "request data closes unimplemented proxy connection");
    wait_until([&] { return listener.status().active_connections == 0; },
               "data close releases project connection count");
    origin_io.run_for(250ms);
    require(!origin_connected, "listener never dials origin before auth and forwarding exist");
    client.close();
    listener.emergency_stop();
}

struct RejectingCapture final : mapp::LiveCapture {
    std::atomic<std::size_t> admissions{0};
    std::atomic<std::size_t> later_callbacks{0};

    std::uint64_t start(mapp::LiveExchangeStart) override {
        admissions.fetch_add(1, std::memory_order_relaxed);
        throw std::runtime_error("synthetic durable capture admission failure");
    }
    void origin_negotiated(std::uint64_t, mapp::LiveHopProtocol,
                           std::uint32_t, mapp::LiveNormalization) override {
        later_callbacks.fetch_add(1, std::memory_order_relaxed);
    }
    void request_observed(std::uint64_t, mapp::LiveBody) override {
        later_callbacks.fetch_add(1, std::memory_order_relaxed);
    }
    void request_transmitted(std::uint64_t, mapp::LiveRequest) override {
        later_callbacks.fetch_add(1, std::memory_order_relaxed);
    }
    void response_received(std::uint64_t, mapp::LiveResponse) override {
        later_callbacks.fetch_add(1, std::memory_order_relaxed);
    }
    void response_delivered(std::uint64_t, mapp::LiveResponse) override {
        later_callbacks.fetch_add(1, std::memory_order_relaxed);
    }
    void mark_response_capture_excluded(std::uint64_t) override {
        later_callbacks.fetch_add(1, std::memory_order_relaxed);
    }
    void finish(std::uint64_t, mapp::LiveOutcome, std::optional<double>) override {
        later_callbacks.fetch_add(1, std::memory_order_relaxed);
    }
};

void capture_admission_fails_closed() {
    boost::asio::io_context origin_io;
    tcp::acceptor origin(origin_io, tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
    bool origin_connected = false;
    origin.async_accept([&](const boost::system::error_code& error, tcp::socket socket) {
        if (!error)
            origin_connected = true;
        boost::system::error_code ignored;
        socket.close(ignored);
    });

    const auto port = origin.local_endpoint().port();
    const std::string authority = "127.0.0.1:" + std::to_string(port);
    const std::string token(64, 'a');
    auto settings = config(project_a);
    settings.connection_limit = 16;
    mapp::proxy::AccessConfig access;
    access.project_id = settings.project_id;
    access.generation = settings.generation;
    access.bearer_token = token;
    access.origins.push_back({"127.0.0.1", port});
    settings.forwarding_access = std::move(access);
    auto capture = std::make_shared<RejectingCapture>();
    settings.capture = capture;

    Listener listener(std::make_shared<mapp::proxy::ServiceBudget>());
    const auto started = listener.start(settings);
    require(static_cast<bool>(started), "start listener with failing capture");
    Client client("127.0.0.1", started.status.port);
    const auto request = "GET http://" + authority + "/ok HTTP/1.1\r\nHost: " + authority +
                         "\r\nProxy-Authorization: Bearer " + token +
                         "\r\nConnection: close\r\n\r\n";
    boost::asio::write(client.socket, boost::asio::buffer(request));
    boost::asio::streambuf response_buffer;
    boost::asio::read_until(client.socket, response_buffer, "\r\n");
    std::istream response_stream(&response_buffer);
    std::string status_line;
    std::getline(response_stream, status_line);
    require(status_line.rfind("HTTP/1.1 503 ", 0) == 0,
            "durable capture admission failure returns 503");
    require(capture->admissions.load(std::memory_order_relaxed) == 1,
            "one capture admission attempted");
    require(capture->later_callbacks.load(std::memory_order_relaxed) == 0,
            "failed admission creates no exchange lifecycle");
    const auto status = listener.status();
    require(status.capture_admission_failures == 1 && status.capture_failures == 1 &&
                status.capture_gaps == 0 && status.transfer_failures == 0,
            "failed admission counted exactly once");
    origin_io.run_for(250ms);
    require(!origin_connected, "failed admission never dials origin");
    client.close();
    listener.emergency_stop();
}

void bounded_paused_header_read() {
    boost::asio::io_context origin_io;
    tcp::acceptor origin(origin_io, tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
    const auto port = origin.local_endpoint().port();
    const std::string authority = "127.0.0.1:" + std::to_string(port);
    const std::string token(64, 'b');
    auto settings = config(project_a, 71);
    settings.connection_limit = 16;
    mapp::proxy::AccessConfig access;
    access.project_id = settings.project_id;
    access.generation = settings.generation;
    access.bearer_token = token;
    access.origins.push_back({"127.0.0.1", port});
    settings.forwarding_access = std::move(access);
    mapp::proxy::ScopeConfig scope;
    scope.project_id = settings.project_id;
    scope.generation = settings.generation;
    mapp::proxy::ScopeSelector selector;
    selector.host = "127.0.0.1";
    selector.port = port;
    selector.path_prefix = "/ok";
    selector.method = "GET";
    scope.intercept.rules.push_back({"owned-pause", mapp::proxy::ScopePhase::request,
                                     mapp::proxy::ScopeAction::include, selector});
    settings.scope = std::move(scope);

    Listener listener;
    const auto started = listener.start(settings);
    require(static_cast<bool>(started), "start owned paused request listener " +
                                         std::to_string(static_cast<int>(started.error)));
    require(static_cast<bool>(listener.set_interception(71, true)), "enable owned interception");
    Client client("127.0.0.1", started.status.port);
    const auto sent = "GET http://" + authority + "/ok HTTP/1.1\r\nHost: " + authority +
                      "\r\nProxy-Authorization: Bearer " + token +
                      "\r\nX-Synthetic: fictional-only\r\nConnection: close\r\n\r\n";
    boost::asio::write(client.socket, boost::asio::buffer(sent));
    wait_until([&] { return listener.interceptions().pending.size() == 1; },
               "owned request enters paused queue");
    const auto queued = listener.interceptions().pending.at(0);
    require(queued.revision == 1 && queued.generation == 71,
            "paused item has exact revision and generation");
    const auto preview = listener.read_queued_raw(
        project_a, 71, queued.id, 1, mapp::proxy::QueuedRawRepresentation::staged, 0, 65536);
    require(static_cast<bool>(preview) && preview.total_size == preview.bytes.size() &&
                preview.display_ttl > 0ms && preview.display_ttl <= 30s,
            "bounded staged read with display TTL");
    require(preview.bytes.rfind("GET /ok HTTP/1.1\r\n", 0) == 0 &&
                preview.bytes.find("X-Synthetic: fictional-only") != std::string::npos &&
                preview.bytes.find("Proxy-Authorization") == std::string::npos &&
                preview.bytes.find(token) == std::string::npos,
            "staged header is normalized and omits proxy credential");
    require(listener.read_queued_raw(project_b, 71, queued.id, 1,
                                    mapp::proxy::QueuedRawRepresentation::staged, 0, 8).error ==
                mapp::proxy::QueuedRawError::stale_generation,
            "wrong project cannot read paused item");
    require(listener.read_queued_raw(project_a, 71, queued.id, 2,
                                    mapp::proxy::QueuedRawRepresentation::staged, 0, 8).error ==
                mapp::proxy::QueuedRawError::stale_revision,
            "wrong item revision cannot read paused item");
    require(listener.read_queued_raw(project_a, 71, queued.id, 1,
                                    mapp::proxy::QueuedRawRepresentation::original, 0, 8).error ==
                mapp::proxy::QueuedRawError::unavailable,
            "uncaptured original wire bytes are explicitly unavailable");
    require(listener.read_queued_raw(project_a, 71, queued.id, 1,
                                    mapp::proxy::QueuedRawRepresentation::staged,
                                    preview.total_size + 1, 8).error ==
                mapp::proxy::QueuedRawError::invalid_range,
            "out-of-range slice is rejected");

    auto received = std::async(std::launch::async, [&] {
        tcp::socket upstream(origin_io);
        origin.accept(upstream);
        boost::asio::streambuf header;
        boost::asio::read_until(upstream, header, "\r\n\r\n");
        std::string actual(boost::asio::buffers_begin(header.data()),
                           boost::asio::buffers_end(header.data()));
        const std::string reply = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nOK";
        boost::asio::write(upstream, boost::asio::buffer(reply));
        return actual;
    });
    require(static_cast<bool>(listener.decide_interception(
                71, queued.id, mapp::proxy::InterceptDecision::forward)),
            "forward approved paused request");
    require(received.wait_for(5s) == std::future_status::ready,
            "owned origin receives approved request");
    require(received.get() == preview.bytes, "preview equals actual forwarded header bytes");
    require(listener.read_queued_raw(project_a, 71, queued.id, 1,
                                    mapp::proxy::QueuedRawRepresentation::staged, 0, 8).error ==
                mapp::proxy::QueuedRawError::not_found,
            "decision invalidates queued raw view");
    client.close();
    listener.emergency_stop();
}

} // namespace

int main() {
    try {
        invalid_configurations();
        chosen_port_and_collision();
        project_ownership_and_drain();
        ipv6_and_idle_limit();
        ipv6_chosen_port_and_collision();
        service_partitions();
        capacity_and_forced_stop();
        emergency_interrupts_drain();
        graceful_close_race();
        connect_stop_race();
        no_origin_forwarding();
        capture_admission_fails_closed();
        bounded_paused_header_read();
        std::cout << "IPv4/IPv6 listeners, ownership, drain, collision, limits, and capture "
                     "admission passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
