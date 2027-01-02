// Independent, owned HTTP/2 peer for the real proxy product test. It uses the
// pinned nghttp2 C API directly rather than MAPP's H2Wire adapter.
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <nghttp2/nghttp2.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>

#include <array>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
namespace asio = boost::asio;
namespace ssl = asio::ssl;
using tcp = asio::ip::tcp;
using Tls = ssl::stream<tcp::socket&>;

constexpr char origin_body_raw[] = "fictional-portable-h2-origin\x00\xff";
constexpr std::string_view origin_body(origin_body_raw, sizeof(origin_body_raw) - 1);
std::mutex output_mutex;

std::uint16_t port(const char* text) {
    unsigned value = 0;
    const std::string_view input(text);
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() ||
        value == 0 || value > 65535)
        throw std::runtime_error("invalid owned port");
    return static_cast<std::uint16_t>(value);
}

std::string digest(std::string_view bytes) {
    unsigned char raw[SHA256_DIGEST_LENGTH]{};
    SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), raw);
    constexpr char hex[] = "0123456789abcdef";
    std::string output;
    output.reserve(SHA256_DIGEST_LENGTH * 2);
    for (const auto byte : raw) {
        output += hex[byte >> 4];
        output += hex[byte & 15];
    }
    return output;
}

struct Body {
    std::string bytes;
    std::size_t offset = 0;
    bool trailers = false;
    bool trailers_submitted = false;
    std::string trailer_name = "x-tail";
    std::string trailer_value = "owned-h2-tail";
};

struct Stream {
    std::string method;
    std::string path;
    std::string status;
    std::string owned_request_header;
    std::string owned_response_header;
    std::string request_length;
    std::string response_length;
    std::string body;
    std::vector<std::pair<std::string, std::string>> trailers;
    Body outgoing;
    bool complete = false;
    bool reset = false;
    std::uint32_t reset_code = 0;
};

struct Peer {
    nghttp2_session* session = nullptr;
    std::map<std::int32_t, Stream> streams;
    std::vector<std::int32_t> ended_requests;
    bool server = false;
    bool manual_flow = false;
    bool allow_slow_credit = false;
    std::int32_t slow_stream_id = 0;
    std::size_t pending_slow_credit = 0;

    explicit Peer(bool is_server, bool slow_flow = false)
        : server(is_server), manual_flow(slow_flow) {
        nghttp2_session_callbacks* callbacks = nullptr;
        if (nghttp2_session_callbacks_new(&callbacks) != 0)
            throw std::bad_alloc();
        nghttp2_session_callbacks_set_on_header_callback(callbacks, on_header);
        nghttp2_session_callbacks_set_on_frame_recv_callback(callbacks, on_frame);
        nghttp2_session_callbacks_set_on_data_chunk_recv_callback(callbacks, on_data);
        nghttp2_option* option = nullptr;
        if (manual_flow) {
            if (nghttp2_option_new(&option) != 0) {
                nghttp2_session_callbacks_del(callbacks);
                throw std::bad_alloc();
            }
            nghttp2_option_set_no_auto_window_update(option, 1);
        }
        const auto result = server
            ? nghttp2_session_server_new(&session, callbacks, this)
            : nghttp2_session_client_new2(&session, callbacks, this, option);
        nghttp2_option_del(option);
        nghttp2_session_callbacks_del(callbacks);
        if (result != 0)
            throw std::runtime_error("nghttp2 session creation failed");
        const nghttp2_settings_entry settings[] = {
            {NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS, 16},
            {NGHTTP2_SETTINGS_ENABLE_PUSH, 0},
        };
        if (nghttp2_submit_settings(session, NGHTTP2_FLAG_NONE, settings,
                                    server ? 1 : 2) != 0) {
            nghttp2_session_del(session);
            session = nullptr;
            throw std::runtime_error("nghttp2 settings failed");
        }
    }

