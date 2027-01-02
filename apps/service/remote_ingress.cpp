#include "remote_ingress.hpp"
#include "client_auth.hpp"
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <openssl/ssl.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <fcntl.h>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <limits>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace mapp::service {
namespace {
namespace net = boost::asio;
namespace ssl = boost::asio::ssl;
using tcp = net::ip::tcp;
using Error = boost::system::error_code;
using namespace std::chrono_literals;
constexpr std::size_t transfer_buffer = 16 * 1024;
void saturate(std::atomic<std::size_t>& value) noexcept {
    auto prior = value.load(std::memory_order_relaxed);
    while (prior != std::numeric_limits<std::size_t>::max() &&
           !value.compare_exchange_weak(prior, prior + 1,
                                        std::memory_order_relaxed)) {}
}
bool valid_server_leaf(std::string_view pem) {
    std::unique_ptr<BIO, decltype(&BIO_free)> source(
        BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())), BIO_free);
    if (!source) return false;
    std::unique_ptr<X509, decltype(&X509_free)> leaf(
        PEM_read_bio_X509(source.get(), nullptr, nullptr, nullptr), X509_free);
    if (!leaf || X509_cmp_current_time(X509_get0_notBefore(leaf.get())) != -1 ||
        X509_cmp_current_time(X509_get0_notAfter(leaf.get())) != 1 ||
        X509_check_host(leaf.get(), "localhost", 9,
                        X509_CHECK_FLAG_NEVER_CHECK_SUBJECT, nullptr) != 1 ||
        X509_check_ip_asc(leaf.get(), "127.0.0.1", 0) != 1)
        return false;
    for (const int nid : {NID_basic_constraints, NID_key_usage, NID_ext_key_usage,
                          NID_subject_alt_name}) {
        int count = 0;
        for (int index = 0; index < X509_get_ext_count(leaf.get()); ++index)
            if (OBJ_obj2nid(X509_EXTENSION_get_object(X509_get_ext(leaf.get(), index))) == nid)
                ++count;
        if (count != 1) return false;
    }
    std::unique_ptr<BASIC_CONSTRAINTS, decltype(&BASIC_CONSTRAINTS_free)> constraints(
        static_cast<BASIC_CONSTRAINTS*>(X509_get_ext_d2i(
            leaf.get(), NID_basic_constraints, nullptr, nullptr)), BASIC_CONSTRAINTS_free);
    std::unique_ptr<ASN1_BIT_STRING, decltype(&ASN1_BIT_STRING_free)> usage(
        static_cast<ASN1_BIT_STRING*>(X509_get_ext_d2i(
            leaf.get(), NID_key_usage, nullptr, nullptr)), ASN1_BIT_STRING_free);
    std::unique_ptr<EXTENDED_KEY_USAGE, decltype(&EXTENDED_KEY_USAGE_free)> extended(
        static_cast<EXTENDED_KEY_USAGE*>(X509_get_ext_d2i(
            leaf.get(), NID_ext_key_usage, nullptr, nullptr)), EXTENDED_KEY_USAGE_free);
    if (!constraints || constraints->ca || !usage ||
        ASN1_BIT_STRING_get_bit(usage.get(), 0) != 1 || !extended) return false;
    for (int index = 0; index < sk_ASN1_OBJECT_num(extended.get()); ++index)
        if (OBJ_obj2nid(sk_ASN1_OBJECT_value(extended.get(), index)) == NID_server_auth)
            return true;
    return false;
}
int select_http11(SSL*, const unsigned char** output, unsigned char* size,
                  const unsigned char* offered, unsigned int length, void*) {
    for (unsigned int at = 0; at < length;) {
        const auto count = offered[at++];
        if (count == 0 || count > length - at) return SSL_TLSEXT_ERR_ALERT_FATAL;
        if (count == 8 && std::string_view(
                reinterpret_cast<const char*>(offered + at), count) == "http/1.1") {
            *output = offered + at; *size = count; return SSL_TLSEXT_ERR_OK;
        }
        at += count;
    }
    return SSL_TLSEXT_ERR_ALERT_FATAL;
}
} // namespace

