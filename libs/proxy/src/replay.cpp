#include "mapp/proxy/replay.hpp"
#include "h2_wire.hpp"

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include <array>
#include <memory>
#include <optional>
#include <string_view>

#include <openssl/ssl.h>

namespace mapp::proxy {
namespace {
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace ssl = asio::ssl;
using tcp = asio::ip::tcp;
using ErrorCode = boost::system::error_code;

template <class Stream>
ReplayWireResult read_response(Stream& stream, beast::flat_buffer& buffer, bool head) {
    http::response_parser<http::buffer_body> parser;
    parser.header_limit(64 * 1024);
    parser.body_limit(128 * 1024 * 1024);
    parser.skip(head);
    ErrorCode error;
    http::read_header(stream, buffer, parser, error);
    if (error) return {ReplayWireResult::Error::transport, 0};
    const auto status = static_cast<int>(parser.get().result_int());
    std::array<char, 16 * 1024> chunk{};
    while (!parser.is_done()) {
        parser.get().body().data = chunk.data();
        parser.get().body().size = chunk.size();
        http::read_some(stream, buffer, parser, error);
        if (error == http::error::need_buffer) error.clear();
        if (error) return {ReplayWireResult::Error::transport, status};
    }
    return {ReplayWireResult::Error::none, status};
}

template <class Stream>
ReplayWireResult write_request(Stream& stream, const ReplayPermit& permit,
                              std::string body, beast::flat_buffer& buffer) {
    http::request<http::string_body> request;
    request.version(11);
    request.method_string(permit.method);
    request.target(permit.target);
    for (const auto& header : permit.headers)
        request.insert(header.name, header.value);
    if (permit.scheme == "http")
        request.insert(http::field::proxy_authorization, "Bearer " + permit.token);
    request.body() = std::move(body);
    ErrorCode error;
    http::write(stream, request, error);
    if (error) return {ReplayWireResult::Error::transport, 0};
    return read_response(stream, buffer, permit.method == "HEAD");
}

ReplayWireResult classify(const ErrorCode& error) {
    if (error == beast::error::timeout || error == asio::error::timed_out)
        return {ReplayWireResult::Error::timeout, 0};
    return {ReplayWireResult::Error::transport, 0};
}

ReplayWireResult send_h2(const ReplayPermit& permit, std::string_view bind_address,
                         std::uint16_t port, const std::filesystem::path& inspection_ca,
                         std::chrono::milliseconds timeout, std::stop_token stop) {
    try {
        asio::io_context io;
        beast::tcp_stream outer(io);
        ErrorCode error;
        const auto address = asio::ip::make_address(bind_address, error);
        if (error || !address.is_loopback())
            return {ReplayWireResult::Error::refused, 0};
        outer.expires_after(timeout);
        outer.connect(tcp::endpoint(address, port), error);
        if (error) return classify(error);
        if (stop.stop_requested()) return {ReplayWireResult::Error::cancelled, 0};
        http::request<http::empty_body> connect;
        connect.version(11);
        connect.method(http::verb::connect);
        connect.target(permit.host);
        connect.set(http::field::host, permit.host);
        connect.set(http::field::proxy_authorization, "Bearer " + permit.token);
        http::write(outer, connect, error);
        if (error) return classify(error);
        beast::flat_buffer buffer;
        http::response_parser<http::empty_body> established;
        established.header_limit(64 * 1024);
        http::read_header(outer, buffer, established, error);
        if (error) return classify(error);
        if (established.get().result() != http::status::ok)
            return {ReplayWireResult::Error::refused,
                    static_cast<int>(established.get().result_int())};
        auto socket = std::make_shared<tcp::socket>(std::move(outer.socket()));
        ssl::context context(ssl::context::tls_client);
        if (SSL_CTX_set_min_proto_version(context.native_handle(), TLS1_2_VERSION) != 1)
            return {ReplayWireResult::Error::trust_failed, 0};
        context.load_verify_file(inspection_ca.string(), error);
        if (error) return {ReplayWireResult::Error::trust_failed, 0};
        context.set_verify_mode(ssl::verify_peer);
        auto tls = std::make_shared<detail::H2Wire::TlsStream>(*socket, context);
        if (SSL_set1_host(tls->native_handle(), "localhost") != 1 ||
            SSL_set_tlsext_host_name(tls->native_handle(), "localhost") != 1)
            return {ReplayWireResult::Error::trust_failed, 0};
        static constexpr unsigned char h2[] = {2, 'h', '2'};
        if (SSL_set_alpn_protos(tls->native_handle(), h2, sizeof(h2)) != 0)
            return {ReplayWireResult::Error::trust_failed, 0};
        asio::steady_timer deadline(io);
        bool handshake_done = false;
        bool timed_out = false;
        deadline.expires_after(timeout);
        deadline.async_wait([&](const ErrorCode& timer_error) {
            if (!timer_error && !handshake_done) {
                timed_out = true;
                ErrorCode ignored;
                socket->close(ignored);
            }
        });
        tls->async_handshake(ssl::stream_base::client, [&](const ErrorCode& result) {
            handshake_done = true;
            error = result;
            deadline.cancel();
        });
        io.run();
        if (timed_out) return {ReplayWireResult::Error::timeout, 0};
        if (error || SSL_get_verify_result(tls->native_handle()) != X509_V_OK ||
            SSL_get0_peer_certificate(tls->native_handle()) == nullptr)
            return {ReplayWireResult::Error::trust_failed, 0};
        const unsigned char* selected = nullptr;
        unsigned int selected_length = 0;
        SSL_get0_alpn_selected(tls->native_handle(), &selected, &selected_length);
        if (selected_length != 2 ||
            std::string_view(reinterpret_cast<const char*>(selected), selected_length) != "h2")
            return {ReplayWireResult::Error::trust_failed, 0};
        if (stop.stop_requested()) return {ReplayWireResult::Error::cancelled, 0};
        io.restart();
        std::optional<ReplayWireResult> result;
        int response_status = 0;
        std::int32_t stream_id = 0;
        std::shared_ptr<detail::H2Wire> h2_wire;
        h2_wire = detail::H2Wire::create(tls, false, socket,
            [&](detail::H2Wire::Event&& event) {
                if (result || event.stream_id != stream_id) return;
                if (event.kind == detail::H2Wire::EventKind::headers) {
                    for (const auto& [name, value] : event.headers)
                        if (name == ":status") {
                            try { response_status = std::stoi(value); } catch (...) {}
                        }
                } else if (event.kind == detail::H2Wire::EventKind::data) {
                    if (!h2_wire->consume_stream(stream_id, event.data.size()))
                        result = {ReplayWireResult::Error::transport, response_status};
                } else if (event.kind == detail::H2Wire::EventKind::end) {
                    result = {ReplayWireResult::Error::none, response_status};
                } else if (event.kind == detail::H2Wire::EventKind::failure ||
                           event.kind == detail::H2Wire::EventKind::reset ||
                           event.kind == detail::H2Wire::EventKind::closed) {
                    result = {ReplayWireResult::Error::transport, response_status};
                }
                if (result) {
                    ErrorCode ignored;
                    socket->close(ignored);
                    deadline.cancel();
                }
            });
        detail::H2Wire::Headers fields{{":method", permit.method}, {":scheme", "https"},
                                      {":authority", permit.host}, {":path", permit.target}};
        for (const auto& header : permit.headers) {
            std::string lower;
            lower.reserve(header.name.size());
            for (unsigned char c : header.name)
                lower.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32)
                                                  : static_cast<char>(c));
            if (lower != "host") fields.emplace_back(std::move(lower), header.value);
        }
        h2_wire->start();
        stream_id = h2_wire->request_empty(fields);
        if (stream_id <= 0) return {ReplayWireResult::Error::transport, 0};
        h2_wire->flush();
        timed_out = false;
        deadline.expires_after(timeout);
        deadline.async_wait([&](const ErrorCode& timer_error) {
            if (!timer_error && !result) {
                timed_out = true;
                ErrorCode ignored;
                socket->close(ignored);
            }
        });
        io.run();
        h2_wire->shutdown();
        if (stop.stop_requested()) return {ReplayWireResult::Error::cancelled, response_status};
        if (timed_out) return {ReplayWireResult::Error::timeout, response_status};
        return result.value_or(ReplayWireResult{ReplayWireResult::Error::transport,
                                                 response_status});
    } catch (...) {
        return {ReplayWireResult::Error::transport, 0};
    }
}
} // namespace

