#include "mapp/proxy/listener.hpp"

#include <boost/asio.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <exception>
#include <future>
#include <mutex>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#include <winsock2.h>
#endif

namespace mapp::proxy {
namespace {
namespace asio = boost::asio;
using tcp = asio::ip::tcp;
using ErrorCode = boost::system::error_code;
static_assert(std::is_nothrow_move_constructible_v<ListenerStatus>);

bool valid_project_id(const std::string& id) {
    return id.size() == 32 && std::all_of(id.begin(), id.end(), [](unsigned char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

bool valid_limits(const ListenerConfig& config) {
    return config.connection_limit > 0 && config.connection_limit <= 4096 &&
           config.idle_timeout >= std::chrono::milliseconds{1} &&
           config.idle_timeout <= std::chrono::seconds{60};
}

struct Run;

struct Session : std::enable_shared_from_this<Session> {
    std::weak_ptr<Run> owner;
    // A delayed callback retains the identity of the accepted socket even
    // after the Listener restarts for another project or generation.
    const std::string project_id;
    const std::uint64_t generation;
    std::size_t id;
    tcp::socket socket;
    asio::steady_timer timer;
    std::array<char, 1> first_byte{};
    bool closed = false;

    Session(std::shared_ptr<Run> run, std::size_t session_id, tcp::socket accepted,
            std::chrono::milliseconds idle_timeout);
    void start();
    void close();
};

struct Run : std::enable_shared_from_this<Run> {
    asio::io_context context{1};
    tcp::acceptor acceptor{context};
    asio::executor_work_guard<asio::io_context::executor_type> work{asio::make_work_guard(context)};
    std::thread worker;
    std::unordered_map<std::size_t, std::shared_ptr<Session>> sessions;
    std::size_t next_session_id = 1;
    bool accepting = true; // accessed only by the io_context worker
    const std::string project_id;
    const std::uint64_t generation;
    std::size_t connection_limit;
    std::chrono::milliseconds idle_timeout;
    std::atomic<std::size_t> active{0};
    std::atomic<bool> worker_failed{false};
    std::atomic<bool> worker_finished{false};
    std::mutex active_mutex;
    std::condition_variable active_changed;
    bool emergency_requested = false; // protected by active_mutex

    explicit Run(const ListenerConfig& config)
        : project_id(config.project_id), generation(config.generation),
          connection_limit(config.connection_limit), idle_timeout(config.idle_timeout) {}

    ~Run() {
        context.stop();
        if (worker.joinable())
            worker.join();
    }

    void accept_next() {
        if (!accepting || !acceptor.is_open())
            return;
        std::weak_ptr<Run> owner = shared_from_this();
        acceptor.async_accept([owner](const ErrorCode& error, tcp::socket socket) {
            auto self = owner.lock();
            if (!self)
                return;
            if (error && self->accepting)
                self->fail_accept();
            if (!error) {
                if (!self->accepting ||
                    self->active.load(std::memory_order_relaxed) >= self->connection_limit) {
                    ErrorCode ignored;
                    socket.close(ignored);
                } else {
                    auto id = self->next_session_id++;
                    auto session =
                        std::make_shared<Session>(self, id, std::move(socket), self->idle_timeout);
                    self->sessions.emplace(id, session);
                    self->active.fetch_add(1, std::memory_order_release);
                    session->start();
                }
            }
            if (self->accepting && self->acceptor.is_open())
                self->accept_next();
        });
    }

    void remove_session(std::size_t id) {
        if (sessions.erase(id) == 0)
            return;
        {
            std::lock_guard active_lock(active_mutex);
            active.fetch_sub(1, std::memory_order_acq_rel);
        }
        active_changed.notify_all();
    }

    void close_acceptor() {
        accepting = false;
        ErrorCode ignored;
        acceptor.cancel(ignored);
        acceptor.close(ignored);
    }

    void fail_accept() {
        // A persistent socket/resource error must not become a tight retry
        // loop or leave status reporting a healthy listener with no ingress.
        close_acceptor();
        {
            std::lock_guard active_lock(active_mutex);
            worker_failed.store(true, std::memory_order_release);
        }
        active_changed.notify_all();
        close_sessions();
        work.reset();
    }

    void close_sessions() {
        while (!sessions.empty()) {
            auto session = sessions.begin()->second;
            session->close();
        }
    }

    template <class Function> bool on_worker(Function&& function) noexcept {
        try {
            if (worker_failed.load(std::memory_order_acquire) ||
                worker_finished.load(std::memory_order_acquire))
                return false;
            std::promise<void> done;
            auto result = done.get_future();
            std::weak_ptr<Run> owner = shared_from_this();
            asio::post(context, [owner, task = std::forward<Function>(function),
                                 done = std::move(done)]() mutable {
                try {
                    if (auto self = owner.lock())
                        task(*self);
                    done.set_value();
                } catch (...) {
                    done.set_exception(std::current_exception());
                }
            });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
            while (result.wait_for(std::chrono::milliseconds{50}) != std::future_status::ready) {
                if (worker_failed.load(std::memory_order_acquire) ||
                    worker_finished.load(std::memory_order_acquire) ||
                    std::chrono::steady_clock::now() >= deadline)
                    return false;
            }
            result.get();
            return true;
        } catch (...) {
            return false;
        }
    }
};

Session::Session(std::shared_ptr<Run> run, std::size_t session_id, tcp::socket accepted,
                 std::chrono::milliseconds idle_timeout)
    : owner(run), project_id(run->project_id), generation(run->generation), id(session_id),
      socket(std::move(accepted)), timer(socket.get_executor()) {
    timer.expires_after(idle_timeout);
}

void Session::start() {
    auto self = shared_from_this();
    timer.async_wait([self](const ErrorCode& error) {
        if (!error)
            self->close();
    });
    // This milestone never interprets or forwards client bytes. A configured
    // loopback client can connect for lifecycle tests, but any data closes it.
    socket.async_read_some(asio::buffer(first_byte),
                           [self](const ErrorCode&, std::size_t) { self->close(); });
}

void Session::close() {
    if (closed)
        return;
    closed = true;
    ErrorCode ignored;
    try {
        timer.cancel();
    } catch (...) {
        // Socket close below is still required if timer cancellation fails.
    }
    socket.cancel(ignored);
    socket.shutdown(tcp::socket::shutdown_both, ignored);
    socket.close(ignored);
    if (auto run = owner.lock())
        run->remove_session(id);
}
} // namespace

struct Listener::Impl {
    std::mutex operations;
    mutable std::mutex state_mutex;
    std::shared_ptr<Run> run;
    ListenerStatus snapshot;
};

Listener::Listener() : impl_(std::make_unique<Impl>()) {}

Listener::~Listener() noexcept {
    try {
        emergency_stop();
    } catch (...) {
        // Last-resort teardown after an unexpected control-path exception.
        // Destruction requires no concurrent caller to use this Listener.
        try {
            auto run = impl_->run;
            if (run) {
                run->context.stop();
                run->work.reset();
                if (run->worker.joinable())
                    run->worker.join();
                run->close_acceptor();
                run->close_sessions();
            }
        } catch (...) {
            // Owned sockets still close when Run is destroyed.
        }
    }
}

StartResult Listener::start(const ListenerConfig& config) {
    std::lock_guard operation_lock(impl_->operations);
    {
        std::lock_guard state_lock(impl_->state_mutex);
        if (impl_->run) {
            auto current = impl_->snapshot;
            current.active_connections = impl_->run->active.load(std::memory_order_acquire);
            if (impl_->run->worker_failed.load(std::memory_order_acquire) ||
                impl_->run->worker_finished.load(std::memory_order_acquire)) {
                current.state = ListenerState::faulted;
                current.port = 0;
                return {StartError::worker_failed, current};
            }
            return {StartError::already_running, current};
        }
    }
    const auto failed = [this](StartError error) { return StartResult{error, status()}; };
    if (!valid_project_id(config.project_id))
        return failed(StartError::invalid_project_id);
    if (config.generation == 0)
        return failed(StartError::invalid_generation);
    if (!valid_limits(config))
        return failed(StartError::invalid_limits);

    ErrorCode error;
    const auto address = asio::ip::make_address(config.bind_address, error);
    if (error)
        return failed(StartError::invalid_address);
    // Some native parsers accept an IPv4 address with a port suffix or a
    // shortened spelling. Keep the port in its separate config field and
    // require canonical text for IPv4 and any loopback address we may bind.
    if (address.is_v4() || address.is_loopback()) {
        try {
            if (address.to_string() != config.bind_address)
                return failed(StartError::invalid_address);
        } catch (...) {
            return failed(StartError::resource_failure);
        }
    }
    // IPv4-mapped IPv6 and wildcard addresses are not loopback under this
    // check. Remote ingress needs authentication and a destination policy.
    if (!address.is_loopback())
        return failed(StartError::remote_auth_unavailable);

    std::shared_ptr<Run> run;
    try {
        run = std::make_shared<Run>(config);
    } catch (...) {
        return failed(StartError::resource_failure);
    }
    const tcp::endpoint endpoint(address, config.port);
    run->acceptor.open(endpoint.protocol(), error);
    if (error)
        return failed(StartError::bind_failed);
#ifdef _WIN32
    const int exclusive = 1;
    if (::setsockopt(run->acceptor.native_handle(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                     reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0)
        return failed(StartError::bind_failed);
#else
    run->acceptor.set_option(asio::socket_base::reuse_address(true), error);
    if (error)
        return failed(StartError::bind_failed);
#endif
    run->acceptor.bind(endpoint, error);
    if (error) {
        bool occupied = error == asio::error::address_in_use;
#ifdef _WIN32
        // Winsock may report WSAEACCES when an exclusive listener already owns
        // the requested fixed port, instead of WSAEADDRINUSE.
        occupied = occupied || (config.port != 0 && error == asio::error::access_denied);
#endif
        return failed(occupied ? StartError::port_in_use : StartError::bind_failed);
    }
    const auto backlog = static_cast<int>(
        std::min(config.connection_limit,
                 static_cast<std::size_t>(asio::socket_base::max_listen_connections)));
    run->acceptor.listen(backlog, error);
    if (error)
        return failed(StartError::bind_failed);
    const auto actual = run->acceptor.local_endpoint(error);
    if (error)
        return failed(StartError::bind_failed);
    try {
        ListenerStatus started;
        started.state = ListenerState::running;
        started.project_id = config.project_id;
        started.generation = config.generation;
        started.bind_address = actual.address().to_string();
        started.requested_port = config.port;
        started.port = actual.port();
        started.connection_limit = config.connection_limit;
        started.idle_timeout = config.idle_timeout;
        run->accept_next();
        {
            std::lock_guard state_lock(impl_->state_mutex);
            impl_->snapshot = started;
            impl_->run = run;
        }
        run->worker = std::thread([run] {
            try {
                run->context.run();
            } catch (...) {
                run->close_acceptor();
                try {
                    run->close_sessions();
                } catch (...) {
                    // stop() performs a final cleanup after the worker exits.
                }
                run->work.reset();
                {
                    std::lock_guard active_lock(run->active_mutex);
                    run->worker_failed.store(true, std::memory_order_release);
                }
                run->active_changed.notify_all();
                run->context.stop();
            }
            {
                std::lock_guard active_lock(run->active_mutex);
                run->worker_finished.store(true, std::memory_order_release);
            }
            run->active_changed.notify_all();
        });
        return {StartError::none, std::move(started)};
    } catch (...) {
        run->close_acceptor();
        // No worker was launched. Drain any cancelled accept handler here
        // before clearing the published run and status.
        run->work.reset();
        run->context.run();
        std::lock_guard state_lock(impl_->state_mutex);
        impl_->run.reset();
        impl_->snapshot = {};
        return {StartError::resource_failure, impl_->snapshot};
    }
}

ListenerStatus Listener::status() const {
    std::lock_guard state_lock(impl_->state_mutex);
    auto result = impl_->snapshot;
    if (impl_->run) {
        result.active_connections = impl_->run->active.load(std::memory_order_acquire);
        if (result.state == ListenerState::running &&
            (impl_->run->worker_failed.load(std::memory_order_acquire) ||
             impl_->run->worker_finished.load(std::memory_order_acquire))) {
            result.state = ListenerState::faulted;
            result.port = 0;
        }
    }
    return result;
}

StopOutcome Listener::stop(std::chrono::milliseconds grace) {
    std::lock_guard operation_lock(impl_->operations);
    std::shared_ptr<Run> run;
    {
        std::lock_guard state_lock(impl_->state_mutex);
        run = impl_->run;
        if (!run)
            return StopOutcome::already_stopped;
        impl_->snapshot.state = ListenerState::draining;
    }
    const auto finish = [this, &run](StopOutcome outcome, bool failed_worker) {
        if (failed_worker)
            run->context.stop();
        run->work.reset();
        if (run->worker.joinable())
            run->worker.join();
        // The worker is no longer touching its sockets or session map.
        run->close_acceptor();
        run->close_sessions();
        std::lock_guard state_lock(impl_->state_mutex);
        impl_->snapshot.state = ListenerState::stopped;
        impl_->snapshot.active_connections = 0;
        impl_->snapshot.port = 0;
        impl_->run.reset();
        return outcome;
    };
    if (!run->on_worker([](Run& owned) { owned.close_acceptor(); }))
        return finish(StopOutcome::forced, true);
    grace = std::clamp(grace, std::chrono::milliseconds{0}, std::chrono::milliseconds{30000});
    {
        std::unique_lock active_lock(run->active_mutex);
        run->active_changed.wait_for(active_lock, grace, [&] {
            return run->emergency_requested || run->active.load(std::memory_order_acquire) == 0 ||
                   run->worker_failed.load(std::memory_order_acquire) ||
                   run->worker_finished.load(std::memory_order_acquire);
        });
    }
    if (run->worker_failed.load(std::memory_order_acquire) ||
        run->worker_finished.load(std::memory_order_acquire))
        return finish(StopOutcome::forced, true);
    const bool forced = run->active.load(std::memory_order_acquire) != 0;
    if (forced && !run->on_worker([](Run& owned) { owned.close_sessions(); }))
        return finish(StopOutcome::forced, true);
    // finish() drops the work guard, then joins after cancelled I/O drains.
    return finish(forced ? StopOutcome::forced : StopOutcome::drained, false);
}

void Listener::emergency_stop() {
    std::shared_ptr<Run> run;
    {
        std::lock_guard state_lock(impl_->state_mutex);
        run = impl_->run;
    }
    if (run) {
        // Wake a graceful stop before waiting for its control-method lock.
        // Keep socket closure and worker teardown in the serialized stop path.
        {
            std::lock_guard active_lock(run->active_mutex);
            run->emergency_requested = true;
        }
        run->active_changed.notify_all();
    }
    (void)stop(std::chrono::milliseconds{0});
}
} // namespace mapp::proxy
