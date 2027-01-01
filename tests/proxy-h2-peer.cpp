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
};

struct Stream {
    std::string method;
    std::string path;
    std::string status;
    std::string body;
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

    explicit Peer(bool is_server) : server(is_server) {
        nghttp2_session_callbacks* callbacks = nullptr;
        if (nghttp2_session_callbacks_new(&callbacks) != 0)
            throw std::bad_alloc();
        nghttp2_session_callbacks_set_on_header_callback(callbacks, on_header);
        nghttp2_session_callbacks_set_on_frame_recv_callback(callbacks, on_frame);
        nghttp2_session_callbacks_set_on_data_chunk_recv_callback(callbacks, on_data);
        const auto result = server
            ? nghttp2_session_server_new(&session, callbacks, this)
            : nghttp2_session_client_new(&session, callbacks, this);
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

    static int on_data(nghttp2_session*, std::uint8_t, std::int32_t stream_id,
                       const std::uint8_t* data, std::size_t length, void* user) {
        auto& self = *static_cast<Peer*>(user);
        if (length > 1024 * 1024 - self.streams[stream_id].body.size())
            return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
        self.streams[stream_id].body.append(reinterpret_cast<const char*>(data), length);
        return 0;
    }

    static nghttp2_ssize read_body(nghttp2_session*, std::int32_t,
                                  std::uint8_t* buffer, std::size_t length,
                                  std::uint32_t* flags, nghttp2_data_source* source,
                                  void*) {
        auto& body = *static_cast<Body*>(source->ptr);
        const auto count = (std::min)(length, body.bytes.size() - body.offset);
        std::memcpy(buffer, body.bytes.data() + body.offset, count);
        body.offset += count;
        if (body.offset == body.bytes.size())
            *flags |= NGHTTP2_DATA_FLAG_EOF;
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
        }
        stream.outgoing.bytes.assign(origin_body.data(), origin_body.size());
        if (stream.path == "/portable-get" || stream.path == "/ok") {
            const std::vector<std::pair<std::string, std::string>> interim = {
                {":status", "103"}, {"link", "</fictional>; rel=preload"},
            };
            const auto interim_nv = names(interim);
            if (nghttp2_submit_headers(session, NGHTTP2_FLAG_NONE, id, nullptr,
                                       interim_nv.data(), interim_nv.size(), nullptr) != 0)
                throw std::runtime_error("origin 103 submission failed");
        }
        const std::vector<std::pair<std::string, std::string>> fields = {
            {":status", "200"}, {"content-type", "application/octet-stream"},
            {"content-length", std::to_string(stream.outgoing.bytes.size())},
        };
        const auto nv = names(fields);
        nghttp2_data_provider2 provider{};
        provider.source.ptr = &stream.outgoing;
        provider.read_callback = read_body;
        if (nghttp2_submit_response2(session, id, nv.data(), nv.size(), &provider) != 0)
            throw std::runtime_error("origin response submission failed");
    }

    std::int32_t submit_request(const std::string& method, const std::string& path,
                                const std::string& authority, std::string body) {
        const std::vector<std::pair<std::string, std::string>> fields = {
            {":method", method}, {":scheme", "https"}, {":authority", authority},
            {":path", path}, {"content-type", "application/octet-stream"},
            {"content-length", std::to_string(body.size())},
        };
        const auto nv = names(fields);
        nghttp2_data_provider2 provider{};
        const auto next = static_cast<std::int32_t>(nghttp2_session_get_next_stream_id(session));
        auto& stream = streams[next];
        stream.outgoing.bytes = std::move(body);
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

    void send(Tls& tls) {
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

void client(const char* proxy_port, const char* origin_port,
            const char* token_path, const char* ca_path, std::string_view mode) {
    asio::io_context context;
    tcp::socket socket(context);
    socket.connect({asio::ip::make_address("127.0.0.1"), port(proxy_port)});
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
    ssl::context tls_context(ssl::context::tls_client);
    tls_context.load_verify_file(ca_path);
    tls_context.set_verify_mode(ssl::verify_peer);
    Tls tls(socket, tls_context);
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
    Peer peer(false);
    const auto first = peer.submit_request("GET", "/ok", authority, {});
    const auto upload = std::string(25600, 'P');
    const auto second = peer.submit_request("POST", "/binary", authority, upload);
    peer.send(tls);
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
    }
    for (const auto id : {first, second}) {
        const auto& stream = peer.streams.at(id);
        if (stream.reset) {
            std::cout << "RESET " << id << ' ' << stream.reset_code << std::endl;
            continue;
        }
        if ((stream.status != "200" && stream.status != "202") ||
            stream.body.empty())
            throw std::runtime_error("owned HTTP/2 client did not receive an origin response");
        std::cout << "RESULT " << id << ' ' << stream.status << ' '
                  << stream.body.size() << ' ' << digest(stream.body) << std::endl;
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

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string_view(argv[1]) == "origin")
            origin(argv[2], argv[3]);
        else if (argc == 6 &&
                 (std::string_view(argv[1]) == "client" ||
                  std::string_view(argv[1]) == "client-drop" ||
                  std::string_view(argv[1]) == "client-rst" ||
                  std::string_view(argv[1]) == "client-goaway"))
            client(argv[2], argv[3], argv[4], argv[5], argv[1]);
        else
            throw std::runtime_error("usage: proxy-h2-peer origin cert key | client proxy_port origin_port token_file ca_file");
    } catch (const std::exception& error) {
        std::cerr << "proxy-h2-peer: " << error.what() << '\n';
        return 1;
    }
}