    ~Peer() { nghttp2_session_del(session); }
    Peer(const Peer&) = delete;
    Peer& operator=(const Peer&) = delete;

    static int on_header(nghttp2_session*, const nghttp2_frame* frame,
                         const std::uint8_t* name, std::size_t name_length,
                         const std::uint8_t* value, std::size_t value_length,
                         std::uint8_t, void* user) {
        auto& self = *static_cast<Peer*>(user);
        auto& stream = self.streams[frame->hd.stream_id];
        const std::string field(reinterpret_cast<const char*>(name), name_length);
        const std::string contents(reinterpret_cast<const char*>(value), value_length);
        if (field == ":method") stream.method = contents;
        if (field == ":path") stream.path = contents;
        if (field == ":status") stream.status = contents;
        if (self.server && field == "x-owned-request")
            stream.owned_request_header = contents;
        if (!self.server && field == "x-owned-response")
            stream.owned_response_header = contents;
        if (self.server && field == "content-length")
            stream.request_length = contents;
        if (!self.server && field == "content-length")
            stream.response_length = contents;
        if (frame->headers.cat == NGHTTP2_HCAT_HEADERS)
            stream.trailers.emplace_back(field, contents);
        return 0;
    }

    static int on_frame(nghttp2_session*, const nghttp2_frame* frame, void* user) {
        auto& self = *static_cast<Peer*>(user);
        if (frame->hd.type == NGHTTP2_RST_STREAM && !self.server) {
            auto& stream = self.streams[frame->hd.stream_id];
            stream.reset = true;
            stream.reset_code = frame->rst_stream.error_code;
            stream.complete = true;
            return 0;
        }
        if ((frame->hd.type == NGHTTP2_HEADERS || frame->hd.type == NGHTTP2_DATA) &&
            (frame->hd.flags & NGHTTP2_FLAG_END_STREAM)) {
            if (self.server)
                self.ended_requests.push_back(frame->hd.stream_id);
            else
                self.streams[frame->hd.stream_id].complete = true;
        }
        return 0;
    }