struct RemoteIngress::Impl {
    struct Connection : std::enable_shared_from_this<Connection> {
        Impl& owner;
        std::uint64_t id;
        ssl::stream<tcp::socket> tls;
        tcp::socket backend;
        net::steady_timer timer;
        std::array<char, transfer_buffer> request{};
        std::array<char, transfer_buffer> response{};
        std::shared_ptr<const proxy::RemoteClientPrincipal> principal;
        std::chrono::steady_clock::time_point deadline =
            std::chrono::steady_clock::now() + 3s;
        bool closed = false;
        bool bridged = false;

        Connection(Impl& ingress, std::uint64_t serial, tcp::socket socket)
            : owner(ingress), id(serial), tls(std::move(socket), *ingress.context),
              backend(ingress.io), timer(ingress.io) {}
        void start() {
            tick();
            auto self = shared_from_this();
            tls.async_handshake(ssl::stream_base::server,
                [self](const Error& error) { self->on_handshake(error); });
        }
        void tick() {
            if (closed) return;
            timer.expires_after(100ms);
            auto self = shared_from_this();
            timer.async_wait([self](const Error& error) {
                if (error || self->closed) return;
                if ((!self->principal && std::chrono::steady_clock::now() >= self->deadline) ||
                    (self->principal && !self->principal->current())) {
                    if (self->principal) saturate(self->owner.current_closures);
                    else saturate(self->owner.tls_denials);
                    self->close(); return;
                }
                self->tick();
            });
        }
        void on_handshake(const Error& error) {
            if (closed || error || SSL_get_verify_result(tls.native_handle()) != X509_V_OK ||
                SSL_session_reused(tls.native_handle()) != 0) {
                saturate(owner.tls_denials); close(); return;
            }
            const unsigned char* selected = nullptr;
            unsigned int size = 0;
            SSL_get0_alpn_selected(tls.native_handle(), &selected, &size);
            if (size != 0 && (size != 8 || std::string_view(
                    reinterpret_cast<const char*>(selected), size) != "http/1.1")) {
                saturate(owner.tls_denials); close(); return;
            }
            auto* leaf = SSL_get0_peer_certificate(tls.native_handle());
            auto* chain = SSL_get0_verified_chain(tls.native_handle());
            if (!leaf || !chain) { saturate(owner.identity_denials); close(); return; }
            principal = owner.registry->principal_for(leaf, chain, owner.project_id);
            if (!principal || !principal->current()) {
                saturate(owner.identity_denials); close(); return;
            }
            if (!pair_and_admit()) { saturate(owner.handoff_denials); close(); return; }
            bridged = true;
            --owner.pending_handshakes;
            ++owner.active_bridges;
            read_client();
            read_backend();
        }
        bool pair_and_admit() {
            try {
                // One-use acceptor. Compare both endpoints before transferring
                // the accepted fd; a foreign loopback race only causes denial.
                tcp::acceptor pair(owner.io);
                pair.open(tcp::v4());
                pair.bind(tcp::endpoint(net::ip::address_v4::loopback(), 0));
                pair.listen(2);
                tcp::socket connector(owner.io);
                connector.connect(pair.local_endpoint());
                tcp::socket accepted(owner.io);
                pair.accept(accepted);
                const auto exact = connector.remote_endpoint() == accepted.local_endpoint() &&
                                   connector.local_endpoint() == accepted.remote_endpoint() &&
                                   accepted.remote_endpoint().address().is_loopback();
                pair.close();
                if (!exact) return false;
                const int fd = ::fcntl(accepted.native_handle(), F_DUPFD_CLOEXEC, 0);
                if (fd < 0 || !owner.listener.admit_authenticated(fd, principal)) return false;
                backend = std::move(connector);
                return true;
            } catch (...) { return false; }
        }
        void read_client() {
            if (closed) return;
            auto self = shared_from_this();
            tls.async_read_some(net::buffer(request),
                [self](const Error& error, std::size_t size) {
                    if (error || size == 0 || !self->principal->current()) {
                        self->close(); return;
                    }
                    net::async_write(self->backend, net::buffer(self->request.data(), size),
                        [self](const Error& written, std::size_t) {
                            if (written || !self->principal->current()) self->close();
                            else self->read_client();
                        });
                });
        }
        void read_backend() {
            if (closed) return;
            auto self = shared_from_this();
            backend.async_read_some(net::buffer(response),
                [self](const Error& error, std::size_t size) {
                    if (error || size == 0 || !self->principal->current()) {
                        self->close(); return;
                    }
                    net::async_write(self->tls, net::buffer(self->response.data(), size),
                        [self](const Error& written, std::size_t) {
                            if (written || !self->principal->current()) self->close();
                            else self->read_backend();
                        });
                });
        }
        void close() {
            if (closed) return;
            closed = true;
            if (bridged) --owner.active_bridges;
            else --owner.pending_handshakes;
            Error ignored;
            timer.cancel();
            tls.next_layer().cancel(ignored);
            tls.next_layer().shutdown(tcp::socket::shutdown_both, ignored);
            tls.next_layer().close(ignored);
            backend.cancel(ignored);
            backend.shutdown(tcp::socket::shutdown_both, ignored);
            backend.close(ignored);
            owner.connections.erase(id);
        }
    };