ReplayWireResult send_replay_wire(const ReplayPermit& permit, std::string body,
                                  std::string_view bind_address, std::uint16_t port,
                                  const std::filesystem::path& inspection_ca,
                                  std::chrono::milliseconds timeout, std::stop_token stop) {
    if (stop.stop_requested()) return {ReplayWireResult::Error::cancelled, 0};
    if (permit.protocol == "HTTP/2")
        return send_h2(permit, bind_address, port, inspection_ca, timeout, stop);
    if (port == 0 || timeout.count() <= 0 || body.size() != permit.body_size)
        return {ReplayWireResult::Error::refused, 0};
    try {
        asio::io_context io;
        beast::tcp_stream wire(io);
        ErrorCode error;
        const auto address = asio::ip::make_address(bind_address, error);
        if (error || !address.is_loopback())
            return {ReplayWireResult::Error::refused, 0};
        wire.expires_after(timeout);
        wire.connect(tcp::endpoint(address, port), error);
        if (error) return classify(error);
        if (stop.stop_requested()) return {ReplayWireResult::Error::cancelled, 0};
        beast::flat_buffer buffer;
        if (permit.scheme == "http")
            return write_request(wire, permit, std::move(body), buffer);
        if (permit.scheme != "https" || inspection_ca.empty())
            return {ReplayWireResult::Error::refused, 0};
        http::request<http::empty_body> connect;
        connect.version(11);
        connect.method(http::verb::connect);
        connect.target(permit.host);
        connect.set(http::field::host, permit.host);
        connect.set(http::field::proxy_authorization, "Bearer " + permit.token);
        http::write(wire, connect, error);
        if (error) return classify(error);
        http::response_parser<http::empty_body> established;
        established.header_limit(64 * 1024);
        http::read_header(wire, buffer, established, error);
        if (error) return classify(error);
        if (established.get().result() != http::status::ok)
            return {ReplayWireResult::Error::refused,
                    static_cast<int>(established.get().result_int())};
        if (stop.stop_requested()) return {ReplayWireResult::Error::cancelled, 0};
        ssl::context context(ssl::context::tls_client);
        if (SSL_CTX_set_min_proto_version(context.native_handle(), TLS1_2_VERSION) != 1)
            return {ReplayWireResult::Error::trust_failed, 0};
        context.load_verify_file(inspection_ca.string(), error);
        if (error) return {ReplayWireResult::Error::trust_failed, 0};
        context.set_verify_mode(ssl::verify_peer);
        ssl::stream<beast::tcp_stream> tls(std::move(wire), context);
        if (SSL_set1_host(tls.native_handle(), "localhost") != 1 ||
            SSL_set_tlsext_host_name(tls.native_handle(), "localhost") != 1)
            return {ReplayWireResult::Error::trust_failed, 0};
        static constexpr unsigned char h1[] = {8,'h','t','t','p','/','1','.','1'};
        if (SSL_set_alpn_protos(tls.native_handle(), h1, sizeof(h1)) != 0)
            return {ReplayWireResult::Error::trust_failed, 0};
        beast::get_lowest_layer(tls).expires_after(timeout);
        tls.handshake(ssl::stream_base::client, error);
        if (error || SSL_get_verify_result(tls.native_handle()) != X509_V_OK ||
            SSL_get0_peer_certificate(tls.native_handle()) == nullptr)
            return {ReplayWireResult::Error::trust_failed, 0};
        const unsigned char* selected = nullptr;
        unsigned int selected_length = 0;
        SSL_get0_alpn_selected(tls.native_handle(), &selected, &selected_length);
        if (selected_length != 8 ||
            std::string_view(reinterpret_cast<const char*>(selected), selected_length) !=
                "http/1.1")
            return {ReplayWireResult::Error::trust_failed, 0};
        if (stop.stop_requested()) return {ReplayWireResult::Error::cancelled, 0};
        return write_request(tls, permit, std::move(body), buffer);
    } catch (...) {
        return {ReplayWireResult::Error::transport, 0};
    }
}

} // namespace mapp::proxy