    static int on_data(nghttp2_session* session, std::uint8_t, std::int32_t stream_id,
                       const std::uint8_t* data, std::size_t length, void* user) {
        auto& self = *static_cast<Peer*>(user);
        const auto limit = self.manual_flow ? 4 * 1024 * 1024 : 1024 * 1024;
        if (length > limit - self.streams[stream_id].body.size())
            return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
        self.streams[stream_id].body.append(reinterpret_cast<const char*>(data), length);
        if (self.manual_flow) {
            if (nghttp2_session_consume_connection(session, length) != 0)
                return NGHTTP2_ERR_CALLBACK_FAILURE;
            if (stream_id == self.slow_stream_id && !self.allow_slow_credit)
                self.pending_slow_credit += length;
            else if (nghttp2_session_consume_stream(session, stream_id, length) != 0)
                return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        return 0;
    }

    static nghttp2_ssize read_body(nghttp2_session* session, std::int32_t stream_id,
                                  std::uint8_t* buffer, std::size_t length,
                                  std::uint32_t* flags, nghttp2_data_source* source,
                                  void*) {
        auto& body = *static_cast<Body*>(source->ptr);
        const auto count = (std::min)(length, body.bytes.size() - body.offset);
        std::memcpy(buffer, body.bytes.data() + body.offset, count);
        body.offset += count;
        if (body.offset == body.bytes.size()) {
            *flags |= NGHTTP2_DATA_FLAG_EOF;
            if (body.trailers) {
                *flags |= NGHTTP2_DATA_FLAG_NO_END_STREAM;
                if (!body.trailers_submitted) {
                    const std::vector<std::pair<std::string, std::string>> trailer = {
                        {body.trailer_name, body.trailer_value},
                    };
                    const auto trailer_nv = names(trailer);
                    if (nghttp2_submit_trailer(session, stream_id, trailer_nv.data(),
                                               trailer_nv.size()) != 0)
                        return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
                    body.trailers_submitted = true;
                }
            }
        }
        return static_cast<nghttp2_ssize>(count);
    }

    static std::vector<nghttp2_nv> names(
        const std::vector<std::pair<std::string, std::string>>& fields) {
        std::vector<nghttp2_nv> output;
        output.reserve(fields.size());
        for (const auto& [name, value] : fields)
            output.push_back({reinterpret_cast<std::uint8_t*>(const_cast<char*>(name.data())),
                              reinterpret_cast<std::uint8_t*>(const_cast<char*>(value.data())),
                              name.size(), value.size(), NGHTTP2_NV_FLAG_NO_INDEX});
        return output;
    }

    void submit_response(std::int32_t id) {
        auto& stream = streams.at(id);
        if (stream.method.empty() || stream.path.empty())
            throw std::runtime_error("origin received incomplete HTTP/2 request");
        {
            std::lock_guard lock(output_mutex);
            std::cout << "ORIGIN " << id << ' ' << stream.method << ' ' << stream.path
                      << ' ' << stream.body.size() << ' ' << digest(stream.body) << std::endl;
            if (stream.path == "/rewrite-owned")
                std::cout << "ORIGIN_HEADER " << id << ' ' << stream.owned_request_header
                          << std::endl;
            if (stream.path == "/rewrite-owned")
                std::cout << "ORIGIN_LENGTH " << id << ' ' << stream.request_length
                          << std::endl;
            for (const auto& [name, value] : stream.trailers)
                std::cout << "ORIGIN_TRAILER " << id << ' ' << name << ' '
                          << value << std::endl;
        }
        if (stream.path == "/abort") {
            if (nghttp2_submit_rst_stream(session, NGHTTP2_FLAG_NONE, id,
                                          NGHTTP2_INTERNAL_ERROR) != 0)
                throw std::runtime_error("owned origin reset submission failed");
            return;
        }
        if (stream.path == "/goaway") {
            if (nghttp2_submit_goaway(session, NGHTTP2_FLAG_NONE, 0,
                                      NGHTTP2_NO_ERROR, nullptr, 0) != 0)
                throw std::runtime_error("owned origin GOAWAY submission failed");
            return;
        }
        if (stream.path == "/rewrite-owned")
            stream.outgoing.bytes = "A";
        else if (stream.path == "/bad-length")
            stream.outgoing.bytes = "X";
        else if (stream.path == "/large-binary")
            stream.outgoing.bytes.assign(2 * 1024 * 1024, 'L');
        else
            stream.outgoing.bytes.assign(origin_body.data(), origin_body.size());
        if (stream.path == "/with-trailer") {
            stream.outgoing.trailers = true;
            stream.outgoing.trailer_name = "x-origin-end";
            stream.outgoing.trailer_value = "complete";
        }
        if (stream.path == "/portable-get" || stream.path == "/ok") {
            const std::vector<std::pair<std::string, std::string>> interim = {
                {":status", "103"}, {"link", "</fictional>; rel=preload"},
            };
            const auto interim_nv = names(interim);
            if (nghttp2_submit_headers(session, NGHTTP2_FLAG_NONE, id, nullptr,
                                       interim_nv.data(), interim_nv.size(), nullptr) != 0)
                throw std::runtime_error("origin 103 submission failed");
        }
        std::vector<std::pair<std::string, std::string>> fields = {
            {":status", "200"}, {"content-type", stream.path == "/rewrite-owned"
                                            ? "text/plain" : "application/octet-stream"},
            {"content-length", stream.path == "/bad-length" ? "2" :
                               std::to_string(stream.outgoing.bytes.size())},
        };
        if (stream.path == "/rewrite-owned")
            fields.emplace_back("x-owned-response", "A");
        const auto nv = names(fields);
        nghttp2_data_provider2 provider{};
        provider.source.ptr = &stream.outgoing;
        provider.read_callback = read_body;
        if (nghttp2_submit_response2(session, id, nv.data(), nv.size(), &provider) != 0)
            throw std::runtime_error("origin response submission failed");
    }

    std::int32_t submit_request(const std::string& method, const std::string& path,
                                const std::string& authority, std::string body,
                                bool trailing = false,
                                std::string_view length_override = {},
                                std::string_view owned_header = {},
                                std::string_view media_type = "application/octet-stream") {
        const auto length_value = length_override.empty()
            ? std::to_string(body.size()) : std::string(length_override);
        std::vector<std::pair<std::string, std::string>> fields = {
            {":method", method}, {":scheme", "https"}, {":authority", authority},
            {":path", path}, {"content-type", std::string(media_type)},
            {"content-length", length_value},
        };
        if (!owned_header.empty())
            fields.emplace_back("x-owned-request", owned_header);
        const auto nv = names(fields);
        nghttp2_data_provider2 provider{};
        const auto next = static_cast<std::int32_t>(nghttp2_session_get_next_stream_id(session));
        auto& stream = streams[next];
        stream.outgoing.bytes = std::move(body);
        stream.outgoing.trailers = trailing;
        provider.source.ptr = &stream.outgoing;
        provider.read_callback = read_body;
        const auto assigned = nghttp2_submit_request2(session, nullptr, nv.data(), nv.size(),
                                                       &provider, nullptr);
        if (assigned != next)
            throw std::runtime_error("client request submission failed");
        return assigned;
    }

    void receive(std::string_view bytes) {
        while (!bytes.empty()) {
            const auto used = nghttp2_session_mem_recv2(
                session, reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
            if (used <= 0)
                throw std::runtime_error("nghttp2 rejected peer frames");
            bytes.remove_prefix(static_cast<std::size_t>(used));
        }
        for (const auto id : ended_requests)
            submit_response(id);
        ended_requests.clear();
    }

    template <class Stream> void send(Stream& tls) {
        while (true) {
            const std::uint8_t* bytes = nullptr;
            const auto length = nghttp2_session_mem_send2(session, &bytes);
            if (length < 0)
                throw std::runtime_error("nghttp2 frame serialization failed");
            if (length == 0)
                break;
            asio::write(tls, asio::buffer(bytes, static_cast<std::size_t>(length)));
        }
    }
};

int select_h2(SSL*, const unsigned char** out, unsigned char* out_length,
              const unsigned char* offered, unsigned int offered_length, void*) {
    static constexpr unsigned char h2[] = {2, 'h', '2'};
    return SSL_select_next_proto(const_cast<unsigned char**>(out), out_length,
                                 h2, sizeof(h2), offered, offered_length) ==
                   OPENSSL_NPN_NEGOTIATED
               ? SSL_TLSEXT_ERR_OK : SSL_TLSEXT_ERR_NOACK;
}

void require_h2(SSL* native) {
    const unsigned char* selected = nullptr;
    unsigned int length = 0;
    SSL_get0_alpn_selected(native, &selected, &length);
    if (length != 2 || std::string_view(reinterpret_cast<const char*>(selected), length) != "h2")
        throw std::runtime_error("TLS ALPN did not negotiate h2");
}

void serve_one(tcp::socket socket, ssl::context& context) {
    try {
        Tls tls(socket, context);
        tls.handshake(ssl::stream_base::server);
        require_h2(tls.native_handle());
        Peer peer(true);
        peer.send(tls);
        std::array<char, 16384> buffer{};
        while (true) {
            boost::system::error_code error;
            const auto received = tls.read_some(asio::buffer(buffer), error);
            if (error)
                break;
            peer.receive({buffer.data(), received});
            peer.send(tls);
        }
    } catch (const std::exception& error) {
        std::lock_guard lock(output_mutex);
        std::cerr << "owned h2 origin socket: " << error.what() << '\n';
    }
}

void origin(const char* cert, const char* key) {
    asio::io_context context;
    tcp::acceptor acceptor(context, {asio::ip::make_address("127.0.0.1"), 0});
    ssl::context tls_context(ssl::context::tls_server);
    tls_context.use_certificate_chain_file(cert);
    tls_context.use_private_key_file(key, ssl::context::pem);
    SSL_CTX_set_alpn_select_cb(tls_context.native_handle(), select_h2, nullptr);
    std::cout << "PORT " << acceptor.local_endpoint().port() << std::endl;
    while (true) {
        tcp::socket socket(context);
        acceptor.accept(socket);
        std::thread([socket = std::move(socket), &tls_context]() mutable {
            serve_one(std::move(socket), tls_context);
        }).detach();
    }
}

std::string read_token(const char* path) {
    std::ifstream file(path);
    std::string token;
    std::getline(file, token);
    if (!file || token.empty() || token.size() > 512)
        throw std::runtime_error("synthetic client token unavailable");
    return token;
}

template <class Transport>
void client_over(Transport& socket, const char* origin_port,
                 const char* token_path, const char* ca_path, std::string_view mode) {
    const auto authority = std::string("localhost:") + origin_port;
    const auto request = "CONNECT " + authority + " HTTP/1.1\r\nHost: " + authority +
                         "\r\nProxy-Authorization: Bearer " + read_token(token_path) +
                         "\r\n\r\n";
    asio::write(socket, asio::buffer(request));
    std::string response;
    while (!response.ends_with("\r\n\r\n") && response.size() < 16384) {
        char byte = 0;
        asio::read(socket, asio::buffer(&byte, 1));
        response += byte;
    }
    if (!response.starts_with("HTTP/1.1 200 ") || !response.ends_with("\r\n\r\n"))
        throw std::runtime_error("authorized CONNECT was denied");
    if (mode == "client-remote-slow-revoke")
        std::cout << "VERIFIED outer CONNECT" << std::endl;
    ssl::context tls_context(ssl::context::tls_client);
    tls_context.load_verify_file(ca_path);
    tls_context.set_verify_mode(ssl::verify_peer);
    ssl::stream<Transport&> tls(socket, tls_context);
    if (SSL_set1_host(tls.native_handle(), "localhost") != 1 ||
        SSL_set_tlsext_host_name(tls.native_handle(), "localhost") != 1)
        throw std::runtime_error("client TLS identity setup failed");
    static constexpr unsigned char h2[] = {2, 'h', '2'};
    if (SSL_set_alpn_protos(tls.native_handle(), h2, sizeof(h2)) != 0)
        throw std::runtime_error("client ALPN offer failed");
    tls.handshake(ssl::stream_base::client);
    require_h2(tls.native_handle());
    if (SSL_get_verify_result(tls.native_handle()) != X509_V_OK)
        throw std::runtime_error("client TLS verification failed");
    if (mode == "client-remote-slow-revoke")
        std::cout << "VERIFIED nested TLS h2" << std::endl;
    const bool slow_flow = mode == "client-slow" || mode == "client-slow-stop" ||
                           mode == "client-remote-slow-revoke";
    Peer peer(false, slow_flow);
    const auto first = peer.submit_request(
        mode == "client-rewrite-pause" ? "POST" : "GET",
        mode == "client-origin-reset" ? "/abort" :
               mode == "client-origin-goaway" ? "/goaway" :
               mode == "client-h2-response-edit" ? "/portable-get" :
               (mode == "client-rewrite" || mode == "client-rewrite-pause") ?
                   "/rewrite-owned" :
               mode == "client-nine-interim" ? "/response-9-interim" :
               mode == "client-trailers" ? "/response-trailer" :
               mode == "client-h2-trailers" ? "/with-trailer" :
               mode == "client-bad-origin-length" ? "/bad-length" :
               mode == "client-overflow-length" ? "/bad-request-length" :
               mode == "client-route-excluded" ? "/excluded" :
               slow_flow ? "/large-binary" : "/ok",
        mode == "client-wrong-authority"
            ? std::string("synthetic-secret.invalid:") + origin_port : authority,
        mode == "client-rewrite-pause" ? "A" : "", false,
        mode == "client-overflow-length" ? "18446744073709551616" : "",
        (mode == "client-rewrite" || mode == "client-rewrite-pause") ? "A" : "",
        mode == "client-rewrite-pause" ? "text/plain" : "application/octet-stream");
    if (slow_flow)
        peer.slow_stream_id = first;
    const auto upload = std::string(25600, 'P');
    const auto second = peer.submit_request("POST", "/binary", authority, upload,
                                            mode == "client-trailers" ||
                                            mode == "client-h2-trailers");
    peer.send(tls);
    if (mode == "client-remote-slow-revoke")
        std::cout << "SENT nested H2 streams" << std::endl;
    if (mode == "client-rst" || mode == "client-goaway") {
        std::cout << "READY" << std::endl;
        std::string command;
        std::getline(std::cin, command);
        if (mode == "client-rst" && command == "RST 1") {
            if (nghttp2_submit_rst_stream(peer.session, NGHTTP2_FLAG_NONE,
                                          first, NGHTTP2_NO_ERROR) != 0)
                throw std::runtime_error("client RST submission failed");
            peer.streams[first].reset = true;
            peer.streams[first].complete = true;
        } else if (mode == "client-goaway" && command == "GOAWAY") {
            if (nghttp2_submit_goaway(peer.session, NGHTTP2_FLAG_NONE, 0,
                                      NGHTTP2_NO_ERROR, nullptr, 0) != 0)
                throw std::runtime_error("client GOAWAY submission failed");
        } else {
            throw std::runtime_error("owned H2 control barrier missing");
        }
        peer.send(tls);
    }
    std::array<char, 16384> buffer{};
    while (!peer.streams[first].complete || !peer.streams[second].complete) {
        const auto received = tls.read_some(asio::buffer(buffer));
        peer.receive({buffer.data(), received});
        peer.send(tls);
        if (slow_flow && !peer.allow_slow_credit &&
            peer.streams[second].complete && !peer.streams[first].complete) {
            std::cout << "SIBLING_COMPLETE " << first << ' '
                      << peer.streams[first].body.size() << std::endl;
            std::string command;
            std::getline(std::cin, command);
            if (mode == "client-slow-stop" || mode == "client-remote-slow-revoke") {
                if (command != (mode == "client-slow-stop" ? "STOP" : "REVOKE"))
                    throw std::runtime_error("owned H2 stop barrier missing");
                // The proxy has returned stopped and closed its socket, but TLS
                // plaintext already in flight can require multiple reads before
                // the peer observes the terminal socket result. With no new
                // stream credit, the initial 65535-byte H2 window bounds that
                // data; leave room for framing and control traffic too.
                constexpr std::size_t max_stop_bytes = 128 * 1024;
                const auto started = std::chrono::steady_clock::now();
                const auto deadline = started + std::chrono::seconds(2);
                tls.lowest_layer().non_blocking(true);
                std::size_t stop_reads = 0;
                std::size_t stop_bytes = 0;
                boost::system::error_code terminal;
                while (std::chrono::steady_clock::now() < deadline &&
                       stop_bytes <= max_stop_bytes) {
                    boost::system::error_code read_error;
                    const auto received = tls.read_some(asio::buffer(buffer), read_error);
                    ++stop_reads;
                    stop_bytes += received;
                    if (read_error == asio::error::would_block ||
                        read_error == asio::error::try_again) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                        continue;
                    }
                    if (read_error) {
                        terminal = read_error;
                        break;
                    }
                }
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started);
                if (stop_bytes > max_stop_bytes)
                    throw std::runtime_error("stopped proxy sent excess H2 TLS data: " +
                                             std::to_string(stop_bytes) + " bytes");
                if (terminal != asio::error::eof &&
                    terminal != asio::error::connection_reset &&
                    terminal != asio::error::connection_aborted &&
                    terminal != ssl::error::stream_truncated)
                    throw std::runtime_error("stopped proxy left H2 TLS stream open after " +
                                             std::to_string(stop_reads) + " reads and " +
                                             std::to_string(stop_bytes) + " buffered bytes in " +
                                             std::to_string(elapsed.count()) + "ms; terminal=" +
                                             terminal.message());
                std::cout << "STOP_DRAIN " << stop_reads << ' ' << stop_bytes << ' '
                          << elapsed.count() << ' ' << terminal.value() << std::endl;
                std::cout << (mode == "client-slow-stop" ? "STOPPED_FLOW " : "REVOKED_FLOW ")
                          << first << ' '
                          << peer.streams[first].body.size() << std::endl;
                std::cout << "VERIFIED TLS h2 localhost" << std::endl;
                return;
            }
            if (command != "CREDIT 1" || peer.pending_slow_credit == 0 ||
                nghttp2_session_consume_stream(peer.session, first,
                                               peer.pending_slow_credit) != 0)
                throw std::runtime_error("owned H2 flow-credit barrier failed");
            peer.pending_slow_credit = 0;
            peer.allow_slow_credit = true;
            peer.send(tls);
        }
    }
    for (const auto id : {first, second}) {
        const auto& stream = peer.streams.at(id);
        if (stream.reset) {
            std::cout << "RESET " << id << ' ' << stream.reset_code << std::endl;
            continue;
        }
        const bool local_failure = (mode == "client-origin-reset" ||
                                    mode == "client-origin-goaway" ||
                                    mode == "client-nine-interim") && id == first &&
                                   stream.status == "502" && stream.body.empty();
        const bool denied_length = mode == "client-overflow-length" && id == first &&
                                   (stream.status == "400" || stream.status == "413") &&
                                   stream.body.empty();
        const bool denied_scope = (mode == "client-wrong-authority" ||
                                   mode == "client-route-excluded") && id == first &&
                                  (stream.status == "400" || stream.status == "403") &&
                                  stream.body.empty();
        const bool denied_admission = mode == "client-admission-denied" &&
                                      stream.status == "503" && stream.body.empty();
        if (!local_failure && !denied_length && !denied_scope && !denied_admission &&
            ((stream.status != "200" && stream.status != "202") || stream.body.empty()))
            throw std::runtime_error("owned HTTP/2 response mismatch stream " +
                                     std::to_string(id) + " status " + stream.status +
                                     " bytes " + std::to_string(stream.body.size()));
        std::cout << "RESULT " << id << ' ' << stream.status << ' '
                  << stream.body.size() << ' ' << digest(stream.body) << std::endl;
        if ((mode == "client-rewrite" || mode == "client-rewrite-pause") && id == first)
            std::cout << "OWNED_HEADER " << id << ' ' << stream.owned_response_header
                      << std::endl;
        if (mode == "client-rewrite-pause" && id == first)
            std::cout << "OWNED_LENGTH " << id << ' ' << stream.response_length
                      << std::endl;
        for (const auto& [name, value] : stream.trailers)
            std::cout << "TRAILER " << id << ' ' << name << ' ' << value << std::endl;
    }
    std::cout << "UPLOAD " << upload.size() << ' ' << digest(upload) << std::endl;
    std::cout << "VERIFIED TLS h2 localhost" << std::endl;
    // The controller observes durable product history before closing this
    // authorized connection; a peer racing the final TLS write is not proof
    // of delivered-response accounting.
    std::string close_command;
    std::getline(std::cin, close_command);
    if (close_command != "CLOSE")
        throw std::runtime_error("owned client close barrier missing");
}