    Impl(std::shared_ptr<ClientAuthRegistry> clients, proxy::Listener& product)
        : registry(std::move(clients)), listener(product), acceptor(io) {}
    std::shared_ptr<ClientAuthRegistry> registry;
    proxy::Listener& listener;
    net::io_context io;
    std::unique_ptr<ssl::context> context;
    tcp::acceptor acceptor;
    std::thread worker;
    std::mutex lifecycle;
    std::map<std::uint64_t, std::shared_ptr<Connection>> connections;
    std::string project_id;
    std::uint64_t generation = 0;
    std::uint64_t next_id = 0;
    std::atomic<std::uint16_t> bound_port{0};
    std::atomic<bool> started{false};
    std::atomic<std::size_t> pending_handshakes{0};
    std::atomic<std::size_t> active_bridges{0};
    std::atomic<std::size_t> tls_denials{0};
    std::atomic<std::size_t> identity_denials{0};
    std::atomic<std::size_t> handoff_denials{0};
    std::atomic<std::size_t> capacity_denials{0};
    std::atomic<std::size_t> current_closures{0};
    std::atomic<std::size_t> worker_faults{0};

    void fault_close() noexcept {
        started.store(false);
        bound_port.store(0);
        Error ignored;
        acceptor.close(ignored);
        while (!connections.empty()) connections.begin()->second->close();
        saturate(worker_faults);
    }

    void accept_next() {
        acceptor.async_accept([this](const Error& error, tcp::socket socket) {
            if (!error && started.load()) {
                const auto status = listener.status();
                if (status.state == proxy::ListenerState::running &&
                    status.project_id == project_id && status.generation == generation &&
                    status.connection_limit != 0 &&
                    connections.size() < status.connection_limit) {
                    auto item = std::make_shared<Connection>(*this, ++next_id, std::move(socket));
                    connections.emplace(item->id, item);
                    ++pending_handshakes;
                    item->start();
                } else {
                    saturate(capacity_denials);
                    Error ignored; socket.close(ignored);
                }
            }
            if (started.load() && acceptor.is_open()) accept_next();
        });
    }
    bool start(std::string id, std::uint64_t selected_generation,
               std::string_view address, std::uint16_t port) {
        std::lock_guard guard(lifecycle);
        if (started.load() || worker.joinable() || !registry || !registry->ready() ||
            id.empty() || selected_generation == 0 || address != "127.0.0.1")
            return false;
        const auto status = listener.status();
        if (status.state != proxy::ListenerState::running ||
            status.project_id != id || status.generation != selected_generation ||
            status.port != 0 || status.connection_limit == 0) return false;
        const auto certificate = registry->server_cert_pem();
        const auto key = registry->server_key_pem();
        const auto ca = registry->inbound_ca_pem();
        if (!certificate || !key || !ca || !valid_server_leaf(*certificate)) return false;
        try {
            io.restart();
            context = std::make_unique<ssl::context>(ssl::context::tls_server);
            context->set_options(ssl::context::default_workarounds |
                                ssl::context::no_sslv2 | ssl::context::no_sslv3 |
                                ssl::context::no_tlsv1 | ssl::context::no_tlsv1_1);
            SSL_CTX_set_min_proto_version(context->native_handle(), TLS1_2_VERSION);
            SSL_CTX_set_session_cache_mode(context->native_handle(), SSL_SESS_CACHE_OFF);
            SSL_CTX_set_options(context->native_handle(), SSL_OP_NO_TICKET);
            SSL_CTX_set_num_tickets(context->native_handle(), 0);
            SSL_CTX_set_max_early_data(context->native_handle(), 0);
            SSL_CTX_set_verify_depth(context->native_handle(), 4);
            SSL_CTX_set_alpn_select_cb(context->native_handle(), select_http11, nullptr);
            context->use_certificate_chain(net::buffer(*certificate));
            context->use_private_key(net::buffer(*key), ssl::context::pem);
            context->add_certificate_authority(net::buffer(*ca));
            if (SSL_CTX_check_private_key(context->native_handle()) != 1) return false;
            context->set_verify_mode(ssl::verify_peer | ssl::verify_fail_if_no_peer_cert);
            acceptor.open(tcp::v4());
            acceptor.set_option(net::socket_base::reuse_address(false));
            acceptor.bind(tcp::endpoint(net::ip::address_v4::loopback(), port));
            acceptor.listen(16);
            project_id = std::move(id);
            generation = selected_generation;
            bound_port.store(acceptor.local_endpoint().port());
            started.store(true);
            accept_next();
            worker = std::thread([this] {
                try {
                    io.run();
                    if (started.load()) fault_close();
                } catch (...) { fault_close(); }
            });
            return true;
        } catch (...) {
            Error ignored; acceptor.close(ignored);
            started.store(false);
            bound_port.store(0);
            io.restart();
            io.poll(); // Drain a cancelled accept before a later Start.
            context.reset();
            return false;
        }
    }
    bool close_client(std::string_view identity) noexcept {
        try {
            std::lock_guard guard(lifecycle);
            if (!started.load()) {
                // A worker fault clears `started` before closing its outer
                // bridges. Revoke must not acknowledge that intermediate
                // state as a completed close barrier.
                if (worker.joinable()) worker.join();
                return connections.empty();
            }
            auto done = std::make_shared<std::promise<void>>();
            auto result = done->get_future();
            const std::string id(identity);
            net::post(io, [this, done, id] {
                std::vector<std::shared_ptr<Connection>> found;
                for (const auto& [serial, item] : connections)
                    if (item->principal && item->principal->client_id() == id)
                        found.push_back(item);
                for (const auto& item : found) {
                    saturate(current_closures);
                    item->close();
                }
                done->set_value();
            });
            return result.wait_for(5s) == std::future_status::ready;
        } catch (...) { return false; }
    }
    void stop() noexcept {
        std::lock_guard guard(lifecycle);
        if (!started.load() && !worker.joinable()) return;
        started.store(false);
        net::post(io, [this] {
            Error ignored; acceptor.close(ignored);
            std::vector<std::shared_ptr<Connection>> active;
            for (const auto& [id, item] : connections) active.push_back(item);
            for (const auto& item : active) item->close();
        });
        if (worker.joinable()) worker.join();
        context.reset();
        bound_port.store(0);
    }
    RemoteIngressStatus status() const noexcept {
        return {bound_port.load(), pending_handshakes.load(), active_bridges.load(),
                tls_denials.load(), identity_denials.load(), handoff_denials.load(),
                capacity_denials.load(), current_closures.load(), worker_faults.load()};
    }
};

RemoteIngress::RemoteIngress(std::shared_ptr<ClientAuthRegistry> clients,
                             proxy::Listener& listener)
    : impl_(std::make_unique<Impl>(std::move(clients), listener)) {}
RemoteIngress::~RemoteIngress() { stop(); }
bool RemoteIngress::start(std::string project_id, std::uint64_t generation,
                          std::string bind_address, std::uint16_t port) {
    return impl_->start(std::move(project_id), generation, bind_address, port);
}
std::uint16_t RemoteIngress::port() const noexcept { return impl_->bound_port.load(); }
RemoteIngressStatus RemoteIngress::status() const noexcept { return impl_->status(); }
bool RemoteIngress::close_client(std::string_view client_id) noexcept {
    return impl_->close_client(client_id);
}
void RemoteIngress::stop() noexcept { impl_->stop(); }
} // namespace mapp::service