void client(const char* proxy_port, const char* origin_port,
            const char* token_path, const char* ca_path, std::string_view mode) {
    asio::io_context context;
    tcp::socket socket(context);
    socket.connect({asio::ip::make_address("127.0.0.1"), port(proxy_port)});
    client_over(socket, origin_port, token_path, ca_path, mode);
}

void remote_client(const char* proxy_port, const char* origin_port,
                   const char* token_path, const char* inspected_ca_path,
                   const char* outer_ca_path, const char* client_cert_path,
                   const char* client_key_path, std::string_view mode) {
    asio::io_context context;
    tcp::socket socket(context);
    socket.connect({asio::ip::make_address("127.0.0.1"), port(proxy_port)});
    ssl::context outer_context(ssl::context::tls_client);
    outer_context.load_verify_file(outer_ca_path);
    outer_context.use_certificate_chain_file(client_cert_path);
    outer_context.use_private_key_file(client_key_path, ssl::context::pem);
    outer_context.set_verify_mode(ssl::verify_peer);
    ssl::stream<tcp::socket> outer(std::move(socket), outer_context);
    if (SSL_set1_host(outer.native_handle(), "localhost") != 1 ||
        SSL_set_tlsext_host_name(outer.native_handle(), "localhost") != 1)
        throw std::runtime_error("outer TLS server identity setup failed");
    static constexpr unsigned char http11[] = {8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
    if (SSL_set_alpn_protos(outer.native_handle(), http11, sizeof(http11)) != 0)
        throw std::runtime_error("outer TLS ALPN setup failed");
    outer.handshake(ssl::stream_base::client);
    const unsigned char* selected = nullptr;
    unsigned int size = 0;
    SSL_get0_alpn_selected(outer.native_handle(), &selected, &size);
    if (size != 8 || std::string_view(reinterpret_cast<const char*>(selected), size) !=
                         "http/1.1" ||
        SSL_get_verify_result(outer.native_handle()) != X509_V_OK)
        throw std::runtime_error("outer TLS verification or ALPN failed");
    std::cout << "VERIFIED outer mTLS http/1.1 localhost" << std::endl;
    client_over(outer, origin_port, token_path, inspected_ca_path, mode);
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string_view(argv[1]) == "origin")
            origin(argv[2], argv[3]);
        else if (argc == 6 &&
                 (std::string_view(argv[1]) == "client" ||
                  std::string_view(argv[1]) == "client-admission-denied" ||
                  std::string_view(argv[1]) == "client-drop" ||
                  std::string_view(argv[1]) == "client-rst" ||
                  std::string_view(argv[1]) == "client-goaway" ||
                  std::string_view(argv[1]) == "client-origin-reset" ||
                  std::string_view(argv[1]) == "client-origin-goaway" ||
                  std::string_view(argv[1]) == "client-h2-response-edit" ||
                  std::string_view(argv[1]) == "client-rewrite" ||
                  std::string_view(argv[1]) == "client-rewrite-pause" ||
                  std::string_view(argv[1]) == "client-nine-interim" ||
                  std::string_view(argv[1]) == "client-slow" ||
                  std::string_view(argv[1]) == "client-slow-stop" ||
                  std::string_view(argv[1]) == "client-trailers" ||
                  std::string_view(argv[1]) == "client-h2-trailers" ||
                  std::string_view(argv[1]) == "client-bad-origin-length" ||
                  std::string_view(argv[1]) == "client-overflow-length" ||
                  std::string_view(argv[1]) == "client-wrong-authority" ||
                  std::string_view(argv[1]) == "client-route-excluded"))
            client(argv[2], argv[3], argv[4], argv[5], argv[1]);
        else if (argc == 9 && std::string_view(argv[1]) == "client-remote-slow-revoke")
            remote_client(argv[2], argv[3], argv[4], argv[5], argv[6], argv[7],
                          argv[8], argv[1]);
        else
            throw std::runtime_error("usage: proxy-h2-peer origin cert key | client proxy_port origin_port token_file ca_file");
    } catch (const std::exception& error) {
        std::cerr << "proxy-h2-peer: " << error.what() << '\n';
        return 1;
    }
}
