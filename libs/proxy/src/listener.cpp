#include "mapp/proxy/listener.hpp"
#include "h2_wire.hpp"
#include "upstream_internal.hpp"

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/http/chunk_encode.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <functional>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <openssl/pem.h>
#include <openssl/evp.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>
#include <nghttp2/nghttp2.h>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <unistd.h>
#endif

namespace mapp::proxy {
namespace {
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
namespace ssl = asio::ssl;
using tcp = asio::ip::tcp;
using TlsStream = ssl::stream<tcp::socket&>;
using ErrorCode = boost::system::error_code;
using Request = http::request<http::dynamic_body>;
using Response = http::response<http::dynamic_body>;
constexpr std::size_t max_header_bytes = 64 * 1024;
// Transfer limits are independent of the capture policy. Each direction has
// one fixed body buffer and the next read waits for the preceding write.
constexpr std::size_t transfer_chunk_bytes = 16 * 1024;
constexpr std::size_t max_intercept_body_bytes = 1024 * 1024;
constexpr std::size_t max_ws_message_bytes = 1024 * 1024;
constexpr std::size_t max_ws_retained_bytes = 64 * 1024;
constexpr std::uint64_t max_transfer_body_bytes = 128 * 1024 * 1024;
constexpr std::size_t max_buffered_forwarding_connections = 16;
std::atomic<std::uint64_t> next_intercept_id{1};
constexpr std::size_t tunnel_chunk_bytes = 16 * 1024;
constexpr char tunnel_established[] = "HTTP/1.1 200 Connection Established\r\n\r\n";
constexpr unsigned char inspected_alpn[] = {2, 'h', '2', 8, 'h', 't', 't', 'p', '/', '1', '.', '1'};

int select_inspection_alpn(SSL*, const unsigned char** selected, unsigned char* selected_length,
                           const unsigned char* offered, unsigned int offered_length, void*) {
    unsigned char* choice = nullptr;
    const auto result = SSL_select_next_proto(&choice, selected_length, inspected_alpn,
                                               sizeof(inspected_alpn), offered,
                                               offered_length);
    *selected = choice;
    return result == OPENSSL_NPN_NEGOTIATED ? SSL_TLSEXT_ERR_OK : SSL_TLSEXT_ERR_NOACK;
}

std::optional<bool> selected_h2(SSL* tls) {
    const unsigned char* value = nullptr;
    unsigned int length = 0;
    SSL_get0_alpn_selected(tls, &value, &length);
    if (length == 0 || (length == 8 && std::memcmp(value, "http/1.1", 8) == 0))
        return false;
    if (length == 2 && std::memcmp(value, "h2", 2) == 0)
        return true;
    return std::nullopt;
}
static_assert(std::is_nothrow_move_constructible_v<ListenerStatus>);

template <bool is_request>
bool serialize_queued_header(http::message<is_request, http::dynamic_body>& message,
                             std::string& bytes) {
    http::serializer<is_request, http::dynamic_body> serializer(message);
    serializer.split(true);
    while (!serializer.is_header_done()) {
        ErrorCode error;
        std::size_t consumed = 0;
        serializer.next(error, [&](ErrorCode& visit_error, const auto& buffers) {
            consumed = asio::buffer_size(buffers);
            if (consumed == 0 || consumed > max_header_bytes - bytes.size()) {
                visit_error = asio::error::message_size;
                return;
            }
            const auto original = bytes.size();
            bytes.resize(original + consumed);
            asio::buffer_copy(asio::buffer(bytes.data() + original, consumed), buffers);
        });
        if (error || consumed == 0 || bytes.size() > max_header_bytes)
            return false;
        serializer.consume(consumed);
    }
    return true;
}

std::string lower_ascii(std::string_view value);
std::vector<std::string> connection_tokens(const http::fields& fields);

bool has_header_token(std::string_view value, std::string_view required) {
    while (!value.empty()) {
        const auto end = value.find(',');
        auto token = value.substr(0, end);
        while (!token.empty() && (token.front() == ' ' || token.front() == '\t'))
            token.remove_prefix(1);
        while (!token.empty() && (token.back() == ' ' || token.back() == '\t'))
            token.remove_suffix(1);
        if (lower_ascii(token) == required)
            return true;
        if (end == std::string_view::npos)
            return false;
        value.remove_prefix(end + 1);
    }
    return false;
}

bool has_exact_header_token(std::string_view value, std::string_view required) {
    while (!value.empty()) {
        const auto end = value.find(',');
        auto token = value.substr(0, end);
        while (!token.empty() && (token.front() == ' ' || token.front() == '\t'))
            token.remove_prefix(1);
        while (!token.empty() && (token.back() == ' ' || token.back() == '\t'))
            token.remove_suffix(1);
        if (token == required)
            return true;
        if (end == std::string_view::npos)
            return false;
        value.remove_prefix(end + 1);
    }
    return false;
}

bool valid_ws_protocol_token(std::string_view token) {
    if (token.empty())
        return false;
    for (const unsigned char byte : token)
        if (!((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') ||
              (byte >= '0' && byte <= '9') ||
              std::string_view("!#$%&'*+-.^_`|~").find(byte) != std::string_view::npos))
            return false;
    return true;
}

template <class Fields>
std::optional<std::string> ws_protocol_offers(const Fields& fields) {
    std::string joined;
    for (const auto& field : fields) {
        const auto name = std::string_view(field.name_string().data(),
                                           field.name_string().size());
        if (lower_ascii(name) != "sec-websocket-protocol")
            continue;
        auto remaining = std::string_view(field.value().data(), field.value().size());
        while (true) {
            const auto end = remaining.find(',');
            auto token = remaining.substr(0, end);
            while (!token.empty() && (token.front() == ' ' || token.front() == '\t'))
                token.remove_prefix(1);
            while (!token.empty() && (token.back() == ' ' || token.back() == '\t'))
                token.remove_suffix(1);
            if (!valid_ws_protocol_token(token))
                return std::nullopt;
            if (!joined.empty())
                joined.append(", ");
            joined.append(token);
            if (end == std::string_view::npos)
                break;
            remaining.remove_prefix(end + 1);
        }
    }
    return joined;
}

template <class Body, class Fields>
bool valid_websocket_upgrade(const http::message<true, Body, Fields>& request) {
    if (request.version() != 11 || request.method() != http::verb::get ||
        request.base().count(http::field::host) != 1 ||
        request.base().count(http::field::upgrade) != 1 ||
        request.base().count(http::field::connection) != 1 ||
        request.base().count("Sec-WebSocket-Key") != 1 ||
        request.base().count("Sec-WebSocket-Version") != 1 ||
        request.base().count(http::field::content_length) != 0 ||
        request.base().count(http::field::transfer_encoding) != 0 ||
        request.base().count(http::field::trailer) != 0 ||
        request.base().count(http::field::expect) != 0 ||
        request.base().count("Sec-WebSocket-Accept") != 0)
        return false;
    const auto upgrade = request.base()[http::field::upgrade];
    const auto connection = request.base()[http::field::connection];
    const auto version = request.base()["Sec-WebSocket-Version"];
    const auto key = request.base()["Sec-WebSocket-Key"];
    for (const auto& nominated : connection_tokens(request.base())) {
        // These fields participate in a new WebSocket handshake on each hop.
        // A client cannot simultaneously mark one hop-local for removal and
        // ask the relay to rebuild it, even if the offer is otherwise valid.
        if (nominated == "sec-websocket-protocol" ||
            nominated == "sec-websocket-extensions" ||
            nominated == "sec-websocket-key" ||
            nominated == "sec-websocket-version")
            return false;
    }
    if (!ws_protocol_offers(request.base()) ||
        lower_ascii({upgrade.data(), upgrade.size()}) != "websocket" ||
        !has_header_token({connection.data(), connection.size()}, "upgrade") ||
        std::string_view(version.data(), version.size()) != "13" ||
        key.size() != 24 || key[22] != '=' || key[23] != '=')
        return false;
    for (std::size_t index = 0; index < 22; ++index) {
        const auto c = key[index];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '+' || c == '/'))
            return false;
    }
    unsigned char decoded[18]{};
    return EVP_DecodeBlock(decoded,
        reinterpret_cast<const unsigned char*>(key.data()), 24) == 18;
}

bool valid_ws_text(std::string_view bytes) {
    for (std::size_t index = 0; index < bytes.size();) {
        const auto first = static_cast<unsigned char>(bytes[index]);
        if (first < 0x80) { ++index; continue; }
        const std::size_t remaining = first >= 0xc2 && first <= 0xdf ? 1 :
            first >= 0xe0 && first <= 0xef ? 2 :
            first >= 0xf0 && first <= 0xf4 ? 3 : 0;
        if (remaining == 0 || remaining >= bytes.size() - index)
            return false;
        const auto second = static_cast<unsigned char>(bytes[index + 1]);
        if (second < 0x80 || second > 0xbf ||
            (first == 0xe0 && second < 0xa0) ||
            (first == 0xed && second > 0x9f) ||
            (first == 0xf0 && second < 0x90) ||
            (first == 0xf4 && second > 0x8f))
            return false;
        for (std::size_t offset = 2; offset <= remaining; ++offset) {
            const auto continuation = static_cast<unsigned char>(bytes[index + offset]);
            if (continuation < 0x80 || continuation > 0xbf)
                return false;
        }
        index += remaining + 1;
    }
    return true;
}

std::string bounded_queue_target(std::string_view target) {
    // The wire target is a byte sequence. A 512-byte slice can split UTF-8,
    // making the CLI's JSON line undecodable. Project non-ASCII bytes as
    // complete ASCII percent escapes before applying the display bound.
    constexpr std::size_t limit = 512;
    constexpr std::string_view hex = "0123456789abcdef";
    std::string safe;
    safe.reserve((std::min)(target.size(), limit));
    for (unsigned char byte : target) {
        const bool escape = byte < 0x20 || byte >= 0x7f;
        const auto width = escape ? std::size_t{3} : std::size_t{1};
        if (safe.size() > limit - width)
            break;
        if (escape) {
            safe.push_back('%');
            safe.push_back(hex[byte >> 4]);
            safe.push_back(hex[byte & 15]);
        } else {
            safe.push_back(static_cast<char>(byte));
        }
    }
    return safe;
}

bool valid_capture_source_label(std::string_view label) {
    return !label.empty() && label.size() <= 64 &&
           std::all_of(label.begin(), label.end(),
                       [](unsigned char c) { return c >= 0x21 && c <= 0x7e; });
}

bool lower_hex(std::string_view value, std::size_t size) {
    return value.size() == size &&
        std::all_of(value.begin(), value.end(), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
}

std::string sha256_hex(std::string_view bytes) {
    unsigned char digest[EVP_MAX_MD_SIZE]{};
    unsigned int length = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), digest, &length, EVP_sha256(), nullptr) != 1 ||
        length != 32)
        throw std::runtime_error("Could not hash replay body");
    constexpr char hex[] = "0123456789abcdef";
    std::string output;
    output.reserve(64);
    for (unsigned index = 0; index < length; ++index) {
        output.push_back(hex[digest[index] >> 4]);
        output.push_back(hex[digest[index] & 15]);
    }
    return output;
}

bool replay_headers_match(const http::fields& fields, const ReplayPermit& permit) {
    std::size_t index = 0;
    for (const auto& field : fields) {
        if (field.name() == http::field::proxy_authorization)
            continue;
        if (index >= permit.headers.size()) return false;
        const auto& expected = permit.headers[index++];
        if (lower_ascii(std::string_view(field.name_string().data(),
                                         field.name_string().size())) !=
                lower_ascii(expected.name) ||
            std::string_view(field.value().data(), field.value().size()) != expected.value)
            return false;
    }
    return index == permit.headers.size();
}

std::vector<mapp::LiveHeader> capture_headers(const http::fields& fields) {
    std::vector<mapp::LiveHeader> headers;
    for (const auto& field : fields) {
        const auto name =
            lower_ascii(std::string_view(field.name_string().data(), field.name_string().size()));
        // The proxy credential is never an application history field.
        if (name == "proxy-authorization" || name == "proxy-authenticate")
            continue;
        // Keep only bounded, explicitly benign values on the observer surface.
        // The project writer repeats this projection before persistence.
        const auto value = std::string_view(field.value().data(), field.value().size());
        const bool printable = value.size() <= 256 &&
                               std::all_of(value.begin(), value.end(),
                                           [](unsigned char c) { return c >= 0x20 && c <= 0x7e; });
        const bool coding = name == "content-encoding" &&
                            (value == "gzip" || value == "br" || value == "deflate" ||
                             value == "zstd" || value == "identity");
        const bool benign = coding || name == "content-type" || name == "content-length" ||
                            name == "accept" || name == "user-agent" || name == "x-fixture-id" ||
                            name == "x-repeat";
        const bool numeric_length =
            name != "content-length" ||
            (!value.empty() && std::all_of(value.begin(), value.end(),
                                           [](unsigned char c) { return c >= '0' && c <= '9'; }));
        headers.push_back(
            {std::string(field.name_string().data(), field.name_string().size()),
             benign && printable && numeric_length ? std::string(value) : "[redacted]"});
    }
    return headers;
}

template <class Message>
std::optional<std::uint64_t> declared_content_length(const Message& message) {
    if (!message.has_content_length())
        return std::nullopt;
    const auto value = message.base()[http::field::content_length];
    std::uint64_t parsed = 0;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (result.ec == std::errc{} && result.ptr == value.data() + value.size())
        return parsed;
    return std::nullopt;
}

template <class Message>
mapp::LiveBody capture_body(const Message& message, std::uint64_t observed,
                            bool complete = true) {
    mapp::LiveBody body;
    body.observed_bytes = observed;
    body.retained_bytes = 0;
    body.known_total = declared_content_length(message);
    if (complete && !body.known_total)
        body.known_total = observed;
    const auto extent = body.known_total.value_or(observed);
    if (!complete)
        body.availability = mapp::LiveBodyAvailability::incomplete_transfer;
    else if (extent != 0)
        body.availability = mapp::LiveBodyAvailability::omitted_by_policy;
    if (extent != 0) {
        body.omitted_ranges.push_back({0, extent});
    }
    return body;
}

mapp::LiveRequest capture_request(const Request& request, std::uint64_t observed = 0,
                                  bool complete = true) {
    mapp::LiveRequest result;
    result.method = std::string(request.method_string().data(), request.method_string().size());
    result.target = std::string(request.target().data(), request.target().size());
    if (const auto query = result.target.find('?'); query != std::string::npos)
        result.target = result.target.substr(0, query + 1) + "[redacted]";
    result.headers = capture_headers(request.base());
    result.body = capture_body(request, observed, complete);
    return result;
}

mapp::LiveResponse capture_response(const Response& response, std::uint64_t observed,
                                    bool complete_body, bool no_body) {
    mapp::LiveResponse result;
    result.status = response.result_int();
    result.headers = capture_headers(response.base());
    result.body = capture_body(response, observed, complete_body);
    const auto advertised = declared_content_length(response);
    if (no_body) {
        result.body = {};
        result.body.known_total = 0;
    } else if (!complete_body) {
        result.body.known_total = advertised;
    } else if (advertised) {
        result.body.known_total = *advertised;
    }
    return result;
}

std::string capture_destination(const AllowedOrigin& origin) {
    if (origin.address.find(':') != std::string::npos)
        return "[" + origin.address + "]:" + std::to_string(origin.port);
    return origin.address + ":" + std::to_string(origin.port);
}

TlsDiagnostic origin_tls_diagnostic(long verify_result) {
    switch (verify_result) {
    case X509_V_ERR_CERT_HAS_EXPIRED:
    case X509_V_ERR_CRL_HAS_EXPIRED:
        return TlsDiagnostic::origin_expired;
    case X509_V_ERR_HOSTNAME_MISMATCH:
    case X509_V_ERR_IP_ADDRESS_MISMATCH:
        return TlsDiagnostic::origin_name_mismatch;
    case X509_V_OK:
        return TlsDiagnostic::origin_handshake_failed;
    default:
        return TlsDiagnostic::origin_untrusted;
    }
}

void load_single_origin_ca(SSL_CTX* context, const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        throw std::runtime_error("Origin TLS trust file is unavailable");
    const auto length = input.tellg();
    if (length <= 0 || length > 128 * 1024)
        throw std::runtime_error("Origin TLS trust file has invalid size");
    std::string contents(static_cast<std::size_t>(length), '\0');
    input.seekg(0);
    if (!input.read(contents.data(), length))
        throw std::runtime_error("Could not read origin TLS trust file");
    constexpr std::string_view begin = "-----BEGIN CERTIFICATE-----";
    constexpr std::string_view end = "-----END CERTIFICATE-----";
    const auto first = contents.find(begin);
    const auto last = contents.find(end, first == std::string::npos ? 0 : first);
    const auto whitespace = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    if (first == std::string::npos || last == std::string::npos ||
        !std::all_of(contents.begin(), contents.begin() + first, whitespace) ||
        !std::all_of(contents.begin() + last + end.size(), contents.end(), whitespace))
        throw std::runtime_error("Origin TLS trust file must contain one public CA");
    std::unique_ptr<BIO, decltype(&BIO_free)> pem{
        BIO_new_mem_buf(contents.data() + first, static_cast<int>(last + end.size() - first)),
        BIO_free};
    std::unique_ptr<X509, decltype(&X509_free)> certificate{
        pem ? PEM_read_bio_X509(pem.get(), nullptr, nullptr, nullptr) : nullptr, X509_free};
    if (!certificate || X509_check_ca(certificate.get()) <= 0 ||
        X509_STORE_add_cert(SSL_CTX_get_cert_store(context), certificate.get()) != 1)
        throw std::runtime_error("Invalid explicit origin TLS CA");
}

bool valid_project_id(const std::string& id) {
    return id.size() == 32 && std::all_of(id.begin(), id.end(), [](unsigned char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

bool valid_limits(const ListenerConfig& config, bool service) {
    return config.connection_limit > 0 && config.connection_limit <= 4096 &&
           config.idle_timeout >= std::chrono::milliseconds{1} &&
           config.idle_timeout <= std::chrono::seconds{60} &&
           config.intercept_queue_limit > 0 &&
           config.intercept_queue_limit <= (service ? 64 : max_buffered_forwarding_connections) &&
           config.intercept_timeout >= std::chrono::milliseconds{100} &&
           config.intercept_timeout <= std::chrono::seconds{service ? 120 : 30};
}

std::string lower_ascii(std::string_view value) {
    std::string result(value);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
    });
    return result;
}

template <class Message> bool unambiguous_framing(const Message& request);
bool unsafe_connection_nominations(const http::fields& fields);

bool editable_header_name(std::string_view name) {
    if (name.empty() || name.size() > 128)
        return false;
    for (unsigned char c : name) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') ||
              std::string_view{"!#$%&'*+-.^_`|~"}.find(static_cast<char>(c)) !=
                  std::string_view::npos))
            return false;
    }
    const auto lower = lower_ascii(name);
    // Routing, authentication to this proxy, hop semantics and framing are
    // frozen after access and scope admission. Body replacement rebuilds CL.
    for (auto locked : {"host", "proxy-authorization", "proxy-authenticate",
                        "content-length", "transfer-encoding", "trailer", "connection",
                        "proxy-connection", "keep-alive", "upgrade", "te", "expect",
                        "content-encoding", "content-range"}) {
        if (lower == locked)
            return false;
    }
    return true;
}

bool editable_header_value(std::string_view value) {
    return value.size() <= 4096 &&
           std::all_of(value.begin(), value.end(),
                       [](unsigned char c) { return c == '\t' || (c >= 0x20 && c <= 0x7e); });
}

std::vector<std::pair<std::string, std::string>> locked_fields(const http::fields& fields) {
    std::vector<std::pair<std::string, std::string>> answer;
    for (const auto& field : fields) {
        const std::string name(field.name_string().data(), field.name_string().size());
        if (!editable_header_name(name))
            answer.emplace_back(lower_ascii(name),
                                std::string(field.value().data(), field.value().size()));
    }
    std::sort(answer.begin(), answer.end());
    return answer;
}

template <class Message>
bool valid_edited_header(Message& candidate, const Message& previous, std::size_t limit) {
    if (candidate.version() != previous.version() ||
        locked_fields(candidate.base()) != locked_fields(previous.base()) ||
        !unambiguous_framing(candidate) || unsafe_connection_nominations(candidate.base()))
        return false;
    for (const auto& field : candidate.base()) {
        const std::string_view name(field.name_string().data(), field.name_string().size());
        const std::string_view value(field.value().data(), field.value().size());
        if (!editable_header_value(value) ||
            (editable_header_name(name) && name.size() > 128))
            return false;
    }
    std::string wire;
    return serialize_queued_header(candidate, wire) && wire.size() <= limit;
}

template <class Message>
bool apply_rewrite_headers(Message& message, const RewritePolicy* policy,
                           RewriteTarget target, std::string_view project,
                           std::uint64_t generation, const ScopeInput& input,
                           std::size_t limit,
                           std::optional<typename Message::header_type>* original_header = nullptr) {
    if (!policy) return true;
    try {
        Message prior;
        prior.base() = message.base();
        prior.version(message.version());
        std::vector<std::pair<std::string, std::string>> changed;
        for (const auto& field : message.base()) {
            const std::string name(field.name_string().data(), field.name_string().size());
            const std::string_view value(field.value().data(), field.value().size());
            const auto result = policy->apply(target, project, generation, input, name, value);
            if (!result) return false;
            if (result.value != value) {
                if (!editable_header_name(name) || message.base().count(name) != 1)
                    return false;
                changed.emplace_back(name, std::move(result.value));
            }
        }
        if (!changed.empty() && original_header)
            *original_header = prior.base();
        for (const auto& [name, value] : changed)
            message.set(name, value);
        return changed.empty() || valid_edited_header(message, prior, limit);
    } catch (...) { return false; }
}

// HTTP/1.1 framing fields are checked before any origin dial. Repeated
// Content-Length or mixed Content-Length/Transfer-Encoding is rejected even
// if a parser could otherwise choose one interpretation.
template <class Message> bool unambiguous_framing(const Message& request) {
    std::size_t lengths = 0;
    std::size_t encodings = 0;
    for (const auto& field : request.base()) {
        if (field.name() == http::field::content_length) {
            ++lengths;
            const auto value = std::string_view(field.value().data(), field.value().size());
            if (value.empty() || value.size() > 20 ||
                !std::all_of(value.begin(), value.end(),
                             [](unsigned char c) { return c >= '0' && c <= '9'; }))
                return false;
            std::uint64_t parsed_length = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(),
                                                parsed_length);
            if (parsed.ec != std::errc{} ||
                parsed.ptr != value.data() + value.size())
                return false;
        }
        if (field.name() == http::field::transfer_encoding) {
            ++encodings;
            const auto value = std::string_view(field.value().data(), field.value().size());
            // Beast removes chunk framing but does not decode other transfer
            // codings. Forwarding one unchanged would misdescribe the body.
            if (lower_ascii(value) != "chunked")
                return false;
        }
    }
    return lengths <= 1 && encodings <= 1 && !(lengths && encodings);
}

std::vector<std::string> connection_tokens(const http::fields& fields);

template <class Message>
std::optional<std::vector<std::string>> declared_trailers(const Message& request) {
    std::vector<std::string> names;
    const auto nominated = connection_tokens(request.base());
    std::size_t declarations = 0;
    for (const auto& field : request.base()) {
        if (field.name() != http::field::trailer)
            continue;
        if (++declarations != 1 || field.value().size() > 1024 || !request.chunked())
            return std::nullopt;
        std::string_view remaining(field.value().data(), field.value().size());
        while (!remaining.empty()) {
            const auto comma = remaining.find(',');
            auto token = remaining.substr(0, comma);
            const auto first = token.find_first_not_of(" \t");
            if (first == std::string_view::npos)
                return std::nullopt;
            token.remove_prefix(first);
            token.remove_suffix(token.size() - token.find_last_not_of(" \t") - 1);
            if (token.empty() || token.size() > 64 ||
                !std::all_of(token.begin(), token.end(), [](unsigned char c) {
                    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                           (c >= '0' && c <= '9') || c == '-';
                }))
                return std::nullopt;
            auto name = lower_ascii(token);
            if (name == "host" || name == "content-length" || name == "transfer-encoding" ||
                name == "trailer" || name == "connection" || name == "proxy-connection" ||
                name == "proxy-authorization" || name == "authorization" ||
                name == "proxy-authenticate" || name == "keep-alive" || name == "cookie" ||
                name == "upgrade" || name == "te" ||
                std::find(nominated.begin(), nominated.end(), name) != nominated.end() ||
                request.base().count(beast::string_view(name.data(), name.size())) != 0 ||
                std::find(names.begin(), names.end(), name) != names.end())
                return std::nullopt;
            names.push_back(std::move(name));
            if (names.size() > 16)
                return std::nullopt;
            if (comma == std::string_view::npos)
                break;
            remaining.remove_prefix(comma + 1);
        }
    }
    return names;
}

std::vector<std::string> connection_tokens(const http::fields& fields) {
    std::vector<std::string> connection_fields;
    for (const auto& field : fields) {
        // Some explicitly configured proxy clients still send the legacy
        // Proxy-Connection field. Treat its nominations as hop-local too.
        if (field.name() != http::field::connection &&
            field.name() != http::field::proxy_connection)
            continue;
        std::string_view remaining(field.value().data(), field.value().size());
        while (!remaining.empty()) {
            const auto comma = remaining.find(',');
            auto token = remaining.substr(0, comma);
            const auto first = token.find_first_not_of(" \t");
            if (first != std::string_view::npos) {
                token.remove_prefix(first);
                token.remove_suffix(token.size() - token.find_last_not_of(" \t") - 1);
                connection_fields.push_back(lower_ascii(token));
            }
            if (comma == std::string_view::npos)
                break;
            remaining.remove_prefix(comma + 1);
        }
    }
    return connection_fields;
}

bool unsafe_connection_nominations(const http::fields& fields) {
    for (const auto& name : connection_tokens(fields)) {
        if (name == "host" || name == "content-length" || name == "transfer-encoding" ||
            name == "trailer" || name == "proxy-authorization" || name == "proxy-authenticate" ||
            name == "authorization" || name == "expect")
            return true;
    }
    return false;
}

void strip_hop_by_hop(http::fields& fields) {
    const auto connection_fields = connection_tokens(fields);
    for (const auto& name : connection_fields)
        fields.erase(beast::string_view(name.data(), name.size()));
    fields.erase(http::field::connection);
    fields.erase("Proxy-Connection");
    fields.erase("Keep-Alive");
    fields.erase("Proxy-Authenticate");
    fields.erase("Proxy-Authorization");
    fields.erase(http::field::upgrade);
    fields.erase(http::field::te);
    // Transfer-Encoding is deliberately rebuilt on this hop by Beast's
    // serializer when the decoded message is marked chunked.
}

struct Run;
struct H2ClientConnection;
struct H2Stream;
struct WsBridge;

struct Session : std::enable_shared_from_this<Session> {
    std::weak_ptr<Run> owner;
    // A delayed callback retains the identity of the accepted socket even
    // after the Listener restarts for another project or generation.
    const std::string project_id;
    const std::uint64_t generation;
    std::size_t id;
    tcp::socket socket;
    asio::steady_timer timer;
    asio::steady_timer intercept_timer;
    asio::steady_timer remote_expiry_timer;
    std::shared_ptr<const RemoteClientPrincipal> remote_principal;
    const std::chrono::milliseconds idle_timeout;
    const std::uint32_t header_limit;
    const std::size_t body_limit;
    bool origin_stream_counted = false;
    bool transferring = false;
    void release_origin_stream();
    void limit_headers(detail::H2Wire& wire) const;
    void check_header_error(const ErrorCode& error) const;
    std::optional<std::uint64_t> intercept_id;
    std::shared_ptr<WsBridge> ws_bridge;
    std::chrono::steady_clock::time_point paused_at{};
    std::optional<mapp::LiveOutcome> pause_failure_outcome;
    ScopePhase intercept_phase = ScopePhase::request;
    std::shared_ptr<const AccessGate> access;
    std::optional<ReplayPermit> replay_permit;
    bool replay_used = false;
    std::shared_ptr<const ScopePolicy> scope;
    std::shared_ptr<const RewritePolicy> rewrite;
    std::shared_ptr<mapp::LiveCapture> capture;
    std::string capture_source_label;
    std::optional<std::uint64_t> exchange_id;
    std::chrono::steady_clock::time_point exchange_started{};
    bool capture_gap = false;
    beast::flat_buffer client_buffer;
    beast::flat_buffer upstream_buffer;
    std::unique_ptr<http::request_parser<http::buffer_body>> request_parser;
    std::unique_ptr<Request> request;
    std::unique_ptr<Request> request_source;
    std::unique_ptr<Request> request_original_metadata;
    std::unique_ptr<http::request_serializer<http::dynamic_body>> request_serializer;
    std::unique_ptr<http::response<http::empty_body>> continue_response;
    std::optional<Authorization> authorized_request;
    std::vector<std::string> trailer_names;
    http::fields outbound_trailers;
    std::unique_ptr<http::response_parser<http::buffer_body>> response_parser;
    std::unique_ptr<Response> response;
    std::unique_ptr<Response> response_source;
    std::unique_ptr<Response> response_origin_metadata;
    bool body_preparing = false;
    bool body_ready = false;
    bool auto_rewrite_body = false;
    bool auto_body_required = false;
    bool auto_body_staged = false;
    bool replay_body_preparing = false;
    std::string source_body;
    std::string staged_body;
    std::vector<mapp::LiveHeader> origin_response_headers;
    bool origin_response_headers_set = false;
    std::unique_ptr<http::response_serializer<http::dynamic_body>> response_serializer;
    std::vector<std::string> response_trailer_names;
    http::fields outbound_response_trailers;
    std::unique_ptr<http::response<http::string_body>> error_response;
    std::unique_ptr<tcp::socket> upstream;
    std::shared_ptr<UpstreamOperation> upstream_operation;
    std::optional<UpstreamRoute> selected_upstream_route;
    std::unique_ptr<ssl::context> client_tls_context;
    std::shared_ptr<TlsStream> client_tls;
    std::shared_ptr<TlsStream> upstream_tls;
    std::shared_ptr<H2ClientConnection> h2_connection;
    std::shared_ptr<detail::H2Wire> h2_origin_wire;
    std::int32_t h2_origin_stream_id = 0;
    std::deque<std::string> h2_response_chunks;
    std::string h2_active_response_chunk;
    std::size_t h2_response_queued = 0;
    bool h2_response_ended = false;
    bool h2_response_writing = false;
    bool h2_request_finished = false;
    bool h2_request_wire_finished = false;
    bool h2_request_end_on_headers = false;
    std::size_t h2_prepared_offset = 0;
    std::size_t h2_prepared_response_offset = 0;
    ErrorCode h2_request_terminal_error;
    std::optional<ServerCertificate> issued_leaf;
    std::string inspection_host;
    bool inspection_requested = false;
    bool inspection_active = false;
    bool origin_tls_ready = false;
    bool origin_h2 = false;
    std::size_t h2_interim_count = 0;
    bool client_h2 = false;
    bool inspection_counted = false;
    bool client_keep_alive = false;
    bool head_request = false;
    bool generated_continue = false;
    bool tunnel_active = false;
    bool client_tunnel_eof = false;
    bool upstream_tunnel_eof = false;
    std::array<char, tunnel_chunk_bytes> client_tunnel_bytes{};
    std::array<char, tunnel_chunk_bytes> upstream_tunnel_bytes{};
    std::array<char, transfer_chunk_bytes> request_bytes{};
    std::array<char, transfer_chunk_bytes> response_bytes{};
    std::uint64_t request_observed = 0;
    std::uint64_t request_sent = 0;
    std::uint64_t response_observed = 0;
    std::uint64_t response_sent_bytes = 0;
    std::uint64_t last_original_capture = 0;
    std::uint64_t last_request_capture = 0;
    std::uint64_t last_received_capture = 0;
    std::uint64_t last_delivered_capture = 0;
    bool request_header_sent = false;
    bool response_header_sent = false;
    bool capture_allowed = true;
    bool response_capture_excluded = false;
    std::string scoped_host;
    std::uint16_t scoped_port = 0;
    std::string scoped_path;
    std::string scoped_method;
    std::string scoped_media;
    std::array<char, 1> first_byte{};
    bool closed = false;

    Session(std::shared_ptr<Run> run, std::size_t session_id, tcp::socket accepted,
            std::chrono::milliseconds idle_timeout,
            std::shared_ptr<const RemoteClientPrincipal> principal = {});
    [[nodiscard]] bool remote_current() const noexcept;
    void arm_remote_expiry();
    void start();
    void refresh_idle_timer();
    void read_request();
    void handle_request_header();
    void begin_websocket(const Authorization& authorized);
    void handshake_websocket_origin();
    void read_request_body();
    void finish_request();
    bool maybe_pause(ScopePhase phase, const ScopeInput& input);
    void begin_pause(std::uint64_t queue_id, ScopePhase phase,
                     std::chrono::milliseconds timeout);
    void resolve_pause(InterceptDecision decision, mapp::LiveOutcome outcome);
    [[nodiscard]] bool can_prepare_body() const;
    void read_prepared_body();
    bool start_auto_body(ScopePhase phase);
    void finish_auto_body();
    void start_replay_body();
    void finish_replay_body();
    void write_prepared_request_body();
    void write_prepared_response_body();
    void connect_origin();
    void connect_authorized_origin(void (Session::*on_ready)());
    void connect_tunnel();
    void prepare_inspection();
    void connect_inspected_origin();
    void handshake_inspected_origin();
    void send_inspection_established();
    void handshake_inspection_client();
    void read_inspected_request();
    void handle_inspected_header();
    void read_inspected_body();
    void finish_inspected_request();
    void record_origin_tls_failure();
    bool inspection_ca_unchanged();
    void send_tunnel_established();
    void flush_tunnel_prefix();
    void start_tunnel_relay();
    void read_tunnel_client();
    void read_tunnel_upstream();
    void finish_tunnel_leg(bool client_leg);
    void write_origin_request();
    void write_h2_origin_request();
    void on_h2_origin(detail::H2Wire::Event event);
    void forward_h2_request_chunk(std::size_t size, ErrorCode terminal_error);
    void feed_h2_prepared_body();
    void finish_h2_request_stream();
    void write_h2_response_header();
    void write_h2_response_chunk();
    void stream_request_body();
    void forward_request_chunk(std::size_t size, ErrorCode terminal_error = {});
    void finish_request_stream();
    void read_response();
    void handle_response_header();
    void write_response(bool interim);
    void stream_response_body();
    void forward_response_chunk(std::size_t size, ErrorCode terminal_error = {});
    void finish_response_stream();
    void response_sent(bool interim);
    void send_error(http::status status);
    void close();
    bool admit_capture();
    bool apply_request_scope(const Authorization& authorized, std::string_view method,
                             std::string_view target, bool inspected);
    ScopeInput response_scope_input(const Response& response);
    void capture_original_request(bool complete_body);
    void capture_transmitted_request(bool complete_body = true);
    void capture_received_response(const Response& origin, bool complete_body);
    void capture_delivered_response(bool complete_body = true);
    void capture_delivered_error_response();
    void finish_capture(mapp::LiveOutcome outcome);
    void note_capture_failure(bool admission);

    template <class Function> void with_client_stream(Function&& function) {
        if (inspection_active)
            function(*client_tls);
        else
            function(socket);
    }
    template <class Function> void with_upstream_stream(Function&& function) {
        if (inspection_requested)
            function(*upstream_tls);
        else
            function(*upstream);
    }
};

// Both peers use Beast's independent WebSocket state machines. Frame masking,
// fragmentation, compression and control handling never pass through an HTTP
// body parser. A peer owns one bounded logical-message read at a time.
struct WsPeer {
    using Handshake = std::function<void(const ErrorCode&, const websocket::response_type&)>;
    using Accept = std::function<void(const ErrorCode&, const websocket::response_type&)>;
    using Read = std::function<void(const ErrorCode&, bool, std::string)>;
    using Write = std::function<void(const ErrorCode&)>;
    virtual ~WsPeer() = default;
    virtual void handshake(std::string host, std::string target,
                           std::vector<mapp::LiveHeader> headers,
                           std::size_t header_limit, Handshake done) = 0;
    virtual void accept(websocket::request_type request, std::string prefetched,
                        std::string subprotocol, Accept done) = 0;
    virtual void read(Read done) = 0;
    virtual void write(std::shared_ptr<std::string> bytes, bool text, Write done) = 0;
    virtual void observe_close(std::function<void(websocket::close_reason)> observer) = 0;
    [[nodiscard]] virtual websocket::close_reason close_reason() const = 0;
    virtual void close(websocket::close_reason reason, Write done) = 0;
};

// Beast normalizes HTTP fields during its client handshake. Count decrypted
// origin header octets before its parser can trim whitespace or discard wire
// spelling. The first frame may share a socket read with CRLFCRLF; those frame
// bytes do not count toward the header budget and are passed through intact.
template <class Next> class BoundedWsStream {
    Next& next_;
    std::size_t header_limit_ = max_header_bytes;
    std::size_t header_bytes_ = 0;
    unsigned delimiter_ = 0;
    bool counting_ = false;
    bool rejected_ = false;

    bool account(asio::mutable_buffer bytes, std::size_t size) {
        const auto* data = static_cast<const char*>(bytes.data());
        for (std::size_t index = 0; index < size && counting_; ++index) {
            if (++header_bytes_ > header_limit_) {
                rejected_ = true;
                return false;
            }
            const char byte = data[index];
            if (delimiter_ == 0)
                delimiter_ = byte == '\r' ? 1 : 0;
            else if (delimiter_ == 1)
                delimiter_ = byte == '\n' ? 2 : byte == '\r' ? 1 : 0;
            else if (delimiter_ == 2)
                delimiter_ = byte == '\r' ? 3 : 0;
            else if (byte == '\n')
                counting_ = false;
            else
                delimiter_ = byte == '\r' ? 1 : 0;
        }
        return true;
    }

    template <class Buffers> asio::mutable_buffer first(const Buffers& buffers) const {
        for (auto entry = asio::buffer_sequence_begin(buffers);
             entry != asio::buffer_sequence_end(buffers); ++entry) {
            asio::mutable_buffer buffer(*entry);
            if (buffer.size()) return buffer;
        }
        return {};
    }

  public:
    using executor_type = typename Next::executor_type;
    explicit BoundedWsStream(Next& next) : next_(next) {}
    executor_type get_executor() noexcept { return next_.get_executor(); }
    Next& next_layer() noexcept { return next_; }
    const Next& next_layer() const noexcept { return next_; }

    void begin_header(std::size_t limit) {
        header_limit_ = limit;
        header_bytes_ = 0;
        delimiter_ = 0;
        counting_ = true;
        rejected_ = false;
    }

    template <class Buffers, class Handler>
    void async_read_some(const Buffers& buffers, Handler&& handler) {
        if (!counting_ || asio::buffer_size(buffers) == 0) {
            next_.async_read_some(buffers, std::forward<Handler>(handler));
            return;
        }
        if (rejected_) {
            auto executor = asio::get_associated_executor(handler, next_.get_executor());
            asio::post(executor,
                [handler = std::forward<Handler>(handler)]() mutable {
                    handler(http::error::header_limit, 0);
                });
            return;
        }
        const auto buffer = first(buffers);
        const auto bounded = asio::buffer(buffer,
            (std::min)(buffer.size(), header_limit_ - header_bytes_ + 1));
        auto slot = asio::get_associated_cancellation_slot(handler);
        auto executor = asio::get_associated_executor(handler, next_.get_executor());
        next_.async_read_some(bounded, asio::bind_executor(executor,
            asio::bind_cancellation_slot(slot,
                [this, buffer, handler = std::forward<Handler>(handler)](
                    ErrorCode error, std::size_t size) mutable {
                    if (!error && !account(buffer, size)) {
                        error = http::error::header_limit;
                        size = 0;
                    }
                    handler(error, size);
                })));
    }

    template <class Buffers, class Handler>
    void async_write_some(const Buffers& buffers, Handler&& handler) {
        next_.async_write_some(buffers, std::forward<Handler>(handler));
    }

    template <class Buffers> std::size_t read_some(const Buffers& buffers, ErrorCode& error) {
        if (!counting_ || asio::buffer_size(buffers) == 0)
            return next_.read_some(buffers, error);
        if (rejected_) {
            error = http::error::header_limit;
            return 0;
        }
        const auto buffer = first(buffers);
        const auto size = next_.read_some(asio::buffer(buffer,
            (std::min)(buffer.size(), header_limit_ - header_bytes_ + 1)), error);
        if (!error && !account(buffer, size)) {
            error = http::error::header_limit;
            return 0;
        }
        return size;
    }

    template <class Buffers> std::size_t read_some(const Buffers& buffers) {
        ErrorCode error;
        const auto size = read_some(buffers, error);
        if (error) throw boost::system::system_error(error);
        return size;
    }
    template <class Buffers> std::size_t write_some(const Buffers& buffers, ErrorCode& error) {
        return next_.write_some(buffers, error);
    }
    template <class Buffers> std::size_t write_some(const Buffers& buffers) {
        return next_.write_some(buffers);
    }
};

template <class Next>
void teardown(beast::role_type role, BoundedWsStream<Next>& stream, ErrorCode& error) {
    using websocket::teardown;
    teardown(role, stream.next_layer(), error);
}
template <class Next, class Handler>
void async_teardown(beast::role_type role, BoundedWsStream<Next>& stream,
                    Handler&& handler) {
    using websocket::async_teardown;
    async_teardown(role, stream.next_layer(), std::forward<Handler>(handler));
}

template <class Next>
struct WsPeerImpl final : WsPeer, std::enable_shared_from_this<WsPeerImpl<Next>> {
    BoundedWsStream<Next> bounded;
    websocket::stream<BoundedWsStream<Next>&> stream;
    beast::flat_buffer buffer{max_ws_message_bytes};
    websocket::request_type server_request;
    websocket::response_type client_response;
    websocket::response_type server_response;

    WsPeerImpl(Next& next, std::chrono::milliseconds idle) : bounded(next), stream(bounded) {
        websocket::permessage_deflate deflate;
        deflate.client_enable = true;
        deflate.server_enable = true;
        stream.set_option(deflate);
        websocket::stream_base::timeout timeout;
        timeout.handshake_timeout = std::chrono::seconds(10);
        timeout.idle_timeout = idle;
        timeout.keep_alive_pings = true;
        stream.set_option(timeout);
        stream.read_message_max(max_ws_message_bytes);
        stream.auto_fragment(true);
    }

    void handshake(std::string host, std::string target,
                   std::vector<mapp::LiveHeader> headers,
                   std::size_t header_limit, Handshake done) override {
        bounded.begin_header(header_limit);
        stream.set_option(websocket::stream_base::decorator(
            [headers = std::move(headers)](websocket::request_type& request) {
                for (const auto& header : headers)
                    request.set(header.name, header.value);
            }));
        auto self = this->shared_from_this();
        stream.async_handshake(client_response, host, target,
            [self, done = std::move(done)](const ErrorCode& error) {
                done(error, self->client_response);
            });
    }

    void accept(websocket::request_type request, std::string prefetched,
                std::string subprotocol, Accept done) override {
        server_request = std::move(request);
        stream.set_option(websocket::stream_base::decorator(
            [this, subprotocol = std::move(subprotocol)](websocket::response_type& response) {
                if (!subprotocol.empty())
                    response.set("Sec-WebSocket-Protocol", subprotocol);
                server_response = response;
            }));
        auto self = this->shared_from_this();
        auto completed = [self, done = std::move(done)](const ErrorCode& error) {
            done(error, self->server_response);
        };
        if (prefetched.empty())
            stream.async_accept(server_request, std::move(completed));
        else
            stream.async_accept(asio::buffer(prefetched), std::move(completed));
    }

    void read(Read done) override {
        auto self = this->shared_from_this();
        stream.async_read(buffer,
            [self, done = std::move(done)](const ErrorCode& error, std::size_t) {
                if (error) {
                    done(error, false, {});
                    return;
                }
                const bool text = self->stream.got_text();
                auto bytes = beast::buffers_to_string(self->buffer.data());
                self->buffer.consume(self->buffer.size());
                done(error, text, std::move(bytes));
            });
    }

    void write(std::shared_ptr<std::string> bytes, bool text, Write done) override {
        stream.text(text);
        auto self = this->shared_from_this();
        const auto output = asio::buffer(*bytes);
        stream.async_write(output,
            [self, bytes = std::move(bytes), done = std::move(done)](
                const ErrorCode& error, std::size_t) { done(error); });
    }

    void observe_close(std::function<void(websocket::close_reason)> observer) override {
        stream.control_callback([this, observer = std::move(observer)](
            websocket::frame_type kind, beast::string_view) {
            if (kind == websocket::frame_type::close)
                observer(stream.reason());
        });
    }

    websocket::close_reason close_reason() const override {
        return stream.reason();
    }

    void close(websocket::close_reason reason, Write done) override {
        auto self = this->shared_from_this();
        stream.async_close(std::move(reason),
            [self, done = std::move(done)](const ErrorCode& error) { done(error); });
    }
};

struct WsBridge : std::enable_shared_from_this<WsBridge> {
    std::weak_ptr<Session> session;
    // Session owns this bridge until close; callbacks own the bridge. This
    // anchor keeps the borrowed TCP/TLS transports alive through cancelled
    // Beast completions after Run removes the Session from its active map.
    std::shared_ptr<Session> transport_anchor;
    std::shared_ptr<WsPeer> client;
    std::shared_ptr<WsPeer> origin;
    std::size_t retained_limit = max_ws_retained_bytes;
    std::size_t edit_limit = max_ws_message_bytes;
    std::array<std::optional<mapp::LiveWsMessage>, 2> pending;
    std::array<std::shared_ptr<const RewritePolicy>, 2> pending_rewrite;
    std::string offered_subprotocols;
    std::array<std::optional<std::uint64_t>, 2> pause_ids;
    std::array<std::shared_ptr<std::string>, 2> source_payload;
    std::array<std::shared_ptr<std::string>, 2> staged_payload;
    std::array<bool, 2> pause_text{};
    std::array<std::unique_ptr<asio::steady_timer>, 2> pause_timers;
    std::array<std::chrono::steady_clock::time_point, 2> paused_at{};
    std::uint64_t next_ordinal = 1;
    bool closed = false;
    bool close_started = false;
    bool client_closed = false;
    bool origin_closed = false;
    bool idle_counted = false;

    WsBridge(const std::shared_ptr<Session>& owner, std::shared_ptr<WsPeer> client_peer,
             std::shared_ptr<WsPeer> origin_peer)
        : session(owner), transport_anchor(owner), client(std::move(client_peer)),
          origin(std::move(origin_peer)) {}
    void start();
    void on_origin(const ErrorCode& error, const websocket::response_type& response);
    void on_client(const ErrorCode& error, const websocket::response_type& response);
    void read(std::size_t direction);
    void on_read(std::size_t direction, const ErrorCode& error, bool text, std::string bytes);
    void on_control_close(std::size_t direction, websocket::close_reason reason);
    void on_write(std::size_t direction, const ErrorCode& error, std::size_t size,
                  std::string transmitted);
    void note_idle_timeout(const ErrorCode& error);
    void write(std::size_t direction, std::shared_ptr<std::string> payload, bool text);
    bool maybe_pause(std::size_t direction, std::shared_ptr<std::string> original,
                     std::shared_ptr<std::string> staged, bool text);
    void begin_pause(std::size_t direction, std::uint64_t id,
                     std::shared_ptr<std::string> original,
                     std::shared_ptr<std::string> staged, bool text,
                     std::chrono::milliseconds timeout);
    void resolve_pause(std::uint64_t id, InterceptDecision decision,
                       mapp::LiveOutcome outcome);
    [[nodiscard]] std::optional<std::size_t> paused_direction(std::uint64_t id) const;
    [[nodiscard]] InterceptView view_pause(std::uint64_t id,
                                           std::chrono::milliseconds timeout) const;
    [[nodiscard]] InterceptEditResult edit_pause(std::uint64_t id,
                                                 const InterceptEdit& edit);
    void finish(mapp::LiveOutcome outcome);
};

struct Run : ServiceBudget::Source, std::enable_shared_from_this<Run> {
    asio::io_context context{1};
    tcp::acceptor acceptor{context};
    asio::executor_work_guard<asio::io_context::executor_type> work{asio::make_work_guard(context)};
    std::thread worker;
    std::unordered_map<std::size_t, std::shared_ptr<Session>> sessions;
    std::size_t next_session_id = 1;
    bool accepting = true; // accessed only by the io_context worker
    struct PendingIntercept {
        InterceptItem item;
        std::weak_ptr<Session> session;
        std::weak_ptr<H2Stream> h2_stream;
        std::weak_ptr<WsBridge> ws_bridge;
        std::size_t ws_bytes = 0;
    };
    std::map<std::uint64_t, PendingIntercept> pending_intercepts;
    std::size_t ws_pending_bytes = 0;
    const std::size_t intercept_queue_limit;
    const std::chrono::milliseconds intercept_timeout;
    std::atomic<bool> interception_enabled{false};
    std::atomic<std::size_t> pending_intercept_count{0};
    const std::string project_id;
    const std::uint64_t generation;
    const bool service_internal_only;
    std::shared_ptr<const AccessGate> access;
    std::optional<AccessConfig> replay_access_template;
    struct PendingReplay {
        ReplayPermit permit;
        std::shared_ptr<const AccessGate> gate;
        std::chrono::steady_clock::time_point expires;
    };
    std::optional<PendingReplay> pending_replay; // worker only; at most one.
    std::shared_ptr<const ScopePolicy> scope;
    std::shared_ptr<const RewritePolicy> rewrite;
    std::optional<UpstreamConfig> upstream_config;
    std::shared_ptr<CredentialProvider> credential_provider;
    AllowedOrigin listener_endpoint;
    std::shared_ptr<mapp::LiveCapture> capture;
    std::string capture_source_label;
    bool ws_retain_payload = false;
    std::shared_ptr<LocalCa> inspection_ca;
    std::optional<LocalCa::ListenerLease> inspection_lease;
    std::unique_ptr<ssl::context> origin_tls_context;
    std::string inspection_ca_fingerprint;
    std::size_t connection_limit;
    std::chrono::milliseconds idle_timeout;
    std::shared_ptr<ServiceBudget::Partition> partition;
    ServiceLimits limits;
    std::atomic<std::size_t> active_streams{0};
    std::atomic<std::size_t> connection_refusals{0}, stream_refusals{0}, queue_refusals{0};
    std::atomic<std::size_t> header_refusals{0}, idle_expiries{0}, intercept_expiries{0};
    std::atomic<std::size_t> transfer_failures{0}, capture_gaps{0}, body_refusals{0};

    // Admissions and removals are serialized on this project's worker.
    bool admit_stream() {
        if (active_streams >= limits.streams) {
            ++stream_refusals;
            return false;
        }
        ++active_streams;
        return true;
    }

    void resource_status(ListenerStatus& status) const override {
        status.active_connections = active.load();
        status.pending_intercepts = pending_intercept_count.load();
        status.capture_admission_failures = capture_admission_failures.load();
        status.active_streams = active_streams.load();
        status.connection_refusals = connection_refusals.load();
        status.stream_refusals = stream_refusals.load();
        status.queue_refusals = queue_refusals.load();
        status.header_refusals = header_refusals.load();
        status.body_refusals = body_refusals.load();
        status.idle_expiries = idle_expiries.load();
        status.intercept_expiries = intercept_expiries.load();
        status.transfer_failures = transfer_failures.load();
        status.capture_gaps = capture_gaps.load();
    }

    std::atomic<std::size_t> active{0};
    std::atomic<std::size_t> active_tunnels{0};
    std::atomic<std::size_t> active_inspections{0};
    std::atomic<std::size_t> origin_tls_verification_failures{0};
    std::atomic<std::size_t> origin_tls_handshake_failures{0};
    std::atomic<std::size_t> client_tls_handshake_failures{0};
    std::atomic<std::size_t> capture_failures{0};
    std::atomic<std::size_t> capture_admission_failures{0};
    std::atomic<std::size_t> route_excluded{0};
    std::atomic<std::size_t> capture_excluded{0};
    std::atomic<std::size_t> response_capture_excluded{0};
    std::atomic<std::size_t> response_header_writes_started{0};
    std::atomic<std::size_t> response_header_writes_completed{0};
    std::atomic<std::size_t> response_header_writes_failed{0};
    std::atomic<std::size_t> opaque_passthrough{0};
    std::atomic<TlsDiagnostic> last_tls_diagnostic{TlsDiagnostic::none};
    std::atomic<UpstreamError> last_upstream_error{UpstreamError::none};
    std::atomic<bool> worker_failed{false};
    std::atomic<bool> worker_finished{false};
    std::mutex active_mutex;
    std::condition_variable active_changed;
    bool emergency_requested = false; // protected by active_mutex

    Run(const ListenerConfig& config, std::shared_ptr<const AccessGate> gate,
        std::shared_ptr<const ScopePolicy> policy,
        std::shared_ptr<const RewritePolicy> rewrite_policy)
        : intercept_queue_limit(config.intercept_queue_limit),
          intercept_timeout(config.intercept_timeout),
          project_id(config.project_id), generation(config.generation),
          service_internal_only(config.service_internal_only), access(std::move(gate)),
          scope(std::move(policy)), rewrite(std::move(rewrite_policy)),
          upstream_config(config.upstream),
          credential_provider(config.credential_provider),
          capture(config.capture), capture_source_label(config.capture_source_label),
          ws_retain_payload(config.websocket_retain_payload),
          connection_limit(config.connection_limit), idle_timeout(config.idle_timeout) {
        if (config.forwarding_access)
            replay_access_template = *config.forwarding_access;
        if (config.forwarding_access && !config.forwarding_access->tls_inspection.empty()) {
            inspection_ca = config.inspection_ca;
            inspection_lease.emplace(inspection_ca->acquire_listener_lease());
            inspection_ca_fingerprint = inspection_ca->public_fingerprint_sha256();
            origin_tls_context = std::make_unique<ssl::context>(ssl::context::tls_client);
            auto* native = origin_tls_context->native_handle();
            if (SSL_CTX_set_min_proto_version(native, TLS1_2_VERSION) != 1)
                throw std::runtime_error("Could not load explicit origin TLS trust");
            load_single_origin_ca(native, config.inspection_origin_ca_pem);
            SSL_CTX_set_verify(native, SSL_VERIFY_PEER, nullptr);
            SSL_CTX_set_options(native, SSL_OP_NO_COMPRESSION);
        }
    }

    ~Run() {
        context.stop();
        if (worker.joinable())
            worker.join();
    }

    std::optional<PendingReplay> take_replay(std::string_view credential) {
        if (!pending_replay) return std::nullopt;
        if (std::chrono::steady_clock::now() >= pending_replay->expires) {
            pending_replay.reset();
            return std::nullopt;
        }
        constexpr std::string_view prefix = "Bearer ";
        const auto& token = pending_replay->permit.token;
        if (credential.size() != prefix.size() + token.size() ||
            credential.substr(0, prefix.size()) != prefix ||
            CRYPTO_memcmp(credential.data() + prefix.size(), token.data(), token.size()) != 0)
            return std::nullopt;
        auto admitted = std::move(pending_replay);
        pending_replay.reset();
        return admitted;
    }

    bool admit_session(tcp::socket socket,
                       std::shared_ptr<const RemoteClientPrincipal> principal = {}) {
        ErrorCode ignored;
        if (!accepting || service_internal_only != static_cast<bool>(principal) ||
            active.load(std::memory_order_relaxed) >= connection_limit ||
            (principal && (principal->project_id() != project_id || !principal->current()))) {
            if (accepting) ++connection_refusals;
            socket.close(ignored);
            return false;
        }
        auto id = next_session_id++;
        auto session = std::make_shared<Session>(shared_from_this(), id, std::move(socket),
                                                 idle_timeout, std::move(principal));
        sessions.emplace(id, session);
        active.fetch_add(1, std::memory_order_release);
        try {
            session->start();
        } catch (...) {
            session->close();
            return false;
        }
        return true;
    }

    void close_authenticated(std::string_view client_id) {
        std::vector<std::shared_ptr<Session>> matching;
        for (const auto& [id, session] : sessions) {
            (void)id;
            if (session->remote_principal && session->remote_principal->client_id() == client_id)
                matching.push_back(session);
        }
        for (const auto& session : matching)
            session->close();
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
                self->admit_session(std::move(socket));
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

    bool enqueue_intercept(const std::shared_ptr<Session>& session, InterceptItem item);
    bool enqueue_intercept(const std::shared_ptr<H2Stream>& stream, InterceptItem item);
    bool enqueue_ws_intercept(const std::shared_ptr<WsBridge>& bridge,
                              std::size_t direction,
                              std::shared_ptr<std::string> original,
                              std::shared_ptr<std::string> staged,
                              InterceptItem item);
    bool resolve_intercept(std::uint64_t id, InterceptDecision decision,
                           mapp::LiveOutcome outcome);
    void forget_intercept(std::uint64_t id);
    std::size_t resolve_all_intercepts(InterceptDecision decision,
                                       mapp::LiveOutcome outcome);

    void close_acceptor() {
        accepting = false;
        interception_enabled.store(false, std::memory_order_release);
        resolve_all_intercepts(InterceptDecision::drop, mapp::LiveOutcome::cancelled);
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

    // A control call that times out before the worker starts is cancelled.
    // Once started, wait for its result so a reported failure cannot later
    // forward or drop a message. The generic lifecycle helper is unchanged.
    template <class Function> bool intercept_on_worker(Function&& function) noexcept {
        try {
            if (worker_failed.load(std::memory_order_acquire) ||
                worker_finished.load(std::memory_order_acquire))
                return false;
            struct Ticket {
                std::atomic<int> state{0}; // pending, running, cancelled
                std::promise<void> done;
            };
            auto ticket = std::make_shared<Ticket>();
            auto result = ticket->done.get_future();
            std::weak_ptr<Run> owner = shared_from_this();
            asio::post(context, [owner, ticket, task = std::forward<Function>(function)]() mutable {
                int pending = 0;
                if (!ticket->state.compare_exchange_strong(pending, 1,
                                                           std::memory_order_acq_rel))
                    return;
                try {
                    if (auto self = owner.lock())
                        task(*self);
                    ticket->done.set_value();
                } catch (...) {
                    ticket->done.set_exception(std::current_exception());
                }
            });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
            while (result.wait_for(std::chrono::milliseconds{50}) != std::future_status::ready) {
                if (std::chrono::steady_clock::now() < deadline &&
                    !worker_failed.load(std::memory_order_acquire) &&
                    !worker_finished.load(std::memory_order_acquire))
                    continue;
                int pending = 0;
                if (ticket->state.compare_exchange_strong(pending, 2,
                                                          std::memory_order_acq_rel))
                    return false;
                // The task has already begun. Its short, worker-serialized
                // mutation must finish before this call reports an outcome.
                result.wait();
            }
            result.get();
            return true;
        } catch (...) {
            return false;
        }
    }
};

struct H2ClientConnection : std::enable_shared_from_this<H2ClientConnection> {
    std::weak_ptr<Session> session;
    std::shared_ptr<detail::H2Wire> wire;
    std::map<std::int32_t, std::shared_ptr<H2Stream>> streams;
    bool stopped = false;
    bool received_goaway = false;
    explicit H2ClientConnection(const std::shared_ptr<Session>& owner) : session(owner) {}
    void start();
    void shutdown();
    void on_event(detail::H2Wire::Event event);
    bool reject(std::int32_t stream_id, unsigned status);
    void remove(std::int32_t stream_id);
};

struct H2Stream : std::enable_shared_from_this<H2Stream> {
    std::weak_ptr<H2ClientConnection> client;
    const std::int32_t client_id;
    const std::size_t body_limit;
    std::shared_ptr<const RewritePolicy> rewrite;
    std::int32_t origin_id = 0;
    std::optional<Authorization> authorized;
    std::unique_ptr<Request> request;
    std::unique_ptr<Request> original_request;
    std::unique_ptr<Request> request_source;
    std::unique_ptr<Response> response;
    std::unique_ptr<Response> original_response;
    std::unique_ptr<Response> response_source;
    detail::H2Wire::Headers request_trailers;
    detail::H2Wire::Headers response_trailers;
    std::deque<std::string> pending_request;
    std::deque<std::string> pending_response;
    std::size_t pending_request_bytes = 0;
    std::size_t pending_response_bytes = 0;
    std::uint64_t request_observed = 0;
    std::uint64_t request_sent = 0;
    std::uint64_t response_observed = 0;
    std::uint64_t response_sent = 0;
    std::uint64_t last_request_observed_capture = 0;
    std::uint64_t last_request_sent_capture = 0;
    std::uint64_t last_response_observed_capture = 0;
    std::uint64_t last_response_sent_capture = 0;
    std::optional<std::uint64_t> exchange_id;
    std::chrono::steady_clock::time_point exchange_started{};
    bool capture_gap = false;
    bool capture_allowed = true;
    bool response_capture_excluded = false;
    bool request_ended = false;
    bool response_ended = false;
    bool origin_headers_sent = false;
    bool client_headers_sent = false;
    bool origin_end_on_headers = false;
    bool client_end_on_headers = false;
    bool origin_request_submitted = false;
    bool client_response_submitted = false;
    bool request_body_final_submitted = false;
    bool response_body_final_submitted = false;
    bool transferring = false;
    bool rejecting = false;
    bool feeding_request = false;
    bool feeding_response = false;
    bool origin_wire_finished = false;
    bool client_wire_finished = false;
    bool origin_h2 = false;
    std::size_t h2_interim_count = 0;
    std::size_t h1_interim_count = 0;
    bool closed = false;
    std::string scoped_host;
    std::uint16_t scoped_port = 0;
    std::string scoped_path;
    std::string scoped_method;
    std::unique_ptr<tcp::socket> origin_socket;
    std::shared_ptr<TlsStream> origin_tls;
    std::shared_ptr<UpstreamOperation> origin_operation;
    std::optional<UpstreamRoute> origin_route;
    std::shared_ptr<detail::H2Wire> origin_wire;
    std::unique_ptr<http::request_serializer<http::dynamic_body>> h1_request_serializer;
    http::fields h1_request_trailers;
    std::unique_ptr<http::response_parser<http::buffer_body>> h1_response_parser;
    beast::flat_buffer h1_response_buffer{max_header_bytes + transfer_chunk_bytes};
    std::array<char, transfer_chunk_bytes> h1_response_bytes{};
    std::size_t h1_response_capacity = 0;
    std::vector<std::string> h1_response_trailer_names;
    bool h1_request_writing = false;
    bool h1_response_reading = false;
    asio::steady_timer intercept_timer;
    std::optional<std::uint64_t> intercept_id;
    ScopePhase intercept_phase = ScopePhase::request;
    std::chrono::steady_clock::time_point paused_at{};
    bool body_preparing = false;
    bool body_ready = false;
    bool auto_rewrite_body = false;
    bool auto_body_required = false;
    bool auto_body_staged = false;
    std::string source_body;
    std::string staged_body;
    std::size_t prepared_offset = 0;

    H2Stream(const std::shared_ptr<H2ClientConnection>& owner, std::int32_t id);
    void on_request_headers(detail::H2Wire::Event event);
    void on_request_data(std::string data);
    void on_request_end();
    void on_request_trailers(detail::H2Wire::Event event);
    void connect_origin();
    void handshake_origin();
    void ready_origin();
    void on_origin(detail::H2Wire::Event event);
    void forward_request();
    void feed_request();
    void forward_h1_request();
    void feed_h1_request();
    void finish_h1_request();
    void read_h1_response_header();
    void read_h1_response_chunk();
    void on_response_headers(detail::H2Wire::Event event);
    void on_response_data(std::string data);
    void on_response_end();
    void forward_response();
    void feed_response();
    void on_client_written(detail::H2Wire::Event event);
    void on_client_drained(std::size_t bytes);
    bool maybe_pause(ScopePhase phase, const ScopeInput& input);
    void begin_pause(std::uint64_t queue_id, ScopePhase phase,
                     std::chrono::milliseconds timeout);
    void resolve_pause(InterceptDecision decision, mapp::LiveOutcome outcome);
    InterceptEditResult prepare_body();
    bool start_auto_body(ScopePhase phase);
    void finish_auto_body();
    void finish_prepared_body();
    void reject(unsigned status);
    void close(mapp::LiveOutcome outcome = mapp::LiveOutcome::incomplete);
    void note_capture_failure(bool admission);
    bool admit_capture();
    void capture_request_observed(bool complete);
    void capture_request_transmitted(bool complete);
    void capture_response_received(bool complete);
    void capture_response_delivered(bool complete);
    void finish_capture(mapp::LiveOutcome outcome);
};

H2Stream::H2Stream(const std::shared_ptr<H2ClientConnection>& owner, std::int32_t id)
    : client(owner), client_id(id), body_limit(owner->session.lock()->body_limit),
      intercept_timer(owner->session.lock()->socket.get_executor()) {}

bool H2Stream::maybe_pause(ScopePhase phase, const ScopeInput& input) {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    auto run = session ? session->owner.lock() : nullptr;
    if (!session || !run || !session->scope ||
        !run->interception_enabled.load(std::memory_order_relaxed))
        return false;
    try {
        if (!session->scope->evaluate(ScopeKind::intercept, phase,
                                      session->project_id, session->generation,
                                      input).include)
            return false;
        InterceptItem item;
        item.phase = phase;
        item.client_stream_id = static_cast<std::uint32_t>(client_id);
        item.exchange_id = exchange_id.value_or(0);
        item.destination = capture_destination(authorized->origin);
        const auto redacted = capture_request(*original_request);
        item.target = bounded_queue_target(redacted.target);
        item.method = redacted.method.substr(0, 64);
        if (phase == ScopePhase::response && response)
            item.status = static_cast<std::uint16_t>(response->result_int());
        if (run->enqueue_intercept(shared_from_this(), std::move(item)))
            return true;
    } catch (...) {
        // A scoped stream cannot continue unreviewed if its queue entry or
        // redacted metadata could not be made.
    }
    close(run->accepting ? mapp::LiveOutcome::dropped
                         : mapp::LiveOutcome::cancelled);
    return true;
}

void H2Stream::begin_pause(std::uint64_t queue_id, ScopePhase phase,
                           std::chrono::milliseconds timeout) {
    intercept_id = queue_id;
    intercept_phase = phase;
    paused_at = std::chrono::steady_clock::now();
    body_preparing = false;
    body_ready = false;
    auto_body_required = false;
    auto_body_staged = false;
    source_body.clear();
    staged_body.clear();
    prepared_offset = 0;
    if (phase == ScopePhase::request && request) {
        request_source = std::make_unique<Request>();
        request_source->base() = request->base();
        request_source->method_string(request->method_string());
        request_source->target(request->target());
        request_source->version(11);
    } else if (phase == ScopePhase::response && response) {
        response_source = std::make_unique<Response>();
        response_source->base() = response->base();
        response_source->result(response->result());
        response_source->version(11);
    } else {
        throw std::runtime_error("HTTP/2 pause message unavailable");
    }
    intercept_timer.expires_after(timeout);
    auto self = shared_from_this();
    intercept_timer.async_wait([self, queue_id](const ErrorCode& error) {
        if (error || self->closed || self->intercept_id != queue_id)
            return;
        if (auto connection = self->client.lock())
            if (auto session = connection->session.lock())
                if (auto run = session->owner.lock()) {
                    ++run->intercept_expiries;
                    if (!run->resolve_intercept(queue_id, InterceptDecision::drop,
                                                mapp::LiveOutcome::cancelled))
                        self->close(mapp::LiveOutcome::cancelled);
                    return;
                }
        self->close(mapp::LiveOutcome::cancelled);
    });
    // A selected body is completely staged before the queued item can be
    // forwarded. VIEW may report preparation in progress, never a final body
    // that will silently change after FORWARD.
    (void)start_auto_body(phase);
}

void H2Stream::resolve_pause(InterceptDecision decision, mapp::LiveOutcome outcome) {
    if (closed || !intercept_id)
        return;
    const auto phase = intercept_phase;
    intercept_id.reset();
    intercept_timer.cancel();
    if (decision == InterceptDecision::drop) {
        close(outcome);
        return;
    }
    if (start_auto_body(phase)) return;
    if (phase == ScopePhase::request)
        connect_origin();
    else {
        forward_response();
        if (!origin_h2)
            read_h1_response_chunk();
    }
}

void H2Stream::finish_prepared_body() {
    if (closed || !body_preparing)
        return;
    const bool request_phase = intercept_phase == ScopePhase::request;
    const auto observed = request_phase ? request_observed : response_observed;
    const auto expected = request_phase ? declared_content_length(*original_request)
                                        : declared_content_length(*original_response);
    if ((expected && *expected != observed) || source_body.size() != observed ||
        source_body.size() > body_limit ||
        (request_phase && !request_trailers.empty()) ||
        (!request_phase && (!response_trailers.empty() ||
                            !h1_response_trailer_names.empty()))) {
        close(mapp::LiveOutcome::incomplete);
        return;
    }
    body_preparing = false;
    body_ready = true;
    staged_body = source_body;
    prepared_offset = 0;
    if (auto_rewrite_body) finish_auto_body();
}

bool H2Stream::start_auto_body(ScopePhase phase) {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if ((auto_body_staged && intercept_phase == phase) ||
        !rewrite || !session || closed || !request ||
        (phase == ScopePhase::response && (!response || !original_response))) return false;
    const auto target = phase == ScopePhase::request ? RewriteTarget::request_body
                                                       : RewriteTarget::response_body;
    const http::fields& fields = phase == ScopePhase::request
        ? static_cast<const http::fields&>(original_request->base())
        : static_cast<const http::fields&>(original_response->base());
    std::string media;
    if (fields.count(http::field::content_type) == 1) {
        const auto value = fields[http::field::content_type];
        media.assign(value.data(), value.size());
    }
    const ScopeInput input{scoped_host, scoped_port, scoped_path, scoped_method,
        phase == ScopePhase::response
            ? std::optional<std::uint16_t>(response->result_int()) : std::nullopt,
        media.empty() ? std::nullopt : std::optional<std::string_view>(media)};
    if (!rewrite->selects(target, session->project_id, session->generation, input))
        return false;
    const auto fail = [&] {
        reject(phase == ScopePhase::request ? 422 : 502);
        return true;
    };
    if (phase == ScopePhase::response && body_ready &&
        intercept_phase == ScopePhase::request) {
        if (!origin_wire_finished) return fail();
        // The request's prepared bytes are no longer needed. Keep a response
        // staging area separate in time so an early origin response cannot
        // replace still-queued request bytes.
        body_ready = false;
        body_preparing = false;
        auto_body_staged = false;
        source_body.clear();
        staged_body.clear();
        prepared_offset = 0;
    }
    auto_body_required = true;
    if (body_ready) {
        intercept_phase = phase;
        auto_rewrite_body = true;
        finish_auto_body();
        return true;
    }
    if (fields.count(http::field::content_encoding) ||
        fields.count(http::field::content_range) ||
        (phase == ScopePhase::request && !request_trailers.empty()) ||
        (phase == ScopePhase::response &&
         (scoped_method == "HEAD" || !response_trailers.empty() ||
          !h1_response_trailer_names.empty() ||
          response->result() == http::status::no_content ||
          response->result() == http::status::not_modified ||
          response->result() == http::status::reset_content))) return fail();
    const auto expected = phase == ScopePhase::request
        ? declared_content_length(*original_request)
        : declared_content_length(*original_response);
    if (!expected || *expected > (std::min)(body_limit, static_cast<std::size_t>(64 * 1024)))
        return fail();
    intercept_phase = phase;
    auto_rewrite_body = true;
    const auto prepared = prepare_body();
    if (!prepared) {
        auto_rewrite_body = false;
        return fail();
    }
    return true;
}

void H2Stream::finish_auto_body() {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!auto_rewrite_body || !rewrite || !body_ready || !session) return;
    const auto phase = intercept_phase;
    auto_rewrite_body = false;
    const auto target = phase == ScopePhase::request ? RewriteTarget::request_body
                                                       : RewriteTarget::response_body;
    const http::fields& fields = phase == ScopePhase::request
        ? static_cast<const http::fields&>(original_request->base())
        : static_cast<const http::fields&>(original_response->base());
    std::string media;
    if (fields.count(http::field::content_type) == 1) {
        const auto value = fields[http::field::content_type];
        media.assign(value.data(), value.size());
    }
    const auto result = rewrite->apply(target, session->project_id, session->generation,
        {scoped_host, scoped_port, scoped_path, scoped_method,
         phase == ScopePhase::response
             ? std::optional<std::uint16_t>(response->result_int()) : std::nullopt,
         media.empty() ? std::nullopt : std::optional<std::string_view>(media)},
        {}, staged_body);
    if (!result) { reject(phase == ScopePhase::request ? 422 : 502); return; }
    staged_body = std::move(result.value);
    if (!result.changed_rules.empty()) {
        http::fields& outgoing = phase == ScopePhase::request
            ? static_cast<http::fields&>(request->base())
            : static_cast<http::fields&>(response->base());
        for (auto name : {"digest", "content-digest", "content-md5", "repr-digest", "etag"})
            outgoing.erase(name);
    }
    if (phase == ScopePhase::request) {
        request->content_length(staged_body.size());
        auto_body_staged = true;
        if (intercept_id) return;
        connect_origin();
    } else {
        response->content_length(staged_body.size());
        auto_body_staged = true;
        if (intercept_id) return;
        forward_response();
        if (!origin_h2 && !response_ended) read_h1_response_chunk();
    }
}

InterceptEditResult H2Stream::prepare_body() {
    InterceptEditResult result;
    if (closed || (!intercept_id && !auto_rewrite_body)) {
        result.error = InterceptEditError::not_found;
        return result;
    }
    if (body_ready || body_preparing) {
        result.body_ready = body_ready;
        return result;
    }
    const bool request_phase = intercept_phase == ScopePhase::request;
    if ((request_phase && (!original_request || !request_trailers.empty())) ||
        (!request_phase && (!original_response || !response ||
                            scoped_method == "HEAD" ||
                            original_response->result() == http::status::no_content ||
                            original_response->result() == http::status::reset_content ||
                            original_response->result() == http::status::not_modified ||
                            response->base().count(http::field::content_range) ||
                            !response_trailers.empty() ||
                            !h1_response_trailer_names.empty()))) {
        result.error = InterceptEditError::unavailable;
        return result;
    }
    if (!request_phase) {
        const auto media = response->base()[http::field::content_type];
        if (lower_ascii(std::string_view(media.data(), media.size()))
                .starts_with("text/event-stream")) {
            result.error = InterceptEditError::unavailable;
            return result;
        }
    }
    const auto expected = request_phase ? declared_content_length(*original_request)
                                        : declared_content_length(*original_response);
    const bool ended = request_phase ? request_ended : response_ended;
    const auto observed = request_phase ? request_observed : response_observed;
    if (!expected && !ended) {
        result.error = InterceptEditError::unavailable;
        return result;
    }
    const auto extent = expected.value_or(observed);
    if (extent > body_limit || (auto_rewrite_body && extent > 64 * 1024)) {
        result.error = InterceptEditError::resource_limit;
        return result;
    }
    try {
        source_body.reserve(static_cast<std::size_t>(extent));
        staged_body.reserve(static_cast<std::size_t>(extent));
        auto& pending = request_phase ? pending_request : pending_response;
        auto& pending_bytes = request_phase ? pending_request_bytes : pending_response_bytes;
        auto connection = client.lock();
        while (!pending.empty()) {
            const auto size = pending.front().size();
            if (size > body_limit - source_body.size())
                throw std::runtime_error("H2 prepared body limit");
            source_body.append(pending.front());
            pending.pop_front();
            pending_bytes -= size;
            if (request_phase) {
                if (!connection || !connection->wire ||
                    !connection->wire->consume_stream(client_id, size))
                    throw std::runtime_error("H2 request flow credit failed");
            } else if (origin_wire && !origin_wire->consume_stream(origin_id, size)) {
                throw std::runtime_error("H2 response flow credit failed");
            }
        }
        body_preparing = true;
        if (ended)
            finish_prepared_body();
        else if (!request_phase && !origin_h2)
            read_h1_response_chunk();
        if (closed) {
            result.error = InterceptEditError::unavailable;
            return result;
        }
        result.body_ready = body_ready;
        return result;
    } catch (...) {
        close(mapp::LiveOutcome::incomplete);
        result.error = InterceptEditError::unavailable;
        return result;
    }
}

void H2ClientConnection::start() {
    auto owner = session.lock();
    if (!owner || stopped || !owner->client_tls)
        throw std::runtime_error("HTTP/2 client TLS is unavailable");
    std::weak_ptr<H2ClientConnection> weak = shared_from_this();
    wire = detail::H2Wire::create(owner->client_tls, true, owner,
        [weak](detail::H2Wire::Event&& event) {
            if (auto connection = weak.lock())
                connection->on_event(std::move(event));
        });
    owner->limit_headers(*wire);
    wire->start();
}

void H2ClientConnection::shutdown() {
    if (stopped)
        return;
    stopped = true;
    if (wire) {
        wire->shutdown();
        wire.reset();
    }
    while (!streams.empty()) {
        auto stream = streams.begin()->second;
        stream->close(mapp::LiveOutcome::cancelled);
    }
}

bool H2ClientConnection::reject(std::int32_t id, unsigned status) {
    if (!wire || stopped)
        return false;
    const auto text = std::to_string(status);
    if (!wire->response(id, {{":status", text}, {"content-length", "0"}}) ||
        !wire->finish_body(id)) {
        (void)wire->reset(id, NGHTTP2_INTERNAL_ERROR);
        return false;
    }
    return true;
}

void H2ClientConnection::remove(std::int32_t id) {
    if (!streams.erase(id))
        return;
    auto owner = session.lock();
    if (auto run = owner ? owner->owner.lock() : nullptr)
        --run->active_streams;
}

void H2ClientConnection::on_event(detail::H2Wire::Event event) {
    auto owner = session.lock();
    if (stopped || !owner)
        return;
    if (!owner->remote_current()) {
        owner->close();
        return;
    }
    if (event.kind == detail::H2Wire::EventKind::failure) {
        owner->close();
        return;
    }
    owner->refresh_idle_timer();
    if (event.kind == detail::H2Wire::EventKind::goaway) {
        received_goaway = true;
        // The client last_stream_id describes server-initiated streams it
        // accepted, not its own requests. Existing client requests can finish.
        return;
    }
    if (event.stream_id <= 0)
        return;
    auto found = streams.find(event.stream_id);
    if (event.kind == detail::H2Wire::EventKind::headers &&
        found == streams.end()) {
        if (received_goaway || event.header_category != NGHTTP2_HCAT_REQUEST ||
            event.stream_id % 2 == 0) {
            (void)wire->reset(event.stream_id, NGHTTP2_REFUSED_STREAM);
            return;
        }
        auto run = owner->owner.lock();
        if (!run || streams.size() >= 32 || !run->admit_stream()) {
            if (run && streams.size() >= 32)
                ++run->stream_refusals;
            (void)wire->reset(event.stream_id, NGHTTP2_REFUSED_STREAM);
            return;
        }
        std::shared_ptr<H2Stream> stream;
        try {
            stream = std::make_shared<H2Stream>(shared_from_this(), event.stream_id);
            streams.emplace(event.stream_id, stream);
        } catch (...) {
            --run->active_streams;
            ++run->stream_refusals;
            (void)wire->reset(event.stream_id, NGHTTP2_REFUSED_STREAM);
            return;
        }
        stream->on_request_headers(std::move(event));
        return;
    }
    if (found == streams.end())
        return;
    auto stream = found->second;
    switch (event.kind) {
    case detail::H2Wire::EventKind::headers:
        stream->on_request_trailers(std::move(event));
        break;
    case detail::H2Wire::EventKind::data:
        stream->on_request_data(std::move(event.data));
        break;
    case detail::H2Wire::EventKind::end:
        stream->on_request_end();
        break;
    case detail::H2Wire::EventKind::drained:
        stream->on_client_drained(event.bytes);
        break;
    case detail::H2Wire::EventKind::written:
        stream->on_client_written(std::move(event));
        break;
    case detail::H2Wire::EventKind::closed:
        if (event.error_code != NGHTTP2_NO_ERROR)
            stream->close(mapp::LiveOutcome::cancelled);
        break;
    case detail::H2Wire::EventKind::reset:
        stream->close(mapp::LiveOutcome::cancelled);
        break;
    default:
        break;
    }
}

void H2Stream::on_request_headers(detail::H2Wire::Event event) {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (closed || !session || !session->remote_current() || !session->authorized_request ||
        !session->inspection_ca_unchanged()) {
        close();
        return;
    }
    if (!session->replay_permit)
        if (auto run = session->owner.lock()) rewrite = run->rewrite;
    std::string method, scheme, authority, path, host;
    bool regular_seen = false;
    std::size_t method_count = 0, scheme_count = 0, authority_count = 0, path_count = 0;
    std::size_t host_count = 0;
    try {
        request = std::make_unique<Request>();
        request->version(11);
        for (const auto& [name, value] : event.headers) {
            if (name.empty() || name.size() > 1024 || value.size() > 8192) {
                reject(400);
                return;
            }
            if (name.front() == ':') {
                if (regular_seen) {
                    reject(400);
                    return;
                }
                if (name == ":method") { method = value; ++method_count; }
                else if (name == ":scheme") { scheme = value; ++scheme_count; }
                else if (name == ":authority") { authority = value; ++authority_count; }
                else if (name == ":path") { path = value; ++path_count; }
                else { reject(400); return; }
                continue;
            }
            regular_seen = true;
            if (lower_ascii(name) != name || name == "connection" ||
                name == "proxy-connection" || name == "keep-alive" ||
                name == "upgrade" || name == "transfer-encoding" ||
                name == "proxy-authorization" || name == "proxy-authenticate" ||
                (name == "te" && value != "trailers")) {
                reject(400);
                return;
            }
            if (name == "host") { host = value; ++host_count; }
            else if (name != "te") request->insert(name, value);
        }
        if (method_count != 1 || scheme_count != 1 || authority_count != 1 ||
            path_count != 1 || host_count > 1 || scheme != "https" ||
            method.empty() || method == "CONNECT" || method.size() > 64 ||
            path.empty() || path.front() != '/' || path.size() > 8192 ||
            authority.empty() || authority.size() > 512 ||
            (host_count && host != authority)) {
            reject(400);
            return;
        }
        request->method_string(method);
        request->target(path);
        if (!unambiguous_framing(*request) ||
            declared_content_length(*request).value_or(0) > max_transfer_body_bytes) {
            reject(413);
            return;
        }
        const std::array<std::string_view, 0> no_credentials{};
        auto inner = session->access->authorize_inspected_http(
            *session->authorized_request, no_credentials, path, authority);
        if (!inner) {
            reject(inner.error == AccessError::destination_denied ? 403 : 400);
            return;
        }
        authorized = std::move(inner);
        scoped_host = !authorized->logical_host.empty() ? authorized->logical_host
                                                          : authorized->tls_hostname;
        scoped_port = authorized->origin.port;
        scoped_path = path.substr(0, path.find('?'));
        scoped_method = method;
        if (session->scope) {
            const ScopeInput input{scoped_host, scoped_port, scoped_path,
                                   scoped_method, {}, {}};
            if (!session->scope->evaluate(ScopeKind::route, ScopePhase::request,
                                          session->project_id, session->generation,
                                          input).include) {
                if (auto run = session->owner.lock())
                    run->route_excluded.fetch_add(1, std::memory_order_relaxed);
                reject(403);
                return;
            }
            capture_allowed = session->scope->evaluate(
                ScopeKind::capture, ScopePhase::request, session->project_id,
                session->generation, input).include;
            if (!capture_allowed)
                if (auto run = session->owner.lock())
                    run->capture_excluded.fetch_add(1, std::memory_order_relaxed);
        }
        original_request = std::make_unique<Request>();
        original_request->base() = request->base();
        original_request->method_string(method);
        original_request->target(path);
        original_request->version(11);
        if (host_count)
            original_request->set(http::field::host, host);
        // Host is synthesized only for the editable HTTP message view. The
        // received H2 regular-header evidence above remains unchanged.
        request->set(http::field::host, authority);
        request_ended = event.end_stream;
        if (session->replay_permit &&
            (session->replay_used || session->replay_permit->protocol != "HTTP/2" ||
             method != session->replay_permit->method ||
             path != session->replay_permit->target ||
             authority != session->replay_permit->host ||
             !request_ended || session->replay_permit->body_size != 0 ||
             session->replay_permit->body_sha256 != sha256_hex("") ||
             !replay_headers_match(request->base(), *session->replay_permit))) {
            reject(403);
            return;
        }
        if (request_ended && declared_content_length(*original_request).value_or(0) != 0) {
            reject(400);
            return;
        }
        if (!admit_capture())
            return;
        transferring = true;
        std::optional<Request::header_type> before_rule_headers;
        if (!apply_rewrite_headers(*request, rewrite.get(), RewriteTarget::request_header,
                                   session->project_id, session->generation,
                                   {scoped_host, scoped_port, scoped_path, scoped_method, {}, {}},
                                   session->header_limit, &before_rule_headers)) {
            reject(422);
            return;
        }
        if (maybe_pause(ScopePhase::request,
                        {scoped_host, scoped_port, scoped_path, scoped_method, {}, {}})) {
            if (intercept_id && request_source && before_rule_headers)
                request_source->base() = std::move(*before_rule_headers);
            return;
        }
        if (start_auto_body(ScopePhase::request)) return;
        connect_origin();
    } catch (...) {
        reject(503);
    }
}

void H2Stream::on_request_data(std::string data) {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session || !session->remote_current()) { close(); return; }
    if (rejecting)
        return;
    if (closed || request_ended ||
        (!body_preparing && data.size() > 65535 - pending_request_bytes) ||
        request_observed + data.size() > max_transfer_body_bytes ||
        (original_request && declared_content_length(*original_request) &&
         request_observed + data.size() >
             *declared_content_length(*original_request))) {
        close();
        return;
    }
    request_observed += data.size();
    if (body_preparing && intercept_phase == ScopePhase::request) {
        if (data.size() > body_limit - source_body.size()) {
            close();
            return;
        }
        const auto size = data.size();
        source_body.append(data);
        if (auto connection = client.lock())
            if (connection->wire && connection->wire->consume_stream(client_id, size)) {
                if (request_observed >= last_request_observed_capture &&
                    request_observed - last_request_observed_capture >= 256 * 1024)
                    capture_request_observed(false);
                return;
            }
        close();
        return;
    }
    pending_request_bytes += data.size();
    if (!data.empty())
        pending_request.push_back(std::move(data));
    if (request_observed >= last_request_observed_capture &&
        request_observed - last_request_observed_capture >= 256 * 1024)
        capture_request_observed(false);
    feed_request();
}

void H2Stream::on_request_end() {
    if (rejecting)
        return;
    if (closed || request_ended) {
        close();
        return;
    }
    if (original_request && declared_content_length(*original_request) &&
        request_observed != *declared_content_length(*original_request)) {
        close(mapp::LiveOutcome::incomplete);
        return;
    }
    request_ended = true;
    capture_request_observed(true);
    if (body_preparing && intercept_phase == ScopePhase::request) {
        finish_prepared_body();
        return;
    }
    feed_request();
}

void H2Stream::on_request_trailers(detail::H2Wire::Event event) {
    if (rejecting)
        return;
    if (closed || request_ended || !event.end_stream ||
        event.header_category != NGHTTP2_HCAT_HEADERS) {
        close();
        return;
    }
    for (const auto& [name, value] : event.headers) {
        if (name.empty() || name.front() == ':' ||
            !editable_header_name(name) || !editable_header_value(value)) {
            close();
            return;
        }
    }
    request_trailers = std::move(event.headers);
    if (original_request && declared_content_length(*original_request) &&
        request_observed != *declared_content_length(*original_request)) {
        close(mapp::LiveOutcome::incomplete);
        return;
    }
    request_ended = true;
    capture_request_observed(true);
    if (body_preparing && intercept_phase == ScopePhase::request) {
        finish_prepared_body();
        return;
    }
    feed_request();
}

void H2Stream::connect_origin() {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    auto run = session ? session->owner.lock() : nullptr;
    if (closed || !run || !authorized || !session->remote_current() ||
        !session->inspection_ca_unchanged()) {
        reject(502);
        return;
    }
    const auto& origin = authorized->origin;
    ErrorCode address_error;
    const auto address = asio::ip::make_address(origin.address, address_error);
    if (address_error || !address.is_loopback() || origin.port == 0) {
        reject(403);
        return;
    }
    origin_route = select_upstream_route(run->upstream_config ? &*run->upstream_config : nullptr,
                                        origin, authorized->logical_host);
    if (same_numeric_endpoint(origin, run->listener_endpoint) ||
        (origin_route->mode != UpstreamMode::direct &&
         (same_numeric_endpoint(origin_route->proxy, run->listener_endpoint) ||
          same_numeric_endpoint(origin_route->proxy, origin)))) {
        run->last_upstream_error.store(UpstreamError::loop_detected,
                                       std::memory_order_release);
        reject(508);
        return;
    }
    origin_socket = std::make_unique<tcp::socket>(session->socket.get_executor());
    auto self = shared_from_this();
    try {
        origin_operation = async_connect_upstream(
            *origin_socket, run->upstream_config ? &*run->upstream_config : nullptr,
            *origin_route, origin, run->credential_provider,
            [self](UpstreamError error) {
                if (self->closed || self->rejecting)
                    return;
                self->origin_operation.reset();
                if (error != UpstreamError::none) {
                    if (auto connection = self->client.lock())
                        if (auto session = connection->session.lock())
                            if (auto run = session->owner.lock())
                                run->last_upstream_error.store(error,
                                                               std::memory_order_release);
                    self->reject(error == UpstreamError::timeout ? 504 : 502);
                } else {
                    self->handshake_origin();
                }
            });
    } catch (...) {
        reject(502);
    }
}

void H2Stream::handshake_origin() {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    auto run = session ? session->owner.lock() : nullptr;
    if (closed || !run || !run->origin_tls_context || !origin_socket ||
        !session->inspection_ca_unchanged()) {
        reject(502);
        return;
    }
    try {
        origin_tls = std::make_shared<TlsStream>(*origin_socket, *run->origin_tls_context);
        auto* native = origin_tls->native_handle();
        SSL_set_verify(native, SSL_VERIFY_PEER, nullptr);
        if (SSL_set_alpn_protos(native, inspected_alpn, sizeof(inspected_alpn)) != 0)
            throw std::runtime_error("Could not offer origin ALPN");
        X509_VERIFY_PARAM_set_hostflags(SSL_get0_param(native),
                                        X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
        ErrorCode address_error;
        const auto address = asio::ip::make_address(session->inspection_host, address_error);
        if (!address_error && !address.is_loopback())
            throw std::runtime_error("Non-loopback origin identity");
        const bool name_ready =
            !address_error ? X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(native),
                                                            session->inspection_host.c_str()) == 1
                           : SSL_set1_host(native, session->inspection_host.c_str()) == 1 &&
                                 SSL_set_tlsext_host_name(native,
                                                          session->inspection_host.c_str()) == 1;
        if (!name_ready)
            throw std::runtime_error("Could not set origin identity");
        if (origin_route && !origin_route->client_identity_id.empty()) {
            std::optional<OriginClientIdentity> identity;
            try {
                if (run->credential_provider)
                    identity = run->credential_provider->origin_client_identity(
                        session->project_id, origin_route->client_identity_id);
            } catch (...) {}
            if (!identity || !install_origin_client_identity(native, *identity)) {
                run->last_upstream_error.store(identity ? UpstreamError::identity_invalid
                                                        : UpstreamError::identity_unavailable,
                                               std::memory_order_release);
                reject(502);
                return;
            }
        }
    } catch (...) {
        reject(502);
        return;
    }
    auto self = shared_from_this();
    origin_tls->async_handshake(ssl::stream_base::client, [self](const ErrorCode& error) {
        if (self->closed || self->rejecting)
            return;
        auto connection = self->client.lock();
        auto session = connection ? connection->session.lock() : nullptr;
        auto run = session ? session->owner.lock() : nullptr;
        if (!session || !run) {
            self->close();
            return;
        }
        auto* native = self->origin_tls->native_handle();
        if (error || SSL_get_verify_result(native) != X509_V_OK ||
            SSL_get0_peer_certificate(native) == nullptr) {
            const auto verify = SSL_get_verify_result(native);
            run->last_tls_diagnostic.store(origin_tls_diagnostic(verify),
                                           std::memory_order_release);
            if (verify == X509_V_OK)
                run->origin_tls_handshake_failures.fetch_add(1, std::memory_order_relaxed);
            else
                run->origin_tls_verification_failures.fetch_add(1, std::memory_order_relaxed);
            self->reject(502);
            return;
        }
        const auto selected = selected_h2(native);
        if (!selected) {
            self->reject(502);
            return;
        }
        self->origin_h2 = *selected;
        self->ready_origin();
    });
}

void H2Stream::ready_origin() {
    if (closed || !origin_tls)
        return;
    if (!origin_h2) {
        auto connection = client.lock();
        auto session = connection ? connection->session.lock() : nullptr;
        if (!session) { close(); return; }
        if (session->capture && exchange_id && !capture_gap) {
            try {
                session->capture->origin_negotiated(
                    *exchange_id, mapp::LiveHopProtocol::http_1_1, 0,
                    mapp::LiveNormalization::h2_to_h1);
            } catch (...) {
                transferring = false;
                capture_gap = true;
                note_capture_failure(false);
                reject(503);
                return;
            }
        }
        forward_h1_request();
        return;
    }
    try {
        auto self = shared_from_this();
        std::weak_ptr<H2Stream> weak = self;
        origin_wire = detail::H2Wire::create(origin_tls, false, self,
            [weak](detail::H2Wire::Event&& event) {
                if (auto stream = weak.lock())
                    stream->on_origin(std::move(event));
            });
        origin_id = static_cast<std::int32_t>(origin_wire->next_stream_id());
        if (origin_id != 1) {
            reject(502);
            return;
        }
        auto connection = client.lock();
        auto session = connection ? connection->session.lock() : nullptr;
        if (!session) { close(); return; }
        if (session->capture && exchange_id && !capture_gap) {
            try {
                session->capture->origin_negotiated(
                    *exchange_id, mapp::LiveHopProtocol::http_2,
                    static_cast<std::uint32_t>(origin_id),
                    mapp::LiveNormalization::none);
            } catch (...) {
                transferring = false;
                capture_gap = true;
                note_capture_failure(false);
                reject(503);
                return;
            }
        }
        session->limit_headers(*origin_wire);
        origin_wire->start();
        auto run = session ? session->owner.lock() : nullptr;
        if (!session || !run) {
            close();
            return;
        }
        forward_request();
    } catch (...) {
        reject(503);
    }
}

bool H2Stream::admit_capture() {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session || closed)
        return false;
    if (session->replay_permit &&
        (!session->capture || !capture_allowed || session->replay_used)) {
        reject(403);
        return false;
    }
    if (!session->capture || !capture_allowed)
        return true;
    try {
        mapp::LiveExchangeStart start;
        start.project_id = session->project_id;
        start.generation = session->generation;
        start.connection_id = static_cast<std::uint64_t>(session->id);
        start.client_stream_id = static_cast<std::uint32_t>(client_id);
        start.source_label = session->capture_source_label;
        if (session->replay_permit) {
            start.source_label = "replay";
            start.replay_of = session->replay_permit->source_exchange_id;
            start.replay_command_id = session->replay_permit->command_id;
        }
        start.protocol = "HTTP/2";
        start.origin_protocol = mapp::LiveHopProtocol::unknown;
        start.origin_stream_id = 0;
        start.normalization = mapp::LiveNormalization::unknown;
        start.scheme = mapp::LiveScheme::https;
        start.destination = capture_destination(authorized->origin);
        start.started_at = std::chrono::floor<std::chrono::milliseconds>(
            std::chrono::system_clock::now());
        start.original_request = capture_request(*original_request, request_observed,
                                                 request_ended);
        exchange_started = std::chrono::steady_clock::now();
        const auto admitted = session->capture->start(std::move(start));
        if (admitted == 0)
            throw std::runtime_error("Capture admission returned no ID");
        exchange_id = admitted;
        if (session->replay_permit) session->replay_used = true;
        return true;
    } catch (...) {
        note_capture_failure(true);
        reject(503);
        return false;
    }
}

void H2Stream::note_capture_failure(bool admission) {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (auto run = session ? session->owner.lock() : nullptr) {
        run->capture_failures.fetch_add(1, std::memory_order_relaxed);
        if (admission)
            run->capture_admission_failures.fetch_add(1, std::memory_order_relaxed);
        else
            ++run->capture_gaps;
    }
}

void H2Stream::capture_request_observed(bool complete) {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session || !session->capture || !exchange_id || capture_gap || !original_request)
        return;
    try {
        session->capture->request_observed(
            *exchange_id, capture_body(*original_request, request_observed, complete));
        last_request_observed_capture = request_observed;
    } catch (...) {
        capture_gap = true;
        note_capture_failure(false);
    }
}

void H2Stream::capture_request_transmitted(bool complete) {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session || !session->capture || !exchange_id || capture_gap || !request)
        return;
    try {
        auto sent = capture_request(*request, request_sent, complete);
        if (origin_h2)
            sent.headers.erase(std::remove_if(sent.headers.begin(), sent.headers.end(),
                [](const mapp::LiveHeader& field) {
                    const auto name = lower_ascii(field.name);
                    return name == "host" || name == "connection" || name == "te" ||
                           name == "trailer" || name == "transfer-encoding";
                }), sent.headers.end());
        // Trailer bytes are forwarded on their own terminal H2/H1 frame.
        // The MXL3 header projection is immutable after its first revision;
        // do not append terminal fields to it and lose the paired journal.
        session->capture->request_transmitted(*exchange_id, std::move(sent));
        last_request_sent_capture = request_sent;
    } catch (...) {
        capture_gap = true;
        note_capture_failure(false);
    }
}

void H2Stream::capture_response_received(bool complete) {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session || !session->capture || !exchange_id || capture_gap || !original_response)
        return;
    try {
        const bool no_body = scoped_method == "HEAD" ||
                             original_response->result() == http::status::no_content ||
                             original_response->result() == http::status::reset_content ||
                             original_response->result() == http::status::not_modified;
        auto received = capture_response(*original_response, response_observed, complete,
                                         no_body);
        if (response_capture_excluded)
            received.headers.clear();
        session->capture->response_received(*exchange_id, std::move(received));
        last_response_observed_capture = response_observed;
    } catch (...) {
        capture_gap = true;
        note_capture_failure(false);
    }
}

void H2Stream::capture_response_delivered(bool complete) {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session || !session->capture || !exchange_id || capture_gap || !response)
        return;
    try {
        const bool no_body = scoped_method == "HEAD" ||
                             response->result() == http::status::no_content ||
                             response->result() == http::status::reset_content ||
                             response->result() == http::status::not_modified;
        auto delivered = capture_response(*response, response_sent, complete, no_body);
        if (response_capture_excluded)
            delivered.headers.clear();
        session->capture->response_delivered(*exchange_id, std::move(delivered));
        last_response_sent_capture = response_sent;
    } catch (...) {
        capture_gap = true;
        note_capture_failure(false);
    }
}

void H2Stream::finish_capture(mapp::LiveOutcome outcome) {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session || !session->capture || !exchange_id)
        return;
    const auto id = *exchange_id;
    exchange_id.reset();
    if (capture_gap && outcome == mapp::LiveOutcome::complete)
        outcome = mapp::LiveOutcome::incomplete;
    const auto elapsed = std::chrono::steady_clock::now() - exchange_started;
    try {
        session->capture->finish(id, outcome,
            std::chrono::duration<double, std::milli>(elapsed).count());
    } catch (...) {
        note_capture_failure(false);
    }
}

void H2Stream::forward_request() {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (closed || origin_request_submitted || !origin_wire || !request)
        return;
    if (!session || !session->remote_current()) { close(); return; }
    try {
        detail::H2Wire::Headers headers;
        const auto method = std::string(request->method_string().data(),
                                        request->method_string().size());
        const auto target = std::string(request->target().data(), request->target().size());
        const auto authority = request->base()[http::field::host];
        headers.emplace_back(":method", method);
        headers.emplace_back(":scheme", "https");
        headers.emplace_back(":authority", std::string(authority.data(), authority.size()));
        headers.emplace_back(":path", target);
        for (const auto& field : request->base()) {
            const auto name = lower_ascii(std::string_view(field.name_string().data(),
                                                            field.name_string().size()));
            if (name == "host" || name == "connection" || name == "trailer" ||
                name == "transfer-encoding" || name == "te")
                continue;
            headers.emplace_back(name, std::string(field.value().data(), field.value().size()));
        }
        const auto id = origin_wire->request(headers);
        if (id != origin_id) {
            reject(502);
            return;
        }
        origin_request_submitted = true;
        origin_wire->flush();
        if (!closed)
            feed_request();
    } catch (...) {
        reject(502);
    }
}

void H2Stream::feed_request() {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session || !session->remote_current()) { close(); return; }
    if (!origin_h2) {
        feed_h1_request();
        return;
    }
    if (closed || feeding_request || !origin_request_submitted || !origin_wire)
        return;
    feeding_request = true;
    if (body_ready && intercept_phase == ScopePhase::request) {
        while (prepared_offset < staged_body.size()) {
            if (!session->remote_current()) { close(); break; }
            const auto size = (std::min)(static_cast<std::size_t>(transfer_chunk_bytes),
                                         staged_body.size() - prepared_offset);
            if (!origin_wire->queue_data(origin_id,
                    staged_body.substr(prepared_offset, size)))
                break;
            prepared_offset += size;
            if (closed)
                break;
        }
    }
    while (!pending_request.empty()) {
        if (!session->remote_current()) { close(); break; }
        const auto size = pending_request.front().size();
        if (!origin_wire->queue_data(origin_id, pending_request.front()))
            break;
        pending_request_bytes -= size;
        pending_request.pop_front();
        if (closed)
            break;
    }
    if (!closed && request_ended && pending_request.empty() &&
        (!body_ready || intercept_phase != ScopePhase::request ||
         prepared_offset == staged_body.size()) &&
        !request_body_final_submitted) {
        request_body_final_submitted = true;
        if (!origin_wire->finish_body(origin_id, request_trailers))
            close();
    }
    feeding_request = false;
}

void H2Stream::forward_h1_request() {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (closed || origin_request_submitted || !origin_tls || !request)
        return;
    if (!session || !session->remote_current()) { close(); return; }
    try {
        if (request_ended && request_trailers.empty()) {
            if (const auto advertised = declared_content_length(*original_request);
                advertised && *advertised != request_observed) {
                reject(400);
                return;
            }
            request->content_length(body_ready && intercept_phase == ScopePhase::request
                                        ? staged_body.size() : request_observed);
        } else {
            // H2 trailers need no up-front declaration. Chunked H1 can carry
            // them after bounded streaming without buffering a whole upload.
            request->erase(http::field::content_length);
            request->chunked(true);
        }
        request->keep_alive(false);
        h1_request_serializer =
            std::make_unique<http::request_serializer<http::dynamic_body>>(*request);
        h1_request_serializer->split(true);
        origin_request_submitted = true;
        h1_request_writing = true;
        auto self = shared_from_this();
        http::async_write_header(*origin_tls, *h1_request_serializer,
            [self](const ErrorCode& error, std::size_t) {
                if (self->closed)
                    return;
                self->h1_request_serializer.reset();
                self->h1_request_writing = false;
                if (error) {
                    self->reject(502);
                    return;
                }
                self->origin_headers_sent = true;
                self->capture_request_transmitted(false);
                self->read_h1_response_header();
                self->feed_h1_request();
            });
    } catch (...) {
        reject(502);
    }
}

void H2Stream::feed_h1_request() {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session || !session->remote_current()) { close(); return; }
    if (closed || !origin_request_submitted || !origin_headers_sent ||
        h1_request_writing || !origin_tls)
        return;
    if (body_ready && intercept_phase == ScopePhase::request &&
        prepared_offset < staged_body.size()) {
        const auto size = (std::min)(static_cast<std::size_t>(transfer_chunk_bytes),
                                     staged_body.size() - prepared_offset);
        h1_request_writing = true;
        auto self = shared_from_this();
        const auto complete = [self, size](const ErrorCode& error, std::size_t) {
            if (self->closed)
                return;
            self->h1_request_writing = false;
            if (error) { self->close(); return; }
            self->prepared_offset += size;
            self->request_sent += size;
            if (self->request_sent >= self->last_request_sent_capture &&
                self->request_sent - self->last_request_sent_capture >= 256 * 1024)
                self->capture_request_transmitted(false);
            self->feed_h1_request();
        };
        const auto bytes = asio::buffer(staged_body.data() + prepared_offset, size);
        if (request->chunked())
            asio::async_write(*origin_tls, http::make_chunk(bytes), complete);
        else
            asio::async_write(*origin_tls, bytes, complete);
        return;
    }
    if (!pending_request.empty()) {
        h1_request_writing = true;
        auto self = shared_from_this();
        const auto size = pending_request.front().size();
        const auto complete = [self, size](const ErrorCode& error, std::size_t) {
            if (self->closed)
                return;
            self->h1_request_writing = false;
            if (error || self->pending_request.empty() ||
                size > self->pending_request_bytes) {
                self->close();
                return;
            }
            self->request_sent += size;
            self->pending_request_bytes -= size;
            self->pending_request.pop_front();
            if (auto connection = self->client.lock())
                if (connection->wire &&
                    !connection->wire->consume_stream(self->client_id, size)) {
                    self->close();
                    return;
                }
            if (self->request_sent >= self->last_request_sent_capture &&
                self->request_sent - self->last_request_sent_capture >= 256 * 1024)
                self->capture_request_transmitted(false);
            self->feed_h1_request();
        };
        if (request->chunked())
            asio::async_write(*origin_tls,
                              http::make_chunk(asio::buffer(pending_request.front())),
                              complete);
        else
            asio::async_write(*origin_tls, asio::buffer(pending_request.front()), complete);
        return;
    }
    if (request_ended && !request_body_final_submitted &&
        (!body_ready || intercept_phase != ScopePhase::request ||
         prepared_offset == staged_body.size()))
        finish_h1_request();
}

void H2Stream::finish_h1_request() {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session || !session->remote_current()) { close(); return; }
    if (closed || !origin_tls || request_body_final_submitted)
        return;
    if (const auto advertised = declared_content_length(*original_request);
        advertised && *advertised != request_observed) {
        close();
        return;
    }
    request_body_final_submitted = true;
    auto self = shared_from_this();
    const auto complete = [self](const ErrorCode& error, std::size_t) {
        if (self->closed)
            return;
        self->h1_request_writing = false;
        if (error) {
            self->close();
            return;
        }
        self->origin_wire_finished = true;
        self->capture_request_transmitted(true);
        if (self->client_wire_finished)
            self->close(mapp::LiveOutcome::complete);
    };
    if (!request->chunked()) {
        complete({}, 0);
        return;
    }
    h1_request_trailers.clear();
    for (const auto& [name, value] : request_trailers)
        h1_request_trailers.insert(name, value);
    h1_request_writing = true;
    asio::async_write(*origin_tls, http::make_chunk_last(h1_request_trailers), complete);
}

void H2Stream::read_h1_response_header() {
    if (closed || !origin_tls || h1_response_reading)
        return;
    h1_response_parser = std::make_unique<http::response_parser<http::buffer_body>>();
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session) { close(); return; }
    h1_response_parser->header_limit(session->header_limit);
    h1_response_parser->body_limit(max_transfer_body_bytes);
    if (scoped_method == "HEAD")
        h1_response_parser->skip(true);
    h1_response_reading = true;
    auto self = shared_from_this();
    http::async_read_header(*origin_tls, h1_response_buffer, *h1_response_parser,
        [self](const ErrorCode& error, std::size_t) {
            if (self->closed)
                return;
            self->h1_response_reading = false;
            if (error) {
                if (auto connection = self->client.lock())
                    if (auto session = connection->session.lock())
                        session->check_header_error(error);
                self->reject(502);
                return;
            }
            const auto& parsed = self->h1_response_parser->get();
            if (parsed.result_int() >= 100 && parsed.result_int() < 200 &&
                parsed.result() != http::status::switching_protocols &&
                unambiguous_framing(parsed) &&
                !unsafe_connection_nominations(parsed.base())) {
                // Informational headers do not replace the final paired row.
                if (++self->h1_interim_count > 8) {
                    self->reject(502);
                    return;
                }
                self->read_h1_response_header();
                return;
            }
            if (parsed.result_int() < 200 || parsed.result_int() > 599 ||
                parsed.result() == http::status::switching_protocols ||
                !unambiguous_framing(parsed) ||
                unsafe_connection_nominations(parsed.base()) ||
                declared_content_length(parsed).value_or(0) > max_transfer_body_bytes) {
                self->reject(502);
                return;
            }
            const auto trailers = declared_trailers(parsed);
            if (!trailers) {
                self->reject(502);
                return;
            }
            self->h1_response_trailer_names = *trailers;
            if (!trailers->empty())
                self->h1_response_parser->merge_all_trailers(true);
            try {
                self->original_response = std::make_unique<Response>();
                self->original_response->base() = parsed.base();
                self->original_response->result(parsed.result());
                self->original_response->version(11);
                self->response = std::make_unique<Response>();
                self->response->base() = parsed.base();
                self->response->result(parsed.result());
                self->response->version(11);
                std::optional<std::string_view> media;
                std::string scoped_media;
                if (self->response->base().count(http::field::content_type) == 1) {
                    const auto raw = self->response->base()[http::field::content_type];
                    scoped_media = lower_ascii(std::string_view(raw.data(), raw.size())
                                                   .substr(0, raw.find(';')));
                    media = scoped_media;
                }
                const ScopeInput input{self->scoped_host, self->scoped_port,
                                       self->scoped_path, self->scoped_method,
                                       static_cast<std::uint16_t>(parsed.result_int()), media};
                if (auto connection = self->client.lock())
                    if (auto session = connection->session.lock()) {
                        if (session->scope && self->capture_allowed) {
                            if (!session->scope->evaluate(ScopeKind::capture,
                                    ScopePhase::response, session->project_id,
                                    session->generation, input).include) {
                                self->response_capture_excluded = true;
                                if (auto run = session->owner.lock())
                                    run->response_capture_excluded.fetch_add(
                                        1, std::memory_order_relaxed);
                                if (session->capture && self->exchange_id &&
                                    !self->capture_gap) {
                                    try { session->capture->mark_response_capture_excluded(
                                              *self->exchange_id); }
                                    catch (...) {
                                        self->capture_gap = true;
                                        self->note_capture_failure(false);
                                    }
                                }
                            }
                        }
                    }
                self->capture_response_received(self->h1_response_parser->is_done());
                strip_hop_by_hop(self->response->base());
                self->response->erase(http::field::transfer_encoding);
                self->response->erase(http::field::trailer);
                auto active_connection = self->client.lock();
                auto active_session = active_connection ? active_connection->session.lock() : nullptr;
                if (!active_session) { self->reject(502); return; }
                std::optional<Response::header_type> before_rule_headers;
                if (!apply_rewrite_headers(*self->response, self->rewrite.get(),
                                           RewriteTarget::response_header,
                                           active_session->project_id, active_session->generation,
                                           input, active_session->header_limit,
                                           &before_rule_headers)) {
                    self->reject(502);
                    return;
                }
                if (self->maybe_pause(ScopePhase::response, input)) {
                    if (self->intercept_id && self->response_source &&
                        before_rule_headers)
                        self->response_source->base() = std::move(*before_rule_headers);
                    return;
                }
                if (self->start_auto_body(ScopePhase::response)) return;
                self->forward_response();
                if (self->h1_response_parser->is_done())
                    self->on_response_end();
                else
                    self->read_h1_response_chunk();
            } catch (...) {
                self->reject(502);
            }
        });
}

void H2Stream::read_h1_response_chunk() {
    if (closed || !h1_response_parser || h1_response_reading || response_ended ||
        pending_response_bytes >= 65535)
        return;
    if (h1_response_parser->is_done()) {
        on_response_end();
        return;
    }
    auto& body = h1_response_parser->get().body();
    body.data = h1_response_bytes.data();
    h1_response_capacity = (std::min)(h1_response_bytes.size(),
                                      static_cast<std::size_t>(65535 - pending_response_bytes));
    body.size = h1_response_capacity;
    h1_response_reading = true;
    auto self = shared_from_this();
    http::async_read_some(*origin_tls, h1_response_buffer, *h1_response_parser,
        [self](const ErrorCode& error, std::size_t) {
            if (self->closed)
                return;
            const auto size = self->h1_response_capacity -
                              self->h1_response_parser->get().body().size;
            const bool done = self->h1_response_parser->is_done();
            if (error && error != http::error::need_buffer &&
                !(error == http::error::end_of_stream && done)) {
                self->h1_response_reading = false;
                self->close();
                return;
            }
            if (size)
                self->on_response_data(std::string(self->h1_response_bytes.data(), size));
            if (self->closed)
                return;
            // feed_response can synchronously report a drained H2 queue.
            // Keep this guard held until trailers and END_STREAM are handled,
            // so that callback cannot recurse into the same Beast parser.
            self->h1_response_reading = false;
            if (done) {
                const auto& fields = self->h1_response_parser->get().base();
                for (const auto& name : self->h1_response_trailer_names) {
                    bool found = false;
                    for (const auto& field : fields)
                        if (lower_ascii(std::string_view(field.name_string().data(),
                                                         field.name_string().size())) == name) {
                            self->response_trailers.emplace_back(name,
                                std::string(field.value().data(), field.value().size()));
                            found = true;
                        }
                    if (!found) { self->close(); return; }
                }
                self->on_response_end();
            } else {
                self->read_h1_response_chunk();
            }
        });
}

void H2Stream::on_origin(detail::H2Wire::Event event) {
    if (closed || rejecting)
        return;
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (session)
        session->refresh_idle_timer();
    if (event.kind == detail::H2Wire::EventKind::failure ||
        event.kind == detail::H2Wire::EventKind::reset ||
        (event.kind == detail::H2Wire::EventKind::goaway &&
         event.last_stream_id < origin_id) ||
        (event.kind == detail::H2Wire::EventKind::closed &&
         event.error_code != NGHTTP2_NO_ERROR)) {
        if (client_response_submitted)
            close();
        else
            reject(502);
        return;
    }
    if (event.stream_id != origin_id)
        return;
    switch (event.kind) {
    case detail::H2Wire::EventKind::headers:
        if (!response)
            on_response_headers(std::move(event));
        else {
            if (event.header_category != NGHTTP2_HCAT_HEADERS ||
                !event.end_stream || response_ended) {
                close();
                return;
            }
            for (const auto& [name, value] : event.headers)
                if (name.empty() || name.front() == ':' ||
                    !editable_header_name(name) || !editable_header_value(value)) {
                    close();
                    return;
                }
            response_trailers = std::move(event.headers);
            on_response_end();
        }
        break;
    case detail::H2Wire::EventKind::data:
        on_response_data(std::move(event.data));
        break;
    case detail::H2Wire::EventKind::end:
        on_response_end();
        break;
    case detail::H2Wire::EventKind::drained:
        if (!(body_ready && intercept_phase == ScopePhase::request) &&
            connection && connection->wire &&
            !connection->wire->consume_stream(client_id, event.bytes)) {
            close();
            return;
        }
        feed_request();
        break;
    case detail::H2Wire::EventKind::written:
        if (event.frame_type == NGHTTP2_DATA)
            request_sent += event.bytes;
        if (event.frame_type == NGHTTP2_HEADERS)
            origin_end_on_headers = (event.frame_flags & NGHTTP2_FLAG_END_STREAM) != 0;
        if ((event.frame_type == NGHTTP2_HEADERS ||
             event.frame_type == NGHTTP2_CONTINUATION) &&
            (event.frame_flags & NGHTTP2_FLAG_END_HEADERS)) {
            origin_headers_sent = true;
            if (origin_end_on_headers)
                origin_wire_finished = true;
            capture_request_transmitted(origin_wire_finished);
        } else if (event.frame_type == NGHTTP2_DATA &&
                   (event.frame_flags & NGHTTP2_FLAG_END_STREAM)) {
            origin_wire_finished = true;
            capture_request_transmitted(true);
        } else if (request_sent >= last_request_sent_capture &&
                   request_sent - last_request_sent_capture >= 256 * 1024) {
            capture_request_transmitted(false);
        }
        if (origin_wire_finished && client_wire_finished)
            close(mapp::LiveOutcome::complete);
        break;
    default:
        break;
    }
}

void H2Stream::on_response_headers(detail::H2Wire::Event event) {
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session || !authorized ||
        (event.header_category != NGHTTP2_HCAT_RESPONSE &&
         !(h2_interim_count && event.header_category == NGHTTP2_HCAT_HEADERS))) {
        reject(502);
        return;
    }
    try {
        unsigned status = 0;
        std::size_t count = 0;
        response = std::make_unique<Response>();
        response->version(11);
        for (const auto& [name, value] : event.headers) {
            if (name == ":status") {
                ++count;
                const auto parsed = std::from_chars(value.data(), value.data() + value.size(),
                                                    status);
                if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
                    count = 2;
            } else if (!name.empty() && name.front() != ':') {
                response->insert(name, value);
            } else {
                count = 2;
            }
        }
        if (count == 1 && status >= 100 && status < 200 && status != 101 &&
            !event.end_stream && h2_interim_count < 8 &&
            unambiguous_framing(*response) &&
            !unsafe_connection_nominations(response->base()) &&
            declared_content_length(*response).value_or(0) == 0) {
            ++h2_interim_count;
            response.reset();
            return;
        }
        if (count != 1 || status < 200 || status > 599 || status == 101 ||
            !unambiguous_framing(*response) ||
            unsafe_connection_nominations(response->base()) ||
            declared_content_length(*response).value_or(0) > max_transfer_body_bytes ||
            (event.end_stream && scoped_method != "HEAD" &&
             status != 204 && status != 205 && status != 304 &&
             declared_content_length(*response).value_or(0) != 0)) {
            reject(502);
            return;
        }
        response->result(static_cast<http::status>(status));
        original_response = std::make_unique<Response>();
        original_response->base() = response->base();
        original_response->result(static_cast<http::status>(status));
        original_response->version(11);
        std::optional<std::string_view> media;
        std::string scoped_media;
        if (response->base().count(http::field::content_type) == 1) {
            const auto raw = response->base()[http::field::content_type];
            scoped_media = lower_ascii(std::string_view(raw.data(), raw.size())
                                           .substr(0, raw.find(';')));
            media = scoped_media;
        }
        const ScopeInput input{scoped_host, scoped_port, scoped_path, scoped_method,
                               static_cast<std::uint16_t>(status), media};
        if (session->scope && capture_allowed) {
            if (!session->scope->evaluate(ScopeKind::capture, ScopePhase::response,
                    session->project_id, session->generation, input).include) {
                response_capture_excluded = true;
                if (auto run = session->owner.lock())
                    run->response_capture_excluded.fetch_add(1,
                                                             std::memory_order_relaxed);
                if (session->capture && exchange_id && !capture_gap) {
                    try { session->capture->mark_response_capture_excluded(*exchange_id); }
                    catch (...) { capture_gap = true; note_capture_failure(false); }
                }
            }
        }
        capture_response_received(event.end_stream);
        if (event.end_stream)
            response_ended = true;
        std::optional<Response::header_type> before_rule_headers;
        if (!apply_rewrite_headers(*response, rewrite.get(), RewriteTarget::response_header,
                                   session->project_id, session->generation, input,
                                   session->header_limit, &before_rule_headers)) {
            reject(502);
            return;
        }
        if (maybe_pause(ScopePhase::response, input)) {
            if (intercept_id && response_source && before_rule_headers)
                response_source->base() = std::move(*before_rule_headers);
            return;
        }
        if (start_auto_body(ScopePhase::response)) return;
        forward_response();
    } catch (...) {
        reject(502);
    }
}

void H2Stream::on_response_data(std::string data) {
    if (closed || !response || response_ended ||
        scoped_method == "HEAD" || response->result() == http::status::no_content ||
        response->result() == http::status::reset_content ||
        response->result() == http::status::not_modified ||
        (!body_preparing && data.size() > 65535 - pending_response_bytes) ||
        response_observed + data.size() > max_transfer_body_bytes ||
        (original_response && declared_content_length(*original_response) &&
         response_observed + data.size() >
             *declared_content_length(*original_response))) {
        close();
        return;
    }
    response_observed += data.size();
    if (body_preparing && intercept_phase == ScopePhase::response) {
        if (data.size() > body_limit - source_body.size()) {
            close();
            return;
        }
        const auto size = data.size();
        source_body.append(data);
        if (origin_wire && !origin_wire->consume_stream(origin_id, size)) {
            close();
            return;
        }
        if (response_observed >= last_response_observed_capture &&
            response_observed - last_response_observed_capture >= 256 * 1024)
            capture_response_received(false);
        return;
    }
    pending_response_bytes += data.size();
    if (!data.empty())
        pending_response.push_back(std::move(data));
    if (response_observed >= last_response_observed_capture &&
        response_observed - last_response_observed_capture >= 256 * 1024)
        capture_response_received(false);
    feed_response();
}

void H2Stream::on_response_end() {
    if (closed || response_ended) {
        close();
        return;
    }
    if (original_response && scoped_method != "HEAD" &&
        original_response->result() != http::status::no_content &&
        original_response->result() != http::status::reset_content &&
        original_response->result() != http::status::not_modified &&
        declared_content_length(*original_response) &&
        response_observed != *declared_content_length(*original_response)) {
        close(mapp::LiveOutcome::incomplete);
        return;
    }
    response_ended = true;
    capture_response_received(true);
    if (body_preparing && intercept_phase == ScopePhase::response) {
        finish_prepared_body();
        return;
    }
    feed_response();
}

void H2Stream::forward_response() {
    auto connection = client.lock();
    if (closed || !connection || !connection->wire || !response ||
        client_response_submitted)
        return;
    try {
        detail::H2Wire::Headers headers;
        headers.emplace_back(":status", std::to_string(response->result_int()));
        for (const auto& field : response->base()) {
            const auto name = lower_ascii(std::string_view(field.name_string().data(),
                                                            field.name_string().size()));
            if (name == "connection" || name == "transfer-encoding" || name == "trailer")
                continue;
            headers.emplace_back(name, std::string(field.value().data(), field.value().size()));
        }
        if (!connection->wire->response(client_id, headers)) {
            close();
            return;
        }
        client_response_submitted = true;
        feed_response();
    } catch (...) {
        close();
    }
}

void H2Stream::feed_response() {
    auto connection = client.lock();
    if (closed || feeding_response || !client_response_submitted || !connection ||
        !connection->wire)
        return;
    feeding_response = true;
    if (body_ready && intercept_phase == ScopePhase::response) {
        while (prepared_offset < staged_body.size()) {
            const auto size = (std::min)(static_cast<std::size_t>(transfer_chunk_bytes),
                                         staged_body.size() - prepared_offset);
            if (!connection->wire->queue_data(client_id,
                    staged_body.substr(prepared_offset, size)))
                break;
            prepared_offset += size;
            if (closed)
                break;
        }
    }
    while (!pending_response.empty()) {
        const auto size = pending_response.front().size();
        if (!connection->wire->queue_data(client_id, pending_response.front()))
            break;
        pending_response_bytes -= size;
        pending_response.pop_front();
        if (closed)
            break;
    }
    if (!closed && response_ended && pending_response.empty() &&
        (!body_ready || intercept_phase != ScopePhase::response ||
         prepared_offset == staged_body.size()) &&
        !response_body_final_submitted) {
        response_body_final_submitted = true;
        if (!connection->wire->finish_body(client_id, response_trailers))
            close();
    }
    feeding_response = false;
}

void H2Stream::on_client_drained(std::size_t bytes) {
    if (closed || rejecting)
        return;
    if (!(body_ready && intercept_phase == ScopePhase::response) &&
        origin_wire && !origin_wire->consume_stream(origin_id, bytes)) {
        close();
        return;
    }
    feed_response();
    if (!origin_h2)
        read_h1_response_chunk();
}

void H2Stream::on_client_written(detail::H2Wire::Event event) {
    if (closed)
        return;
    if (event.frame_type == NGHTTP2_DATA)
        response_sent += event.bytes;
    if (event.frame_type == NGHTTP2_HEADERS)
        client_end_on_headers = (event.frame_flags & NGHTTP2_FLAG_END_STREAM) != 0;
    if ((event.frame_type == NGHTTP2_HEADERS ||
         event.frame_type == NGHTTP2_CONTINUATION) &&
        (event.frame_flags & NGHTTP2_FLAG_END_HEADERS)) {
        client_headers_sent = true;
        if (client_end_on_headers)
            client_wire_finished = true;
        capture_response_delivered(client_wire_finished);
    } else if (event.frame_type == NGHTTP2_DATA &&
               (event.frame_flags & NGHTTP2_FLAG_END_STREAM)) {
        client_wire_finished = true;
        capture_response_delivered(true);
    } else if (response_sent >= last_response_sent_capture &&
               response_sent - last_response_sent_capture >= 256 * 1024) {
        capture_response_delivered(false);
    }
    if (client_wire_finished && rejecting)
        close(mapp::LiveOutcome::incomplete);
    else if (client_wire_finished && origin_wire_finished)
        close(mapp::LiveOutcome::complete);
    else if (client_wire_finished && !request_ended)
        close(mapp::LiveOutcome::incomplete);
}

void H2Stream::reject(unsigned status) {
    if (closed || rejecting)
        return;
    if (client_response_submitted) {
        close(mapp::LiveOutcome::incomplete);
        return;
    }
    rejecting = true;
    auto connection = client.lock();
    if (!connection || !connection->wire) {
        close(mapp::LiveOutcome::incomplete);
        return;
    }
    if (origin_operation) {
        origin_operation->cancel();
        origin_operation.reset();
    }
    if (origin_wire) {
        origin_wire->shutdown();
        origin_wire.reset();
    }
    ErrorCode ignored;
    if (origin_socket) {
        origin_socket->cancel(ignored);
        origin_socket->shutdown(tcp::socket::shutdown_both, ignored);
        origin_socket->close(ignored);
    }
    if (intercept_id)
        if (auto session = connection->session.lock())
            if (auto run = session->owner.lock())
                run->forget_intercept(*intercept_id);
    intercept_id.reset();
    intercept_timer.cancel();
    response = std::make_unique<Response>();
    response->version(11);
    response->result(status);
    response->content_length(0);
    client_response_submitted = true;
    response_body_final_submitted = true;
    if (!connection->reject(client_id, status))
        close(mapp::LiveOutcome::incomplete);
    // Keep the stream until the final local status frame is TLS-written. A
    // failed client write must never appear as a delivered local response.
}

void H2Stream::close(mapp::LiveOutcome outcome) {
    if (closed)
        return;
    auto lifetime = shared_from_this();
    closed = true;
    intercept_timer.cancel();
    if (origin_operation) {
        origin_operation->cancel();
        origin_operation.reset();
    }
    if (origin_wire) {
        origin_wire->shutdown();
        origin_wire.reset();
    }
    ErrorCode ignored;
    if (origin_socket) {
        origin_socket->cancel(ignored);
        origin_socket->shutdown(tcp::socket::shutdown_both, ignored);
        origin_socket->close(ignored);
    }
    auto connection = client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (intercept_id && session)
        if (auto run = session->owner.lock())
            run->forget_intercept(*intercept_id);
    intercept_id.reset();
    capture_request_observed(request_ended);
    if (origin_headers_sent)
        capture_request_transmitted(origin_wire_finished);
    if (original_response)
        capture_response_received(response_ended);
    if (client_headers_sent)
        capture_response_delivered(client_wire_finished);
    if (outcome == mapp::LiveOutcome::complete &&
        (!request_ended || !origin_wire_finished || !response_ended ||
         !client_wire_finished))
        outcome = mapp::LiveOutcome::incomplete;
    if (transferring && outcome == mapp::LiveOutcome::incomplete && session)
        if (auto run = session->owner.lock())
            ++run->transfer_failures;
    finish_capture(outcome);
    if (connection && connection->wire && !rejecting && !client_wire_finished)
        (void)connection->wire->reset(client_id, NGHTTP2_CANCEL);
    if (connection)
        connection->remove(client_id);
}

InterceptEditResult edit_h2_intercept(H2Stream& stream, InterceptItem& item, std::uint32_t limit,
                                      const InterceptEdit& edit) {
    InterceptEditResult result;
    const bool is_request = item.phase == ScopePhase::request;
    if (edit.kind == InterceptEditKind::replace_body && !stream.body_ready) {
        result.error = InterceptEditError::unavailable;
        return result;
    }
    if ((is_request && (!stream.request || !stream.request_source)) ||
        (!is_request && (!stream.response || !stream.response_source))) {
        result.error = InterceptEditError::unavailable;
        return result;
    }
    if ((edit.kind == InterceptEditKind::set_header ||
         edit.kind == InterceptEditKind::remove_header) &&
        (!editable_header_name(edit.name) ||
         (edit.kind == InterceptEditKind::set_header &&
          !editable_header_value(edit.value)))) {
        result.error = InterceptEditError::invalid_edit;
        return result;
    }
    const bool original_no_body = !is_request &&
        (stream.scoped_method == "HEAD" ||
         stream.original_response->result() == http::status::no_content ||
         stream.original_response->result() == http::status::reset_content ||
         stream.original_response->result() == http::status::not_modified);
    if (edit.kind == InterceptEditKind::set_status &&
        (is_request || original_no_body || edit.status < 200 || edit.status > 599 ||
         edit.status == 204 || edit.status == 205 || edit.status == 206 ||
         edit.status == 304 ||
         stream.response->base().count(http::field::content_range))) {
        result.error = InterceptEditError::invalid_edit;
        return result;
    }
    std::string next_body;
    if (edit.kind == InterceptEditKind::replace_body)
        next_body = edit.value;
    else if (edit.kind == InterceptEditKind::revert && stream.body_ready)
        next_body = stream.source_body;
    auto apply = [&](auto& candidate, const auto& previous, const auto& source) {
        using Message = std::decay_t<decltype(candidate)>;
        if (edit.kind == InterceptEditKind::set_header)
            candidate.set(beast::string_view(edit.name.data(), edit.name.size()),
                          beast::string_view(edit.value.data(), edit.value.size()));
        else if (edit.kind == InterceptEditKind::remove_header)
            candidate.erase(beast::string_view(edit.name.data(), edit.name.size()));
        else if (edit.kind == InterceptEditKind::set_status) {
            if constexpr (std::is_same_v<Message, Response>)
                candidate.result(static_cast<http::status>(edit.status));
            else
                return false;
        } else if (edit.kind == InterceptEditKind::replace_body) {
            if (candidate.base().count(http::field::content_range) || original_no_body)
                return false;
            candidate.content_length(edit.value.size());
            candidate.erase(http::field::content_encoding);
            candidate.erase("Content-MD5");
            candidate.erase("Digest");
            candidate.erase("Content-Digest");
            candidate.erase("Repr-Digest");
            candidate.erase(http::field::etag);
        } else if (edit.kind == InterceptEditKind::raw_header) {
            if (edit.value.size() < 4 ||
                edit.value.substr(edit.value.size() - 4) != "\r\n\r\n" ||
                edit.value.size() > limit)
                return false;
            http::parser<std::is_same_v<Message, Request>, http::dynamic_body> parser;
            parser.header_limit(limit);
            ErrorCode error;
            const auto used = parser.put(asio::buffer(edit.value), error);
            if (error || used != edit.value.size() || !parser.is_header_done())
                return false;
            if constexpr (std::is_same_v<Message, Request>) {
                if (parser.get().method() != previous.method() ||
                    parser.get().target() != previous.target())
                    return false;
            } else {
                const auto status = parser.get().result_int();
                if (status < 200 || status > 599 ||
                    ((status == 204 || status == 205 || status == 206 || status == 304) &&
                     status != previous.result_int()) ||
                    (status != previous.result_int() &&
                     (original_no_body || previous.base().count(http::field::content_range))))
                    return false;
                candidate.result(static_cast<http::status>(status));
            }
            candidate.base() = parser.get().base();
        } else if (edit.kind == InterceptEditKind::revert) {
            candidate.base() = source.base();
            if constexpr (std::is_same_v<Message, Response>)
                candidate.result(source.result());
        } else {
            return false;
        }
        if (edit.kind == InterceptEditKind::replace_body) {
            std::string wire;
            return unambiguous_framing(candidate) &&
                   !unsafe_connection_nominations(candidate.base()) &&
                   serialize_queued_header(candidate, wire) && wire.size() <= limit;
        }
        return valid_edited_header(candidate, previous, limit) ||
               (edit.kind == InterceptEditKind::revert &&
                [&] { std::string wire; return serialize_queued_header(candidate, wire) && wire.size() <= limit; }());
    };
    bool accepted = false;
    if (is_request) {
        auto candidate = std::make_unique<Request>();
        candidate->base() = stream.request->base();
        candidate->method_string(stream.request->method_string());
        candidate->target(stream.request->target());
        candidate->version(11);
        accepted = apply(*candidate, *stream.request, *stream.request_source);
        if (accepted)
            stream.request.swap(candidate);
    } else {
        auto candidate = std::make_unique<Response>();
        candidate->base() = stream.response->base();
        candidate->result(stream.response->result());
        candidate->version(11);
        accepted = apply(*candidate, *stream.response, *stream.response_source);
        if (accepted) {
            stream.response.swap(candidate);
            item.status = static_cast<std::uint16_t>(stream.response->result_int());
        }
    }
    if (!accepted) {
        result.error = InterceptEditError::invalid_edit;
        return result;
    }
    if (edit.kind == InterceptEditKind::replace_body ||
        (edit.kind == InterceptEditKind::revert && stream.body_ready)) {
        stream.staged_body.swap(next_body);
        stream.prepared_offset = 0;
    }
    result.revision = ++item.revision;
    result.body_ready = stream.body_ready;
    return result;
}

bool Run::enqueue_intercept(const std::shared_ptr<Session>& session, InterceptItem item) {
    if (!accepting || !interception_enabled.load(std::memory_order_relaxed) ||
        pending_intercepts.size() >= intercept_queue_limit) {
        if (pending_intercepts.size() >= intercept_queue_limit)
            ++queue_refusals;
        return false;
    }
    const auto id = next_intercept_id.fetch_add(1, std::memory_order_relaxed);
    if (id == 0)
        return false;
    item.id = id;
    item.generation = generation;
    item.connection_id = session->id;
    try {
        pending_intercepts.emplace(id, PendingIntercept{std::move(item), session, {}, {}, 0});
        pending_intercept_count.store(pending_intercepts.size(), std::memory_order_release);
        session->begin_pause(id, pending_intercepts.at(id).item.phase, intercept_timeout);
        return true;
    } catch (...) {
        forget_intercept(id);
        return false;
    }
}

bool Run::enqueue_intercept(const std::shared_ptr<H2Stream>& stream, InterceptItem item) {
    auto connection = stream->client.lock();
    auto session = connection ? connection->session.lock() : nullptr;
    if (!session || !accepting ||
        !interception_enabled.load(std::memory_order_relaxed) ||
        pending_intercepts.size() >= intercept_queue_limit) {
        if (pending_intercepts.size() >= intercept_queue_limit)
            ++queue_refusals;
        return false;
    }
    const auto id = next_intercept_id.fetch_add(1, std::memory_order_relaxed);
    if (id == 0)
        return false;
    item.id = id;
    item.generation = generation;
    item.connection_id = session->id;
    try {
        pending_intercepts.emplace(id, PendingIntercept{std::move(item), {}, stream, {}, 0});
        pending_intercept_count.store(pending_intercepts.size(), std::memory_order_release);
        stream->begin_pause(id, pending_intercepts.at(id).item.phase, intercept_timeout);
        return true;
    } catch (...) {
        forget_intercept(id);
        return false;
    }
}

bool Run::enqueue_ws_intercept(const std::shared_ptr<WsBridge>& bridge,
                               std::size_t direction,
                               std::shared_ptr<std::string> original,
                               std::shared_ptr<std::string> staged,
                               InterceptItem item) {
    if (!accepting || !interception_enabled.load(std::memory_order_relaxed) ||
        !original || !staged)
        return false;
    const auto queued_bytes = (std::max)(original->size(), staged->size());
    if (queued_bytes > limits.retained_bytes) {
        ++body_refusals;
        return false;
    }
    if (pending_intercepts.size() >= intercept_queue_limit ||
        ws_pending_bytes > intercept_queue_limit * limits.retained_bytes - queued_bytes) {
        ++queue_refusals;
        return false;
    }
    const auto id = next_intercept_id.fetch_add(1, std::memory_order_relaxed);
    if (id == 0)
        return false;
    item.id = id;
    item.generation = generation;
    try {
        pending_intercepts.emplace(id, PendingIntercept{
            std::move(item), {}, {}, bridge, queued_bytes});
        ws_pending_bytes += queued_bytes;
        pending_intercept_count.store(pending_intercepts.size(), std::memory_order_release);
        bridge->begin_pause(direction, id, std::move(original), std::move(staged),
                            pending_intercepts.at(id).item.ws_text, intercept_timeout);
        return true;
    } catch (...) {
        forget_intercept(id);
        return false;
    }
}

void Run::forget_intercept(std::uint64_t id) {
    if (const auto found = pending_intercepts.find(id); found != pending_intercepts.end()) {
        ws_pending_bytes -= found->second.ws_bytes;
        pending_intercepts.erase(found);
    }
    pending_intercept_count.store(pending_intercepts.size(), std::memory_order_release);
}

bool Run::resolve_intercept(std::uint64_t id, InterceptDecision decision,
                            mapp::LiveOutcome outcome) {
    const auto found = pending_intercepts.find(id);
    if (found == pending_intercepts.end())
        return false;
    auto session = found->second.session.lock();
    auto h2_stream = found->second.h2_stream.lock();
    auto ws_bridge = found->second.ws_bridge.lock();
    if (decision == InterceptDecision::forward &&
        ((session && (session->body_preparing ||
                     (session->auto_body_required && !session->auto_body_staged))) ||
         (h2_stream && (h2_stream->body_preparing ||
                        (h2_stream->auto_body_required && !h2_stream->auto_body_staged)))))
        return false;
    forget_intercept(id);
    if (ws_bridge && !ws_bridge->closed) {
        if (decision == InterceptDecision::forward && !accepting) {
            decision = InterceptDecision::drop;
            outcome = mapp::LiveOutcome::cancelled;
        }
        try { ws_bridge->resolve_pause(id, decision, outcome); }
        catch (...) { ws_bridge->finish(mapp::LiveOutcome::incomplete); }
        return true;
    }
    if (h2_stream && !h2_stream->closed) {
        if (decision == InterceptDecision::forward && !accepting) {
            decision = InterceptDecision::drop;
            outcome = mapp::LiveOutcome::cancelled;
        }
        try {
            h2_stream->resolve_pause(decision, outcome);
        } catch (...) {
            h2_stream->close(mapp::LiveOutcome::cancelled);
        }
        return true;
    }
    if (session && !session->closed) {
        if (decision == InterceptDecision::forward && !accepting) {
            decision = InterceptDecision::drop;
            outcome = mapp::LiveOutcome::cancelled;
        }
        try {
            session->resolve_pause(decision, outcome);
        } catch (...) {
            // The queue entry is already gone. Terminate the session even if
            // a new socket operation could not be started after FORWARD.
            if (session->request_parser && session->request)
                session->capture_original_request(session->request_parser->is_done());
            session->finish_capture(mapp::LiveOutcome::cancelled);
            session->close();
        }
    }
    return true;
}

std::size_t Run::resolve_all_intercepts(InterceptDecision decision,
                                        mapp::LiveOutcome outcome) {
    std::size_t resolved = 0;
    while (!pending_intercepts.empty()) {
        const auto id = pending_intercepts.begin()->first;
        if (!resolve_intercept(id, decision, outcome))
            break;
        ++resolved;
    }
    return resolved;
}

Session::Session(std::shared_ptr<Run> run, std::size_t session_id, tcp::socket accepted,
                 std::chrono::milliseconds idle_timeout,
                 std::shared_ptr<const RemoteClientPrincipal> principal)
    : owner(run), project_id(run->project_id), generation(run->generation), id(session_id),
      socket(std::move(accepted)), timer(socket.get_executor()),
      intercept_timer(socket.get_executor()), remote_expiry_timer(socket.get_executor()),
      remote_principal(std::move(principal)), idle_timeout(idle_timeout),
      header_limit(static_cast<std::uint32_t>(run->limits.header_bytes)),
      body_limit(run->limits.retained_bytes),
      access(run->access), scope(run->scope), capture(run->capture),
      capture_source_label(run->capture_source_label),
      client_buffer(max_header_bytes + transfer_chunk_bytes),
      upstream_buffer(max_header_bytes + transfer_chunk_bytes) {}

void WsBridge::start() {
    const auto owner = session.lock();
    if (!owner || owner->closed || !owner->remote_current() || !owner->request ||
        !owner->authorized_request) {
        finish(mapp::LiveOutcome::incomplete);
        return;
    }
    std::weak_ptr<WsBridge> weak = shared_from_this();
    for (std::size_t direction = 0; direction < 2; ++direction) {
        (direction == 0 ? client : origin)->observe_close(
            [weak, direction](websocket::close_reason reason) {
                if (const auto bridge = weak.lock())
                    if (const auto owner = bridge->session.lock())
                        asio::post(owner->socket.get_executor(),
                            [bridge, direction, reason = std::move(reason)]() mutable {
                                bridge->on_control_close(direction, std::move(reason));
                            });
            });
    }
    std::vector<mapp::LiveHeader> headers;
    const auto offered = ws_protocol_offers(owner->request->base());
    if (!offered) {
        owner->send_error(http::status::bad_request);
        return;
    }
    offered_subprotocols = *offered;
    const auto nominated = connection_tokens(owner->request->base());
    for (const auto& field : owner->request->base()) {
        const auto name = lower_ascii({field.name_string().data(),
                                       field.name_string().size()});
        if (std::find(nominated.begin(), nominated.end(), name) != nominated.end() ||
            name == "host" || name == "connection" || name == "upgrade" ||
            name == "proxy-authorization" || name == "proxy-connection" ||
            name == "sec-websocket-protocol" ||
            name == "sec-websocket-key" || name == "sec-websocket-version" ||
            name == "sec-websocket-extensions" || name == "content-length" ||
            name == "transfer-encoding" || name == "trailer" || name == "te" ||
            name == "keep-alive")
            continue;
        headers.push_back({std::string(field.name_string().data(),
                                       field.name_string().size()),
                           std::string(field.value().data(), field.value().size())});
    }
    if (!offered_subprotocols.empty())
        headers.push_back({"Sec-WebSocket-Protocol", offered_subprotocols});
    const auto host = owner->request->base()[http::field::host];
    const auto target = owner->authorized_request->origin_target;
    auto self = shared_from_this();
    origin->handshake(std::string(host.data(), host.size()), target, std::move(headers),
        owner->header_limit,
        [self](const ErrorCode& error, const websocket::response_type& response) {
            self->on_origin(error, response);
        });
}

void WsBridge::on_origin(const ErrorCode& error,
                         const websocket::response_type& origin_response) {
    const auto owner = session.lock();
    if (closed || !owner || owner->closed)
        return;
    if (!owner->remote_current()) { owner->close(); return; }
    if (error == http::error::header_limit)
        if (const auto run = owner->owner.lock()) ++run->header_refusals;
    if (error || origin_response.result() != http::status::switching_protocols) {
        owner->send_error(http::status::bad_gateway);
        return;
    }
    Response bounded_response;
    bounded_response.base() = origin_response.base();
    bounded_response.result(origin_response.result());
    bounded_response.version(origin_response.version());
    std::string response_header;
    if (!serialize_queued_header(bounded_response, response_header) ||
        response_header.size() > owner->header_limit) {
        if (const auto run = owner->owner.lock()) ++run->header_refusals;
        owner->send_error(http::status::bad_gateway);
        return;
    }
    const auto selected = origin_response.base()["Sec-WebSocket-Protocol"];
    // Unlike HTTP Connection tokens, WebSocket subprotocols are case-sensitive.
    // Multiple offer fields are combined before forwarding, then validated
    // against the same ordered list after the origin chooses exactly one.
    if (origin_response.base().count("Sec-WebSocket-Protocol") > 1 ||
        (!selected.empty() &&
         (!valid_ws_protocol_token({selected.data(), selected.size()}) ||
          !has_exact_header_token(offered_subprotocols,
                                  {selected.data(), selected.size()})))) {
        owner->send_error(http::status::bad_gateway);
        return;
    }
    owner->capture_transmitted_request(true);
    owner->response = std::make_unique<Response>();
    owner->response->base() = origin_response.base();
    owner->response->result(http::status::switching_protocols);
    owner->response->version(11);
    if (owner->scope && owner->capture_allowed) {
        const auto decision = owner->scope->evaluate(
            ScopeKind::capture, ScopePhase::response, owner->project_id, owner->generation,
            owner->response_scope_input(*owner->response));
        if (!decision.include) {
            owner->response_capture_excluded = true;
            if (auto run = owner->owner.lock())
                run->response_capture_excluded.fetch_add(1, std::memory_order_relaxed);
            if (owner->capture && owner->exchange_id && !owner->capture_gap) {
                try { owner->capture->mark_response_capture_excluded(*owner->exchange_id); }
                catch (...) { owner->capture_gap = true; owner->note_capture_failure(false); }
            }
        }
    }
    owner->capture_received_response(*owner->response, true);

    websocket::request_type request;
    request.base() = owner->request_parser->get().base();
    request.method(http::verb::get);
    request.target(owner->request_parser->get().target());
    request.version(11);
    std::string prefetched;
    if (owner->client_buffer.size() != 0) {
        if (!serialize_queued_header(*owner->request, prefetched) ||
            owner->client_buffer.size() > transfer_chunk_bytes) {
            owner->send_error(http::status::bad_request);
            return;
        }
        const auto old = prefetched.size();
        prefetched.resize(old + owner->client_buffer.size());
        asio::buffer_copy(asio::buffer(prefetched.data() + old,
                                      owner->client_buffer.size()),
                          owner->client_buffer.data());
        owner->client_buffer.consume(owner->client_buffer.size());
    }
    auto self = shared_from_this();
    client->accept(std::move(request), std::move(prefetched),
                   std::string(selected.data(), selected.size()),
        [self](const ErrorCode& accepted, const websocket::response_type& delivered) {
            self->on_client(accepted, delivered);
        });
}

void WsBridge::on_client(const ErrorCode& error,
                         const websocket::response_type& delivered) {
    const auto owner = session.lock();
    if (closed || !owner || owner->closed)
        return;
    if (!owner->remote_current()) { owner->close(); return; }
    if (error) {
        finish(mapp::LiveOutcome::incomplete);
        return;
    }
    owner->response->base() = delivered.base();
    owner->response->result(http::status::switching_protocols);
    owner->capture_delivered_response(true);
    owner->request_parser.reset();
    owner->timer.cancel();
    read(0);
    read(1);
}

void WsBridge::read(std::size_t direction) {
    if (closed || close_started)
        return;
    auto self = shared_from_this();
    (direction == 0 ? client : origin)->read(
        [self, direction](const ErrorCode& error, bool text, std::string bytes) {
            self->on_read(direction, error, text, std::move(bytes));
        });
}

bool WsBridge::maybe_pause(std::size_t direction,
                           std::shared_ptr<std::string> original,
                           std::shared_ptr<std::string> staged, bool text) {
    const auto owner = session.lock();
    const auto run = owner ? owner->owner.lock() : nullptr;
    if (!owner || !run || !owner->scope ||
        !run->interception_enabled.load(std::memory_order_relaxed))
        return false;
    const auto phase = direction == 0 ? ScopePhase::request : ScopePhase::response;
    try {
        ScopeInput input{owner->scoped_host, owner->scoped_port, owner->scoped_path,
                         owner->scoped_method,
                         direction == 0 ? std::nullopt
                                        : std::optional<std::uint16_t>{101}, {}};
        if (!owner->scope->evaluate(ScopeKind::intercept, phase, owner->project_id,
                                    owner->generation, input).include)
            return false;
        InterceptItem item;
        item.phase = phase;
        item.connection_id = owner->id;
        item.exchange_id = owner->exchange_id.value_or(0);
        item.destination = capture_destination(owner->authorized_request->origin);
        item.target = bounded_queue_target(owner->scoped_path);
        item.method = "WS";
        item.websocket = true;
        item.ws_message_id = pending[direction] ? pending[direction]->id : 0;
        item.ws_ordinal = pending[direction] ? pending[direction]->ordinal : next_ordinal - 1;
        item.ws_text = text;
        if (run->enqueue_ws_intercept(shared_from_this(), direction,
                                      std::move(original), std::move(staged),
                                      std::move(item)))
            return true;
    } catch (...) {
        // A selected message must not bypass interception on scope failure.
    }
    finish(run->accepting ? mapp::LiveOutcome::dropped
                          : mapp::LiveOutcome::cancelled);
    return true;
}

void WsBridge::begin_pause(std::size_t direction, std::uint64_t id,
                           std::shared_ptr<std::string> original,
                           std::shared_ptr<std::string> staged, bool text,
                           std::chrono::milliseconds timeout) {
    const auto owner = session.lock();
    if (!owner || closed || direction > 1 || pause_ids[direction] ||
        !original || !staged)
        throw std::runtime_error("Invalid WS pause");
    auto timer = std::make_unique<asio::steady_timer>(owner->socket.get_executor());
    pause_ids[direction] = id;
    paused_at[direction] = std::chrono::steady_clock::now();
    source_payload[direction] = std::move(original);
    staged_payload[direction] = std::move(staged);
    pause_text[direction] = text;
    pause_timers[direction] = std::move(timer);
    pause_timers[direction]->expires_after(timeout);
    auto self = shared_from_this();
    pause_timers[direction]->async_wait([self, direction, id](const ErrorCode& error) {
        if (error || self->closed || self->pause_ids[direction] != id)
            return;
        if (const auto owner = self->session.lock()) {
            if (const auto run = owner->owner.lock()) {
                ++run->intercept_expiries;
                if (run->resolve_intercept(id, InterceptDecision::drop,
                                           mapp::LiveOutcome::cancelled))
                    return;
            }
        }
        self->finish(mapp::LiveOutcome::cancelled);
    });
}

std::optional<std::size_t> WsBridge::paused_direction(std::uint64_t id) const {
    if (closed)
        return std::nullopt;
    for (std::size_t direction = 0; direction < 2; ++direction)
        if (pause_ids[direction] == id)
            return direction;
    return std::nullopt;
}

InterceptView WsBridge::view_pause(std::uint64_t id,
                                   std::chrono::milliseconds timeout) const {
    const auto direction = paused_direction(id);
    if (!direction || !source_payload[*direction] || !staged_payload[*direction])
        return {InterceptEditError::not_found};
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - paused_at[*direction]);
    if (elapsed >= timeout)
        return {InterceptEditError::not_found};
    InterceptView result;
    result.display_ttl = timeout - elapsed;
    result.body_ready = true;
    result.websocket = true;
    result.source_body = *source_payload[*direction];
    result.staged_body = *staged_payload[*direction];
    return result;
}

InterceptEditResult WsBridge::edit_pause(std::uint64_t id,
                                         const InterceptEdit& edit) {
    const auto direction = paused_direction(id);
    if (!direction || !source_payload[*direction] || !staged_payload[*direction])
        return {.error = InterceptEditError::not_found};
    if (!pause_timers[*direction] ||
        pause_timers[*direction]->expiry() <= std::chrono::steady_clock::now())
        return {.error = InterceptEditError::not_found};
    if (edit.kind != InterceptEditKind::replace_body &&
        edit.kind != InterceptEditKind::revert)
        return {.error = InterceptEditError::invalid_edit};
    const auto& next = edit.kind == InterceptEditKind::revert
        ? *source_payload[*direction] : edit.value;
    if (next.size() > max_ws_message_bytes || next.size() > edit_limit)
        return {.error = InterceptEditError::resource_limit};
    if (pause_text[*direction] && !valid_ws_text(next))
        return {.error = InterceptEditError::invalid_edit};
    staged_payload[*direction] = std::make_shared<std::string>(next);
    return {.body_ready = true};
}

void WsBridge::resolve_pause(std::uint64_t id, InterceptDecision decision,
                             mapp::LiveOutcome outcome) {
    const auto direction = paused_direction(id);
    if (!direction)
        return;
    const auto index = *direction;
    pause_ids[index].reset();
    if (pause_timers[index]) {
        pause_timers[index]->cancel();
        pause_timers[index].reset();
    }
    auto staged = std::move(staged_payload[index]);
    source_payload[index].reset();
    if (decision == InterceptDecision::forward) {
        write(index, std::move(staged), pause_text[index]);
        return;
    }
    if (pending[index]) {
        auto message = *pending[index];
        message.outcome = outcome == mapp::LiveOutcome::cancelled
            ? mapp::LiveWsOutcome::cancelled : mapp::LiveWsOutcome::dropped;
        message.duration_ms = std::chrono::duration<double, std::milli>(
            std::chrono::system_clock::now() - message.started_at).count();
        if (const auto owner = session.lock()) {
            try { owner->capture->ws_finish(message.id, std::move(message)); }
            catch (...) {
                owner->note_capture_failure(false);
                finish(mapp::LiveOutcome::incomplete);
                return;
            }
        }
        pending[index].reset();
    }
    read(index);
}

void WsBridge::write(std::size_t direction, std::shared_ptr<std::string> payload,
                     bool text) {
    if (closed || !payload)
        return;
    if (const auto owner = session.lock(); !owner || !owner->remote_current()) {
        if (owner) owner->close();
        return;
    }
    auto self = shared_from_this();
    (direction == 0 ? origin : client)->write(payload, text,
        [self, direction, payload](const ErrorCode& written) {
            self->on_write(direction, written, payload->size(), *payload);
        });
}

void WsBridge::note_idle_timeout(const ErrorCode& error) {
    if (error != beast::error::timeout || idle_counted)
        return;
    idle_counted = true;
    if (const auto owner = session.lock())
        if (const auto run = owner->owner.lock()) ++run->idle_expiries;
}

void WsBridge::on_read(std::size_t direction, const ErrorCode& error,
                       bool text, std::string bytes) {
    const auto owner = session.lock();
    if (closed || !owner || owner->closed)
        return;
    if (!owner->remote_current()) { owner->close(); return; }
    note_idle_timeout(error);
    if (error == websocket::error::closed) {
        if (close_started)
            return;
        on_control_close(direction, (direction == 0 ? client : origin)->close_reason());
        return;
    }
    if (error == websocket::error::message_too_big || bytes.size() > max_ws_message_bytes)
        if (const auto run = owner->owner.lock()) ++run->body_refusals;
    if (error || bytes.size() > max_ws_message_bytes) {
        finish(mapp::LiveOutcome::incomplete);
        return;
    }
    const auto run = owner->owner.lock();
    pending_rewrite[direction] = run ? run->rewrite : owner->rewrite;
    mapp::LiveWsMessage message;
    message.project_id = owner->project_id;
    message.generation = owner->generation;
    message.connection_id = owner->id;
    message.exchange_id = owner->exchange_id.value_or(0);
    message.ordinal = next_ordinal++;
    message.direction = direction == 0 ? mapp::LiveWsDirection::client_to_origin
                                       : mapp::LiveWsDirection::origin_to_client;
    message.text = text;
    message.original_size = bytes.size();
    message.started_at =
        std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    if (run && run->ws_retain_payload && !owner->response_capture_excluded) {
        message.original_content = bytes.substr(0, retained_limit);
        message.original_availability = bytes.size() > retained_limit
            ? mapp::LiveWsAvailability::truncated_by_limit
            : mapp::LiveWsAvailability::retained;
    }
    if (owner->capture && owner->exchange_id && !owner->capture_gap) {
        try {
            message.id = owner->capture->ws_begin(message);
            if (message.id == 0)
                throw std::runtime_error("WS capture admission unavailable");
            pending[direction] = message;
        } catch (...) {
            owner->note_capture_failure(true);
            finish(mapp::LiveOutcome::incomplete);
            return;
        }
    }
    auto original = std::make_shared<std::string>(std::move(bytes));
    auto staged = original;
    if (text && pending_rewrite[direction]) {
        const auto result = pending_rewrite[direction]->apply(
            direction == 0 ? RewriteTarget::websocket_client_text
                           : RewriteTarget::websocket_origin_text,
            owner->project_id, owner->generation,
            {owner->scoped_host, owner->scoped_port, owner->scoped_path,
             owner->scoped_method, {}, {}}, {}, *original);
        if (!result || !valid_ws_text(result.value)) {
            finish(mapp::LiveOutcome::incomplete);
            return;
        }
        if (result.value != *original)
            staged = std::make_shared<std::string>(std::move(result.value));
    }
    if (maybe_pause(direction, original, staged, text))
        return;
    write(direction, std::move(staged), text);
}

void WsBridge::on_control_close(std::size_t direction,
                                websocket::close_reason reason) {
    if (closed || close_started)
        return;
    close_started = true;
    auto self = shared_from_this();
    (direction == 0 ? origin : client)->close(std::move(reason),
        [self](const ErrorCode& close_error) {
            self->finish(close_error ? mapp::LiveOutcome::incomplete
                                     : mapp::LiveOutcome::complete);
        });
}

void WsBridge::on_write(std::size_t direction, const ErrorCode& error,
                        std::size_t size, std::string transmitted) {
    pending_rewrite[direction].reset();
    const auto owner = session.lock();
    if (closed || !owner || owner->closed)
        return;
    if (!owner->remote_current()) { owner->close(); return; }
    note_idle_timeout(error);
    if (error) {
        finish(mapp::LiveOutcome::incomplete);
        return;
    }
    if (pending[direction]) {
        auto message = *pending[direction];
        message.transmitted_size = size;
        if (message.original_availability == mapp::LiveWsAvailability::retained ||
            message.original_availability == mapp::LiveWsAvailability::truncated_by_limit) {
            message.transmitted_content = transmitted.substr(0, retained_limit);
            message.transmitted_availability = size > retained_limit
                ? mapp::LiveWsAvailability::truncated_by_limit
                : mapp::LiveWsAvailability::retained;
        } else {
            message.transmitted_availability = mapp::LiveWsAvailability::omitted_by_policy;
        }
        message.outcome = mapp::LiveWsOutcome::forwarded;
        message.duration_ms = std::chrono::duration<double, std::milli>(
            std::chrono::system_clock::now() - message.started_at).count();
        try { owner->capture->ws_finish(message.id, std::move(message)); }
        catch (...) {
            owner->note_capture_failure(false);
            finish(mapp::LiveOutcome::incomplete);
            return;
        }
        pending[direction].reset();
    }
    read(direction);
}

void WsBridge::finish(mapp::LiveOutcome outcome) {
    if (closed)
        return;
    auto self = shared_from_this();
    closed = true;
    if (const auto owner = session.lock()) {
        if (const auto run = owner->owner.lock()) {
            for (auto& id : pause_ids) {
                if (id) run->forget_intercept(*id);
                id.reset();
            }
        }
        for (auto& timer : pause_timers)
            if (timer) { timer->cancel(); timer.reset(); }
        for (auto& source : source_payload) source.reset();
        for (auto& staged : staged_payload) staged.reset();
        for (auto& row : pending) {
            if (!row)
                continue;
            auto terminal = *row;
            terminal.outcome = outcome == mapp::LiveOutcome::cancelled
                ? mapp::LiveWsOutcome::cancelled
                : outcome == mapp::LiveOutcome::dropped
                    ? mapp::LiveWsOutcome::dropped
                    : mapp::LiveWsOutcome::incomplete;
            try { owner->capture->ws_finish(terminal.id, std::move(terminal)); }
            catch (...) { owner->note_capture_failure(false); }
            row.reset();
        }
        owner->finish_capture(outcome);
        owner->close();
    }
}

void Session::begin_websocket(const Authorization& authorized) {
    authorized_request = authorized;
    request = std::make_unique<Request>();
    request->base() = request_parser->get().base();
    request->method(http::verb::get);
    request->target(request_parser->get().target());
    request->version(11);
    if (!admit_capture())
        return;
    transferring = true;
    request->target(authorized.origin_target);
    request->base().erase(http::field::proxy_authorization);
    request->base().erase(http::field::proxy_connection);
    if (inspection_active) {
        if (!origin_tls_ready || origin_h2 || !inspection_ca_unchanged()) {
            send_error(http::status::bad_gateway);
            return;
        }
        handshake_websocket_origin();
    } else {
        connect_authorized_origin(&Session::handshake_websocket_origin);
    }
}

void Session::handshake_websocket_origin() {
    if (closed || !remote_current() || !upstream || (inspection_active && !upstream_tls)) {
        send_error(http::status::bad_gateway);
        return;
    }
    std::shared_ptr<WsPeer> client_peer;
    std::shared_ptr<WsPeer> origin_peer;
    if (inspection_active) {
        client_peer = std::make_shared<WsPeerImpl<TlsStream>>(*client_tls, idle_timeout);
        origin_peer = std::make_shared<WsPeerImpl<TlsStream>>(*upstream_tls, idle_timeout);
    } else {
        client_peer = std::make_shared<WsPeerImpl<tcp::socket>>(socket, idle_timeout);
        origin_peer = std::make_shared<WsPeerImpl<tcp::socket>>(*upstream, idle_timeout);
    }
    ws_bridge = std::make_shared<WsBridge>(shared_from_this(), std::move(client_peer),
                                           std::move(origin_peer));
    if (const auto run = owner.lock()) {
        ws_bridge->retained_limit = (std::min)(max_ws_retained_bytes, run->limits.retained_bytes);
        ws_bridge->edit_limit = run->limits.retained_bytes;
    }
    try { ws_bridge->start(); }
    catch (...) { send_error(http::status::bad_gateway); }
}

void Session::release_origin_stream() {
    if (origin_stream_counted) {
        if (auto run = owner.lock())
            --run->active_streams;
        origin_stream_counted = false;
    }
}

void Session::limit_headers(detail::H2Wire& wire) const {
    wire.set_header_limit(header_limit, [weak = owner] {
        if (auto run = weak.lock())
            ++run->header_refusals;
    });
}

void Session::check_header_error(const ErrorCode& error) const {
    if (error == http::error::header_limit)
        if (auto run = owner.lock())
            ++run->header_refusals;
}

bool Session::apply_request_scope(const Authorization& authorized, std::string_view method,
                                  std::string_view target, bool inspected) {
    capture_allowed = true;
    scoped_host = !authorized.logical_host.empty()
                      ? authorized.logical_host
                      : (inspected ? authorized.tls_hostname : authorized.origin.address);
    // AccessGate requires each TLS grant's requested and pinned ports to match.
    scoped_port = authorized.origin.port;
    scoped_method = method;
    scoped_path.assign(target.substr(0, target.find('?')));
    if (!scope)
        return true;
    const ScopeInput input{scoped_host, scoped_port, scoped_path, scoped_method, {}, {}};
    const auto route = scope->evaluate(ScopeKind::route, ScopePhase::request,
                                       project_id, generation, input);
    if (!route.include) {
        if (auto run = owner.lock())
            run->route_excluded.fetch_add(1, std::memory_order_relaxed);
        send_error(http::status::forbidden);
        return false;
    }
    const auto capture_decision = scope->evaluate(
        ScopeKind::capture, ScopePhase::request, project_id, generation, input);
    capture_allowed = capture_decision.include;
    if (!capture_allowed) {
        if (auto run = owner.lock())
            run->capture_excluded.fetch_add(1, std::memory_order_relaxed);
    }
    return true;
}

ScopeInput Session::response_scope_input(const Response& origin) {
    scoped_media.clear();
    std::optional<std::string_view> media;
    if (origin.base().count(http::field::content_type) == 1) {
        const auto raw = origin.base()[http::field::content_type];
        std::string_view value(raw.data(), raw.size());
        value = value.substr(0, value.find(';'));
        const auto first = value.find_first_not_of(" \t");
        if (first != std::string_view::npos) {
            value.remove_prefix(first);
            value.remove_suffix(value.size() - value.find_last_not_of(" \t") - 1);
            scoped_media = lower_ascii(value);
            media = scoped_media;
        }
    }
    return {scoped_host, scoped_port, scoped_path, scoped_method,
            static_cast<std::uint16_t>(origin.result_int()), media};
}

void Session::start() {
    if (!remote_current()) {
        close();
        return;
    }
    arm_remote_expiry();
    refresh_idle_timer();
    if (access) {
        read_request();
        return;
    }
    // The lifecycle-only mode remains fail-closed. It never interprets or
    // forwards client bytes, even if a caller binds and connects successfully.
    auto self = shared_from_this();
    socket.async_read_some(asio::buffer(first_byte),
                           [self](const ErrorCode&, std::size_t) { self->close(); });
}

bool Session::remote_current() const noexcept {
    return !remote_principal ||
           (remote_principal->project_id() == project_id && remote_principal->current() &&
            std::chrono::system_clock::now() < remote_principal->expires_at());
}

void Session::arm_remote_expiry() {
    if (!remote_principal || closed) return;
    if (!remote_current()) {
        close();
        return;
    }
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        remote_principal->expires_at() - std::chrono::system_clock::now());
    remote_expiry_timer.expires_after((std::min)(remaining, std::chrono::milliseconds{1000}));
    auto self = shared_from_this();
    remote_expiry_timer.async_wait([self](const ErrorCode& error) {
        if (error || self->closed) return;
        if (!self->remote_current()) self->close();
        else self->arm_remote_expiry();
    });
}

void Session::refresh_idle_timer() {
    if (closed)
        return;
    timer.expires_after(idle_timeout);
    auto self = shared_from_this();
    timer.async_wait([self](const ErrorCode& error) {
        if (error || self->intercept_id)
            return;
        if (self->h2_connection)
            for (const auto& [id, stream] : self->h2_connection->streams) {
                (void)id;
                if (stream && stream->intercept_id) {
                    self->refresh_idle_timer();
                    return;
                }
            }
        if (auto run = self->owner.lock())
            ++run->idle_expiries;
        self->close();
    });
}

void Session::begin_pause(std::uint64_t queue_id, ScopePhase phase,
                          std::chrono::milliseconds timeout) {
    intercept_id = queue_id;
    paused_at = std::chrono::steady_clock::now();
    intercept_phase = phase;
    body_preparing = false;
    body_ready = false;
    auto_body_required = false;
    auto_body_staged = false;
    source_body.clear();
    staged_body.clear();
    h2_prepared_response_offset = 0;
    if (phase == ScopePhase::request && request) {
        request_source = std::make_unique<Request>();
        request_source->base() = request->base();
        request_source->method_string(request->method_string());
        request_source->target(request->target());
        request_source->version(request->version());
    } else if (phase == ScopePhase::response && response) {
        response_source = std::make_unique<Response>();
        response_source->base() = response->base();
        response_source->result(response->result());
        response_source->version(response->version());
    }
    timer.cancel();
    intercept_timer.expires_after(timeout);
    auto self = shared_from_this();
    intercept_timer.async_wait([self, queue_id](const ErrorCode& error) {
        if (error || self->closed || self->intercept_id != queue_id)
            return;
        if (auto run = self->owner.lock()) {
            ++run->intercept_expiries;
            if (!run->resolve_intercept(queue_id, InterceptDecision::drop,
                                        mapp::LiveOutcome::cancelled))
                self->close();
        } else {
            self->close();
        }
    });
    // Selected bounded text bodies are prepared and rule-staged while the
    // intercept remains queued. Run refuses FORWARD until staging completes.
    (void)start_auto_body(phase);
}

void Session::resolve_pause(InterceptDecision decision, mapp::LiveOutcome outcome) {
    if (closed || !intercept_id)
        return;
    const auto phase = intercept_phase;
    intercept_id.reset();
    intercept_timer.cancel();
    if (decision == InterceptDecision::drop) {
        if (request_parser && request)
            capture_original_request(request_parser->is_done());
        finish_capture(outcome);
        close();
        return;
    }
    if (phase == ScopePhase::request) {
        if (start_auto_body(ScopePhase::request)) return;
        if (inspection_active) {
            if (origin_tls_ready)
                write_origin_request();
            else
                connect_inspected_origin();
        } else {
            connect_origin();
        }
    } else {
        if (start_auto_body(ScopePhase::response)) return;
        if (origin_h2)
            write_h2_response_header();
        else
            write_response(false);
    }
}

bool Session::can_prepare_body() const {
    if (!intercept_id || closed)
        return false;
    if (intercept_phase == ScopePhase::request) {
        if (!request || !request_parser || request->chunked() || !trailer_names.empty())
            return false;
        const auto length = declared_content_length(*request);
        return length ? *length <= body_limit : request_parser->is_done();
    }
    if (!response || !response_origin_metadata || head_request ||
        !response_trailer_names.empty() || response->result() == http::status::no_content ||
        response->result() == http::status::not_modified ||
        response->result() == http::status::reset_content)
        return false;
    if (origin_h2 &&
        outbound_response_trailers.begin() != outbound_response_trailers.end())
        return false;
    if (!origin_h2 && (!response_parser || response->chunked()))
        return false;
    const auto media = response_origin_metadata->base()[http::field::content_type];
    if (lower_ascii(std::string_view(media.data(), media.size())).starts_with("text/event-stream"))
        return false;
    const auto length = declared_content_length(origin_h2 ? *response_origin_metadata
                                                           : *response);
    return length ? *length <= body_limit
                  : (origin_h2 ? h2_response_ended && h2_response_queued <= body_limit
                               : response_parser->is_done());
}

bool Session::start_auto_body(ScopePhase phase) {
    if ((auto_body_staged && intercept_phase == phase) || !rewrite || closed || !request ||
        (phase == ScopePhase::response && !response))
        return false;
    const auto target = phase == ScopePhase::request ? RewriteTarget::request_body
                                                       : RewriteTarget::response_body;
    const http::fields& header = phase == ScopePhase::request
        ? static_cast<const http::fields&>(request->base())
        : static_cast<const http::fields&>(response_origin_metadata->base());
    std::string media;
    if (header.count(http::field::content_type) == 1) {
        const auto raw = header[http::field::content_type];
        media.assign(raw.data(), raw.size());
    }
    const ScopeInput input{scoped_host, scoped_port, scoped_path, scoped_method,
                           phase == ScopePhase::response
                               ? std::optional<std::uint16_t>(response->result_int())
                               : std::nullopt,
                           media.empty() ? std::nullopt
                                         : std::optional<std::string_view>(media)};
    if (!rewrite->selects(target, project_id, generation, input)) return false;
    auto_body_required = true;
    const auto fail = [&] {
        if (phase == ScopePhase::request)
            send_error(http::status::unprocessable_entity);
        else
            send_error(http::status::bad_gateway);
        return true;
    };
    if (phase == ScopePhase::response && body_ready &&
        intercept_phase == ScopePhase::request) {
        if (origin_h2 && !h2_request_wire_finished) return fail();
        // An H2 origin returns directly to on_h2_origin(), without the
        // read_response() reset used for an H1 origin. Never reuse request
        // staging as the source of the selected response body.
        body_ready = false;
        body_preparing = false;
        auto_body_staged = false;
        source_body.clear();
        staged_body.clear();
        h2_prepared_offset = 0;
    }
    if (body_ready) {
        intercept_phase = phase;
        auto_rewrite_body = true;
        finish_auto_body();
        return true;
    }
    const http::fields& original = phase == ScopePhase::request
        ? static_cast<const http::fields&>(request->base())
        : static_cast<const http::fields&>(response_origin_metadata->base());
    if (original.count(http::field::content_encoding) ||
        original.count(http::field::content_range) ||
        (phase == ScopePhase::request &&
         (request->chunked() || !trailer_names.empty())) ||
        (phase == ScopePhase::response &&
         (head_request || !response_trailer_names.empty() ||
          response->result() == http::status::no_content ||
          response->result() == http::status::not_modified ||
          response->result() == http::status::reset_content ||
          (!origin_h2 && (!response_parser || response_parser->get().chunked())))))
        return fail();
    const auto expected = phase == ScopePhase::request
        ? declared_content_length(*request)
        : declared_content_length(*response_origin_metadata);
    if (!expected || *expected > (std::min)(body_limit, static_cast<std::size_t>(64 * 1024)))
        return fail();
    intercept_phase = phase;
    auto_rewrite_body = true;
    body_preparing = true;
    body_ready = false;
    source_body.clear();
    staged_body.clear();
    try {
        source_body.reserve(static_cast<std::size_t>(*expected));
        staged_body.reserve(static_cast<std::size_t>(*expected));
        read_prepared_body();
    } catch (...) {
        auto_rewrite_body = false;
        return fail();
    }
    return true;
}

void Session::finish_auto_body() {
    if (!auto_rewrite_body || !rewrite || !body_ready) return;
    const auto phase = intercept_phase;
    auto_rewrite_body = false;
    const auto target = phase == ScopePhase::request ? RewriteTarget::request_body
                                                       : RewriteTarget::response_body;
    const http::fields& header = phase == ScopePhase::request
        ? static_cast<const http::fields&>(request->base())
        : static_cast<const http::fields&>(response_origin_metadata->base());
    std::string media;
    if (header.count(http::field::content_type) == 1) {
        const auto raw = header[http::field::content_type];
        media.assign(raw.data(), raw.size());
    }
    const auto result = rewrite->apply(target, project_id, generation,
        {scoped_host, scoped_port, scoped_path, scoped_method,
         phase == ScopePhase::response
             ? std::optional<std::uint16_t>(response->result_int()) : std::nullopt,
         media.empty() ? std::nullopt : std::optional<std::string_view>(media)},
        {}, staged_body);
    if (!result) {
        if (phase == ScopePhase::request)
            send_error(http::status::unprocessable_entity);
        else
            send_error(http::status::bad_gateway);
        return;
    }
    staged_body = std::move(result.value);
    if (!result.changed_rules.empty()) {
        http::fields& fields = phase == ScopePhase::request
            ? static_cast<http::fields&>(request->base())
            : static_cast<http::fields&>(response->base());
        for (auto name : {"digest", "content-digest", "content-md5", "repr-digest", "etag"})
            fields.erase(name);
    }
    if (phase == ScopePhase::request) {
        request->content_length(staged_body.size());
        auto_body_staged = true;
        if (intercept_id) return;
        if (inspection_active) {
            if (origin_tls_ready) write_origin_request();
            else connect_inspected_origin();
        } else connect_origin();
    } else {
        response->chunked(false);
        response->content_length(staged_body.size());
        auto_body_staged = true;
        if (intercept_id) return;
        if (origin_h2) write_h2_response_header();
        else write_response(false);
    }
}

void Session::start_replay_body() {
    if (!replay_permit || !replay_used || !request_parser || !request ||
        replay_permit->body_size > (std::min)(body_limit, std::size_t{64 * 1024}) ||
        request->chunked() || !trailer_names.empty()) {
        send_error(http::status::unprocessable_entity);
        return;
    }
    intercept_phase = ScopePhase::request;
    body_preparing = true;
    body_ready = false;
    replay_body_preparing = true;
    source_body.clear();
    staged_body.clear();
    try {
        source_body.reserve(replay_permit->body_size);
        read_prepared_body();
    } catch (...) {
        replay_body_preparing = false;
        send_error(http::status::service_unavailable);
    }
}

void Session::finish_replay_body() {
    if (!replay_body_preparing || !replay_permit || !body_ready) return;
    replay_body_preparing = false;
    try {
        if (source_body.size() != replay_permit->body_size ||
            sha256_hex(source_body) != replay_permit->body_sha256) {
            send_error(http::status::forbidden);
            return;
        }
    } catch (...) {
        send_error(http::status::service_unavailable);
        return;
    }
    request->content_length(staged_body.size());
    if (inspection_active) {
        if (origin_tls_ready) write_origin_request();
        else connect_inspected_origin();
    } else {
        connect_origin();
    }
}

void Session::read_prepared_body() {
    if (closed || (!intercept_id && !auto_rewrite_body && !replay_body_preparing) ||
        !body_preparing)
        return;
    const bool is_request = intercept_phase == ScopePhase::request;
    if (!is_request && origin_h2) {
        if (!h2_origin_wire || !response_origin_metadata ||
            outbound_response_trailers.begin() != outbound_response_trailers.end()) {
            pause_failure_outcome = mapp::LiveOutcome::incomplete;
            close();
            return;
        }
        while (!h2_response_chunks.empty()) {
            const auto size = h2_response_chunks.front().size();
            if (size > body_limit - source_body.size() ||
                size > h2_response_queued) {
                pause_failure_outcome = mapp::LiveOutcome::incomplete;
                close();
                return;
            }
            source_body.append(h2_response_chunks.front());
            h2_response_chunks.pop_front();
            h2_response_queued -= size;
            if (!h2_origin_wire->consume_stream(h2_origin_stream_id, size)) {
                pause_failure_outcome = mapp::LiveOutcome::incomplete;
                close();
                return;
            }
        }
        if (h2_response_ended) {
            const auto expected = declared_content_length(*response_origin_metadata);
            if ((expected && *expected != response_observed) ||
                source_body.size() != response_observed) {
                pause_failure_outcome = mapp::LiveOutcome::incomplete;
                close();
                return;
            }
            body_preparing = false;
            body_ready = true;
            staged_body = source_body;
            capture_received_response(*response, true);
            if (auto_rewrite_body) finish_auto_body();
        }
        return;
    }
    if ((is_request && request_parser->is_done()) ||
        (!is_request && response_parser->is_done())) {
        body_preparing = false;
        body_ready = true;
        staged_body = source_body;
        if (is_request)
            capture_original_request(true);
        else
            capture_received_response(*response, true);
        if (auto_rewrite_body) finish_auto_body();
        if (replay_body_preparing) finish_replay_body();
        return;
    }
    auto self = shared_from_this();
    if (is_request) {
        auto& body = request_parser->get().body();
        body.data = request_bytes.data();
        body.size = request_bytes.size();
        with_client_stream([&](auto& stream) {
            http::async_read_some(stream, client_buffer, *request_parser,
                [self](const ErrorCode& error, std::size_t) {
                    if (self->closed || (!self->intercept_id && !self->auto_rewrite_body &&
                                         !self->replay_body_preparing) ||
                        !self->body_preparing)
                        return;
                    const auto size = self->request_bytes.size() -
                                      self->request_parser->get().body().size;
                    if (size > self->body_limit - self->source_body.size()) {
                        self->pause_failure_outcome = mapp::LiveOutcome::incomplete;
                        self->close();
                        return;
                    }
                    self->source_body.append(self->request_bytes.data(), size);
                    self->request_observed += size;
                    if (error && error != http::error::need_buffer &&
                        !(error == http::error::end_of_stream && self->request_parser->is_done())) {
                        self->pause_failure_outcome = mapp::LiveOutcome::incomplete;
                        self->close();
                        return;
                    }
                    self->read_prepared_body();
                });
        });
    } else {
        auto& body = response_parser->get().body();
        body.data = response_bytes.data();
        body.size = response_bytes.size();
        with_upstream_stream([&](auto& stream) {
            http::async_read_some(stream, upstream_buffer, *response_parser,
                [self](const ErrorCode& error, std::size_t) {
                    if (self->closed || (!self->intercept_id && !self->auto_rewrite_body) ||
                        !self->body_preparing)
                        return;
                    const auto size = self->response_bytes.size() -
                                      self->response_parser->get().body().size;
                    if (size > self->body_limit - self->source_body.size()) {
                        self->pause_failure_outcome = mapp::LiveOutcome::incomplete;
                        self->capture_received_response(*self->response, false);
                        self->close();
                        return;
                    }
                    self->source_body.append(self->response_bytes.data(), size);
                    self->response_observed += size;
                    if (error && error != http::error::need_buffer &&
                        !(error == http::error::end_of_stream && self->response_parser->is_done())) {
                        self->pause_failure_outcome = mapp::LiveOutcome::incomplete;
                        self->capture_received_response(*self->response, false);
                        self->close();
                        return;
                    }
                    self->read_prepared_body();
                });
        });
    }
}

bool Session::maybe_pause(ScopePhase phase, const ScopeInput& input) {
    auto run = owner.lock();
    if (!run || !scope || !run->interception_enabled.load(std::memory_order_relaxed))
        return false;
    try {
        if (!scope->evaluate(ScopeKind::intercept, phase, project_id, generation, input).include)
            return false;
        InterceptItem item;
        item.phase = phase;
        item.exchange_id = exchange_id.value_or(0);
        item.destination = capture_destination(authorized_request->origin);
        const auto redacted = capture_request(*request);
        item.target = bounded_queue_target(redacted.target);
        item.method = redacted.method.substr(0, 64);
        if (phase == ScopePhase::response && response)
            item.status = static_cast<std::uint16_t>(response->result_int());
        if (run->enqueue_intercept(shared_from_this(), std::move(item)))
            return true;
    } catch (...) {
        // Scope/metadata allocation failure must not fault the worker or
        // turn an in-scope request into an unreviewed forward.
    }
    // Saturation or allocation failure is terminal and fail-closed; no origin
    // application bytes are sent for request-phase overflow.
    if (request_parser && request)
        capture_original_request(request_parser->is_done());
    finish_capture(run->accepting ? mapp::LiveOutcome::dropped
                                  : mapp::LiveOutcome::cancelled);
    close();
    return true;
}

void Session::read_request() {
    if (closed)
        return;
    if (!remote_current()) { close(); return; }
    if (!replay_permit)
        if (auto run = owner.lock()) rewrite = run->rewrite;
    authorized_request.reset();
    trailer_names.clear();
    outbound_trailers.clear();
    generated_continue = false;
    capture_allowed = true;
    response_capture_excluded = false;
    scoped_host.clear();
    scoped_path.clear();
    scoped_method.clear();
    request_observed = 0;
    request_sent = 0;
    last_original_capture = 0;
    last_request_capture = 0;
    request_header_sent = false;
    request_parser = std::make_unique<http::request_parser<http::buffer_body>>();
    request_parser->header_limit(header_limit);
    request_parser->body_limit(max_transfer_body_bytes);
    refresh_idle_timer();
    auto self = shared_from_this();
    http::async_read_header(
        socket, client_buffer, *request_parser, [self](const ErrorCode& error, std::size_t) {
            if (self->closed)
                return;
            self->check_header_error(error);
            if (error == http::error::end_of_stream || error == asio::error::eof) {
                self->close();
            } else if (error == http::error::body_limit) {
                self->send_error(http::status::payload_too_large);
            } else if (error) {
                self->send_error(http::status::bad_request);
            } else {
                self->handle_request_header();
            }
        });
}

void Session::handle_request_header() {
    if (!remote_current()) { close(); return; }
    if (replay_permit) { send_error(http::status::forbidden); return; }
    const auto& header = request_parser->get();
    if (header.version() != 11 || !unambiguous_framing(header) ||
        unsafe_connection_nominations(header.base())) {
        send_error(http::status::bad_request);
        return;
    }
    if (declared_content_length(header).value_or(0) > max_transfer_body_bytes) {
        send_error(http::status::payload_too_large);
        return;
    }
    const bool websocket_upgrade = header.base().count(http::field::upgrade) != 0;
    if (websocket_upgrade && !valid_websocket_upgrade(header)) {
        send_error(http::status::bad_request);
        return;
    }
    std::vector<std::string_view> credentials;
    std::string_view host;
    std::size_t host_count = 0;
    std::size_t expect_count = 0;
    bool continue_expected = false;
    for (const auto& field : header.base()) {
        if (field.name() == http::field::proxy_authorization)
            credentials.emplace_back(field.value().data(), field.value().size());
        if (field.name() == http::field::host) {
            host = std::string_view(field.value().data(), field.value().size());
            ++host_count;
        }
        if (field.name() == http::field::expect) {
            ++expect_count;
            continue_expected =
                lower_ascii(std::string_view(field.value().data(), field.value().size())) ==
                "100-continue";
        }
    }
    if (host_count != 1) {
        send_error(http::status::bad_request);
        return;
    }
    if (expect_count > 1 || (expect_count && !continue_expected)) {
        send_error(http::status::expectation_failed);
        return;
    }
    const bool is_connect = header.method() == http::verb::connect;
    if (is_connect && (expect_count || header.base().count(http::field::content_length) != 0 ||
                       header.base().count(http::field::transfer_encoding) != 0 ||
                       header.base().count(http::field::trailer) != 0)) {
        send_error(http::status::bad_request);
        return;
    }
    const auto target = std::string_view(header.target().data(), header.target().size());
    if (credentials.size() == 1) {
        if (auto run = owner.lock()) {
            if (auto replay = run->take_replay(credentials.front())) {
                replay_permit = std::move(replay->permit);
                access = std::move(replay->gate);
                rewrite.reset(); // The editor confirms the final bytes, not auto rules.
                const bool outer_ok = is_connect
                    ? replay_permit->scheme == "https" && target == replay_permit->host &&
                      host == replay_permit->host && !websocket_upgrade
                    : replay_permit->scheme == "http" &&
                      replay_permit->protocol == "HTTP/1.1" && !websocket_upgrade &&
                      std::string_view(header.method_string().data(),
                                       header.method_string().size()) == replay_permit->method &&
                      target == replay_permit->target && host == replay_permit->host &&
                      !header.chunked() &&
                      declared_content_length(header).value_or(0) == replay_permit->body_size &&
                      replay_headers_match(header.base(), *replay_permit);
                if (!outer_ok) { send_error(http::status::forbidden); return; }
            }
        }
    }
    std::string normalized_target;
    if (websocket_upgrade && target.size() >= 5 &&
        lower_ascii(target.substr(0, 5)) == "ws://") {
        normalized_target = "http://";
        normalized_target.append(target.substr(5));
    }
    const auto authorized =
        is_connect ? access->authorize_connect(project_id, generation, credentials, target, host)
                   : access->authorize_http(project_id, generation, credentials,
                         normalized_target.empty() ? target : std::string_view(normalized_target),
                         host);
    if (!authorized) {
        switch (authorized.error) {
        case AccessError::missing_or_duplicate_credential:
        case AccessError::invalid_credential:
            send_error(http::status::proxy_authentication_required);
            break;
        case AccessError::malformed_target:
        case AccessError::authority_mismatch:
            send_error(http::status::bad_request);
            break;
        default:
            send_error(http::status::forbidden);
            break;
        }
        return;
    }
    if (replay_permit && is_connect && authorized.connect_mode != ConnectMode::inspect) {
        send_error(http::status::forbidden);
        return;
    }

    if (is_connect) {
        if (scope) {
            // Apply authority-only rules before either tunnel dials. Rules
            // needing an inner path or method fail closed on opaque CONNECT;
            // inspected HTTPS receives a second check after decryption.
            const auto route = scope->evaluate_connect_outer(
                project_id, generation, authorized.tls_hostname, authorized.origin.port,
                authorized.connect_mode == ConnectMode::inspect);
            if (!route.include) {
                if (auto run = owner.lock())
                    run->route_excluded.fetch_add(1, std::memory_order_relaxed);
                send_error(http::status::forbidden);
                return;
            }
        }
        authorized_request = authorized;
        // async_read_header may have read tunnel bytes into client_buffer.
        // Drop only the HTTP parser; those bytes are sent upstream verbatim
        // after the origin connects and the 200 response reaches the client.
        request_parser.reset();
        if (authorized.connect_mode == ConnectMode::inspect) {
            inspection_requested = true;
            inspection_host = authorized.tls_hostname;
            prepare_inspection();
        } else {
            connect_tunnel();
        }
        return;
    }

    if (websocket_upgrade) {
        if (!apply_request_scope(authorized, "GET", authorized.origin_target, false))
            return;
        begin_websocket(authorized);
        return;
    }

    const auto trailers = declared_trailers(header);
    if (!trailers) {
        send_error(http::status::bad_request);
        return;
    }
    trailer_names = *trailers;
    if (!trailer_names.empty())
        request_parser->merge_all_trailers(true);
    if (!apply_request_scope(authorized,
                             std::string_view(header.method_string().data(),
                                              header.method_string().size()),
                             authorized.origin_target, false))
        return;
    authorized_request = authorized;
    client_keep_alive = header.keep_alive();
    head_request = header.method() == http::verb::head;
    if (continue_expected && !request_parser->is_done()) {
        generated_continue = true;
        continue_response =
            std::make_unique<http::response<http::empty_body>>(static_cast<http::status>(100), 11);
        refresh_idle_timer();
        auto self = shared_from_this();
        http::async_write(socket, *continue_response, [self](const ErrorCode& error, std::size_t) {
            if (self->closed)
                return;
            self->continue_response.reset();
            if (error)
                self->close();
            else
                self->read_request_body();
        });
        return;
    }
    read_request_body();
}

void Session::read_request_body() {
    finish_request();
}

void Session::note_capture_failure(bool admission) {
    if (auto run = owner.lock()) {
        run->capture_failures.fetch_add(1, std::memory_order_relaxed);
        if (admission)
            run->capture_admission_failures.fetch_add(1, std::memory_order_relaxed);
        else
            ++run->capture_gaps;
    }
}

bool Session::admit_capture() {
    try {
        request_original_metadata = std::make_unique<Request>();
        request_original_metadata->base() = request->base();
        if (replay_permit && (!capture || !capture_allowed || replay_used)) {
            send_error(http::status::forbidden);
            return false;
        }
        if (!capture || !capture_allowed)
            return true;
        mapp::LiveExchangeStart start;
        start.project_id = project_id;
        start.generation = generation;
        start.connection_id = static_cast<std::uint64_t>(id);
        start.source_label = capture_source_label;
        if (replay_permit) {
            start.source_label = "replay";
            start.replay_of = replay_permit->source_exchange_id;
            start.replay_command_id = replay_permit->command_id;
        }
        start.protocol = "HTTP/1.1";
        start.origin_protocol = origin_h2 ? mapp::LiveHopProtocol::http_2
                                          : mapp::LiveHopProtocol::http_1_1;
        start.origin_stream_id = origin_h2 && h2_origin_wire
                                     ? h2_origin_wire->next_stream_id() : 0;
        start.normalization = origin_h2 ? mapp::LiveNormalization::h1_to_h2
                                        : mapp::LiveNormalization::none;
        start.scheme = inspection_active ? mapp::LiveScheme::https : mapp::LiveScheme::http;
        start.destination = capture_destination(authorized_request->origin);
        start.started_at =
            std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
        start.original_request = capture_request(*request, 0, request_parser->is_done());
        exchange_started = std::chrono::steady_clock::now();
        const auto admitted = capture->start(std::move(start));
        if (admitted == 0)
            throw std::runtime_error("Capture did not return an exchange ID");
        exchange_id = admitted;
        if (replay_permit) replay_used = true;
        capture_gap = false;
        return true;
    } catch (...) {
        note_capture_failure(true);
        send_error(http::status::service_unavailable);
        return false;
    }
}

void Session::capture_original_request(bool complete_body) {
    if (!capture || !exchange_id || capture_gap)
        return;
    try {
        capture->request_observed(*exchange_id,
                                  capture_body(request_original_metadata ? *request_original_metadata
                                                                         : *request,
                                               request_observed, complete_body));
        last_original_capture = request_observed;
    } catch (...) {
        capture_gap = true;
        note_capture_failure(false);
    }
}

void Session::capture_transmitted_request(bool complete_body) {
    if (!capture || !exchange_id || capture_gap)
        return;
    try {
        auto sent = capture_request(*request, request_sent, complete_body);
        if (origin_h2) {
            sent.headers.erase(std::remove_if(sent.headers.begin(), sent.headers.end(),
                [](const mapp::LiveHeader& field) {
                    const auto name = lower_ascii(field.name);
                    return name == "host" || name == "connection" ||
                           name == "proxy-connection" || name == "transfer-encoding" ||
                           name == "trailer" || name == "te";
                }), sent.headers.end());
        }
        if (complete_body) {
            for (auto& trailer : capture_headers(outbound_trailers))
                sent.headers.push_back(std::move(trailer));
        }
        capture->request_transmitted(*exchange_id, std::move(sent));
        last_request_capture = request_sent;
    } catch (...) {
        capture_gap = true;
        note_capture_failure(false);
    }
}

void Session::capture_received_response(const Response& origin, bool complete_body) {
    if (!capture || !exchange_id || capture_gap)
        return;
    try {
        const auto& observed = response_origin_metadata ? *response_origin_metadata : origin;
        const bool no_body = head_request || observed.result() == http::status::no_content ||
                             observed.result() == http::status::not_modified;
        auto received = capture_response(observed, response_observed, complete_body, no_body);
        if (!origin_response_headers_set) {
            origin_response_headers = std::move(received.headers);
            if (response_capture_excluded)
                origin_response_headers.clear();
            origin_response_headers_set = true;
        }
        received.headers = origin_response_headers;
        capture->response_received(*exchange_id, std::move(received));
        last_received_capture = response_observed;
    } catch (...) {
        capture_gap = true;
        note_capture_failure(false);
    }
}

void Session::capture_delivered_response(bool complete_body) {
    if (!capture || !exchange_id || capture_gap)
        return;
    try {
        const bool no_body = head_request || response->result() == http::status::no_content ||
                             response->result() == http::status::not_modified;
        auto delivered = capture_response(*response, response_sent_bytes, complete_body, no_body);
        if (complete_body) {
            for (auto& trailer : capture_headers(outbound_response_trailers))
                delivered.headers.push_back(std::move(trailer));
        }
        if (response_capture_excluded)
            delivered.headers.clear();
        capture->response_delivered(*exchange_id, std::move(delivered));
        last_delivered_capture = response_sent_bytes;
    } catch (...) {
        capture_gap = true;
        note_capture_failure(false);
    }
}

void Session::capture_delivered_error_response() {
    if (!capture || !exchange_id || capture_gap)
        return;
    try {
        mapp::LiveResponse delivered;
        delivered.status = error_response->result_int();
        if (!response_capture_excluded)
            delivered.headers = capture_headers(error_response->base());
        delivered.body = capture_body(*error_response, error_response->body().size());
        capture->response_delivered(*exchange_id, std::move(delivered));
    } catch (...) {
        capture_gap = true;
        note_capture_failure(false);
    }
}

void Session::finish_capture(mapp::LiveOutcome outcome) {
    if (transferring && outcome == mapp::LiveOutcome::incomplete)
        if (auto run = owner.lock())
            ++run->transfer_failures;
    transferring = false;
    if (!capture || !exchange_id)
        return;
    const auto admitted = *exchange_id;
    exchange_id.reset();
    if (capture_gap && outcome == mapp::LiveOutcome::complete)
        outcome = mapp::LiveOutcome::incomplete;
    const auto elapsed = std::chrono::steady_clock::now() - exchange_started;
    const auto duration_ms = std::chrono::duration<double, std::milli>(elapsed).count();
    try {
        capture->finish(admitted, outcome, duration_ms);
    } catch (...) {
        note_capture_failure(false);
    }
    capture_gap = false;
}

void Session::finish_request() {
    request = std::make_unique<Request>();
    request->base() = request_parser->get().base();
    if (!unambiguous_framing(*request) || unsafe_connection_nominations(request->base()) ||
        request->base().count(http::field::host) != 1) {
        send_error(http::status::bad_request);
        return;
    }
    if (!admit_capture())
        return;
    transferring = true;
    request->target(authorized_request->origin_target);
    if (generated_continue)
        request->base().erase(http::field::expect);
    strip_hop_by_hop(request->base());
    request->keep_alive(false); // One authorized origin connection per request.
    if (replay_permit) { start_replay_body(); return; }
    std::optional<Request::header_type> before_rule_headers;
    if (!apply_rewrite_headers(*request, rewrite.get(), RewriteTarget::request_header,
                               project_id, generation,
                               {scoped_host, scoped_port, scoped_path, scoped_method, {}, {}},
                               header_limit, &before_rule_headers)) {
        send_error(http::status::unprocessable_entity);
        return;
    }
    if (maybe_pause(ScopePhase::request,
                    {scoped_host, scoped_port, scoped_path, scoped_method, {}, {}})) {
        if (intercept_id && request_source && before_rule_headers)
            request_source->base() = std::move(*before_rule_headers);
        return;
    }
    if (start_auto_body(ScopePhase::request)) return;
    connect_origin();
}

void Session::connect_origin() {
    connect_authorized_origin(&Session::write_origin_request);
}

void Session::connect_authorized_origin(void (Session::*on_ready)()) {
    if (!remote_current()) { close(); return; }
    auto run = owner.lock();
    if (!run || !authorized_request) {
        send_error(http::status::bad_gateway);
        return;
    }
    const auto& origin = authorized_request->origin;
    ErrorCode address_error;
    const auto address = asio::ip::make_address(origin.address, address_error);
    if (address_error || !address.is_loopback() || origin.port == 0) {
        send_error(http::status::forbidden);
        return;
    }
    selected_upstream_route = select_upstream_route(
        run->upstream_config ? &*run->upstream_config : nullptr, origin,
        authorized_request->logical_host);
    const auto& route = *selected_upstream_route;
    if (!route.client_identity_id.empty() &&
        on_ready != &Session::handshake_inspected_origin) {
        run->last_upstream_error.store(UpstreamError::identity_invalid,
                                       std::memory_order_release);
        send_error(http::status::bad_gateway);
        return;
    }
    if (same_numeric_endpoint(origin, run->listener_endpoint) ||
        (route.mode != UpstreamMode::direct &&
         (same_numeric_endpoint(route.proxy, run->listener_endpoint) ||
          same_numeric_endpoint(route.proxy, origin)))) {
        run->last_upstream_error.store(UpstreamError::loop_detected,
                                       std::memory_order_release);
        send_error(static_cast<http::status>(508));
        return;
    }
    upstream = std::make_unique<tcp::socket>(socket.get_executor());
    std::weak_ptr<Session> weak = shared_from_this();
    try {
        // The connector owns separate bounded connect and handshake timers.
        // The ordinary transfer-idle deadline must not preempt either one.
        timer.cancel();
        upstream_operation = async_connect_upstream(
            *upstream, run->upstream_config ? &*run->upstream_config : nullptr, route,
            origin, run->credential_provider,
            [weak, on_ready](UpstreamError result) {
                const auto self = weak.lock();
                if (!self || self->closed)
                    return;
                if (!self->remote_current()) { self->close(); return; }
                self->upstream_operation.reset();
                if (result != UpstreamError::none) {
                    if (const auto owned = self->owner.lock())
                        owned->last_upstream_error.store(result, std::memory_order_release);
                    self->send_error(result == UpstreamError::timeout
                                         ? http::status::gateway_timeout
                                         : http::status::bad_gateway);
                    return;
                }
                self->refresh_idle_timer();
                (self.get()->*on_ready)();
            });
    } catch (...) {
        run->last_upstream_error.store(UpstreamError::connect_failed,
                                       std::memory_order_release);
        send_error(http::status::bad_gateway);
    }
}

bool Session::inspection_ca_unchanged() {
    auto run = owner.lock();
    if (!run || !run->inspection_ca)
        return false;
    try {
        if (run->inspection_ca->public_fingerprint_sha256() == run->inspection_ca_fingerprint)
            return true;
    } catch (...) {
        // A faulted or replaced local CA cannot be used for a new handshake.
    }
    run->last_tls_diagnostic.store(TlsDiagnostic::local_certificate_unavailable,
                                   std::memory_order_release);
    return false;
}

void Session::prepare_inspection() {
    auto run = owner.lock();
    if (!run || !run->origin_tls_context || !inspection_ca_unchanged()) {
        send_error(http::status::bad_gateway);
        return;
    }
    try {
        issued_leaf.emplace(run->inspection_ca->issue_server_certificate(inspection_host));
        client_tls_context = std::make_unique<ssl::context>(ssl::context::tls_server);
        auto* native = client_tls_context->native_handle();
        if (SSL_CTX_set_min_proto_version(native, TLS1_2_VERSION) != 1 ||
            SSL_CTX_set_max_early_data(native, 0) != 1 || !issued_leaf->install_into(native))
            throw std::runtime_error("Could not prepare local TLS identity");
        SSL_CTX_set_options(native, SSL_OP_NO_COMPRESSION);
        SSL_CTX_set_alpn_select_cb(native, select_inspection_alpn, nullptr);
        client_tls = std::make_shared<TlsStream>(socket, *client_tls_context);
    } catch (...) {
        run->last_tls_diagnostic.store(TlsDiagnostic::local_certificate_unavailable,
                                       std::memory_order_release);
        send_error(http::status::bad_gateway);
        return;
    }
    connect_inspected_origin();
}

void Session::connect_inspected_origin() {
    origin_tls_ready = false;
    connect_authorized_origin(&Session::handshake_inspected_origin);
}

void Session::record_origin_tls_failure() {
    if (auto run = owner.lock()) {
        const long result =
            upstream_tls ? SSL_get_verify_result(upstream_tls->native_handle()) : X509_V_OK;
        const auto diagnostic = origin_tls_diagnostic(result);
        if (result == X509_V_OK)
            run->origin_tls_handshake_failures.fetch_add(1, std::memory_order_relaxed);
        else
            run->origin_tls_verification_failures.fetch_add(1, std::memory_order_relaxed);
        run->last_tls_diagnostic.store(diagnostic, std::memory_order_release);
    }
}

void Session::handshake_inspected_origin() {
    auto run = owner.lock();
    if (!run || !run->origin_tls_context || !inspection_ca_unchanged()) {
        send_error(http::status::bad_gateway);
        return;
    }
    try {
        upstream_tls = std::make_shared<TlsStream>(*upstream, *run->origin_tls_context);
        SSL* native = upstream_tls->native_handle();
        SSL_set_verify(native, SSL_VERIFY_PEER, nullptr);
        if (SSL_set_alpn_protos(native, inspected_alpn, sizeof(inspected_alpn)) != 0)
            throw std::runtime_error("Could not offer origin ALPN");
        X509_VERIFY_PARAM_set_hostflags(SSL_get0_param(native),
                                        X509_CHECK_FLAG_NEVER_CHECK_SUBJECT);
        ErrorCode address_error;
        const auto address = asio::ip::make_address(inspection_host, address_error);
        if (!address_error && !address.is_loopback())
            throw std::runtime_error("Origin TLS numeric identity is not loopback");
        const bool name_ready =
            !address_error ? X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(native),
                                                           inspection_host.c_str()) == 1
                           : SSL_set1_host(native, inspection_host.c_str()) == 1 &&
                                 SSL_set_tlsext_host_name(native, inspection_host.c_str()) == 1;
        if (!name_ready)
            throw std::runtime_error("Could not set origin TLS identity");
        if (selected_upstream_route && !selected_upstream_route->client_identity_id.empty()) {
            std::optional<OriginClientIdentity> identity;
            try {
                if (run->credential_provider)
                    identity = run->credential_provider->origin_client_identity(
                        project_id, selected_upstream_route->client_identity_id);
            } catch (...) {
                // A credential-store failure never downgrades to anonymous TLS.
            }
            if (!identity) {
                run->last_upstream_error.store(UpstreamError::identity_unavailable,
                                               std::memory_order_release);
                send_error(http::status::bad_gateway);
                return;
            }
            if (!install_origin_client_identity(native, *identity)) {
                run->last_upstream_error.store(UpstreamError::identity_invalid,
                                               std::memory_order_release);
                send_error(http::status::bad_gateway);
                return;
            }
        }
    } catch (...) {
        record_origin_tls_failure();
        send_error(http::status::bad_gateway);
        return;
    }
    refresh_idle_timer();
    auto self = shared_from_this();
    upstream_tls->async_handshake(ssl::stream_base::client, [self](const ErrorCode& error) {
        if (self->closed)
            return;
        SSL* native = self->upstream_tls->native_handle();
        if (error || SSL_get_verify_result(native) != X509_V_OK ||
            SSL_get0_peer_certificate(native) == nullptr) {
            self->record_origin_tls_failure();
            self->send_error(http::status::bad_gateway);
            return;
        }
        const auto origin_h2 = selected_h2(native);
        if (!origin_h2) {
            self->record_origin_tls_failure();
            self->send_error(http::status::bad_gateway);
            return;
        }
        self->origin_h2 = *origin_h2;
        self->origin_tls_ready = true;
        if (self->origin_h2) {
            try {
                std::weak_ptr<Session> weak = self;
                self->h2_origin_wire = detail::H2Wire::create(
                    self->upstream_tls, false, self,
                    [weak](detail::H2Wire::Event&& event) {
                        if (auto session = weak.lock())
                            session->on_h2_origin(std::move(event));
                    });
                self->limit_headers(*self->h2_origin_wire);
                self->h2_origin_wire->start();
            } catch (...) {
                self->send_error(http::status::bad_gateway);
                return;
            }
        }
        if (self->inspection_active)
            self->write_origin_request();
        else
            self->send_inspection_established();
    });
}

void Session::send_inspection_established() {
    refresh_idle_timer();
    auto self = shared_from_this();
    asio::async_write(socket, asio::buffer(tunnel_established, sizeof(tunnel_established) - 1),
                      [self](const ErrorCode& error, std::size_t) {
                          if (self->closed)
                              return;
                          if (error) {
                              self->close();
                              return;
                          }
                          if (auto run = self->owner.lock()) {
                              self->inspection_counted = true;
                              run->active_inspections.fetch_add(1, std::memory_order_release);
                              self->handshake_inspection_client();
                          } else {
                              self->close();
                          }
                      });
}

void Session::handshake_inspection_client() {
    if (!inspection_ca_unchanged()) {
        close();
        return;
    }
    refresh_idle_timer();
    auto self = shared_from_this();
    // The HTTP header parser may have read a ClientHello. Give exactly those
    // bytes to TLS; they must never be forwarded to the origin as ciphertext.
    client_tls->async_handshake(
        ssl::stream_base::server, std::as_const(client_buffer).data(),
        [self](const ErrorCode& error, std::size_t consumed) {
            if (self->closed)
                return;
            self->client_buffer.consume(consumed);
            if (error || self->client_buffer.size() != 0) {
                if (auto run = self->owner.lock()) {
                    run->client_tls_handshake_failures.fetch_add(1, std::memory_order_relaxed);
                    run->last_tls_diagnostic.store(TlsDiagnostic::client_handshake_failed,
                                                   std::memory_order_release);
                }
                self->close();
                return;
            }
            const auto client_h2 = selected_h2(self->client_tls->native_handle());
            if (!client_h2) {
                self->close();
                return;
            }
            self->client_h2 = *client_h2;
            self->inspection_active = true;
            if (self->client_h2) {
                // The outer CONNECT probe has already verified identity and
                // ALPN. Each inner h2 stream now gets its own verified origin
                // hop, so a paused stream cannot block another's HEADERS.
                if (self->h2_origin_wire) {
                    self->h2_origin_wire->shutdown();
                    self->h2_origin_wire.reset();
                }
                ErrorCode ignored;
                if (self->upstream) {
                    self->upstream->cancel(ignored);
                    self->upstream->close(ignored);
                }
                self->upstream_tls.reset();
                self->upstream.reset();
                self->origin_tls_ready = false;
                try {
                    self->h2_connection = std::make_shared<H2ClientConnection>(self);
                    self->h2_connection->start();
                } catch (...) {
                    self->close();
                }
                return;
            }
            self->read_inspected_request();
        });
}

void Session::read_inspected_request() {
    if (closed || !remote_current() || !inspection_ca_unchanged()) {
        close();
        return;
    }
    if (!replay_permit)
        if (auto run = owner.lock()) rewrite = run->rewrite;
    trailer_names.clear();
    outbound_trailers.clear();
    generated_continue = false;
    capture_allowed = true;
    response_capture_excluded = false;
    scoped_host.clear();
    scoped_path.clear();
    scoped_method.clear();
    request_observed = 0;
    request_sent = 0;
    last_original_capture = 0;
    last_request_capture = 0;
    request_header_sent = false;
    request_parser = std::make_unique<http::request_parser<http::buffer_body>>();
    request_parser->header_limit(header_limit);
    request_parser->body_limit(max_transfer_body_bytes);
    refresh_idle_timer();
    auto self = shared_from_this();
    http::async_read_header(
        *client_tls, client_buffer, *request_parser, [self](const ErrorCode& error, std::size_t) {
            if (self->closed)
                return;
            self->check_header_error(error);
            if (error == http::error::end_of_stream || error == asio::error::eof ||
                error == ssl::error::stream_truncated)
                self->close();
            else if (error == http::error::body_limit)
                self->send_error(http::status::payload_too_large);
            else if (error)
                self->send_error(http::status::bad_request);
            else
                self->handle_inspected_header();
        });
}

void Session::handle_inspected_header() {
    if (!remote_current()) { close(); return; }
    if (replay_permit && replay_used) { send_error(http::status::forbidden); return; }
    const auto& header = request_parser->get();
    if (header.version() != 11 || header.method() == http::verb::connect ||
        !unambiguous_framing(header) || unsafe_connection_nominations(header.base())) {
        send_error(http::status::bad_request);
        return;
    }
    if (declared_content_length(header).value_or(0) > max_transfer_body_bytes) {
        send_error(http::status::payload_too_large);
        return;
    }
    const bool websocket_upgrade = header.base().count(http::field::upgrade) != 0;
    if (websocket_upgrade && !valid_websocket_upgrade(header)) {
        send_error(http::status::bad_request);
        return;
    }
    std::vector<std::string_view> credentials;
    std::string_view host;
    std::size_t host_count = 0;
    std::size_t expect_count = 0;
    bool continue_expected = false;
    for (const auto& field : header.base()) {
        if (field.name() == http::field::proxy_authorization)
            credentials.emplace_back(field.value().data(), field.value().size());
        if (field.name() == http::field::host) {
            host = std::string_view(field.value().data(), field.value().size());
            ++host_count;
        }
        if (field.name() == http::field::expect) {
            ++expect_count;
            continue_expected =
                lower_ascii(std::string_view(field.value().data(), field.value().size())) ==
                "100-continue";
        }
    }
    if (host_count != 1) {
        send_error(http::status::bad_request);
        return;
    }
    if (expect_count > 1 || (expect_count && !continue_expected)) {
        send_error(http::status::expectation_failed);
        return;
    }
    const auto target = std::string_view(header.target().data(), header.target().size());
    if (replay_permit &&
        (replay_permit->protocol != "HTTP/1.1" || websocket_upgrade ||
         std::string_view(header.method_string().data(),
                          header.method_string().size()) != replay_permit->method ||
         target != replay_permit->target || host != replay_permit->host ||
         !credentials.empty() || header.chunked() ||
         declared_content_length(header).value_or(0) != replay_permit->body_size ||
         !replay_headers_match(header.base(), *replay_permit))) {
        send_error(http::status::forbidden);
        return;
    }
    const auto inner =
        access->authorize_inspected_http(*authorized_request, credentials, target, host);
    if (!inner) {
        send_error(inner.error == AccessError::destination_denied ? http::status::forbidden
                                                                  : http::status::bad_request);
        return;
    }
    if (!apply_request_scope(inner,
                             std::string_view(header.method_string().data(),
                                              header.method_string().size()),
                             inner.origin_target, true))
        return;
    if (websocket_upgrade) {
        if (origin_h2) {
            // Extended CONNECT is not implemented. Never send an HTTP/1.1
            // Upgrade onto the verified h2 origin connection.
            send_error(http::status::not_implemented);
            return;
        }
        begin_websocket(inner);
        return;
    }
    const auto trailers = declared_trailers(header);
    if (!trailers) {
        send_error(http::status::bad_request);
        return;
    }
    trailer_names = *trailers;
    if (!trailer_names.empty())
        request_parser->merge_all_trailers(true);
    client_keep_alive = header.keep_alive();
    head_request = header.method() == http::verb::head;
    if (continue_expected && !request_parser->is_done()) {
        generated_continue = true;
        continue_response =
            std::make_unique<http::response<http::empty_body>>(static_cast<http::status>(100), 11);
        refresh_idle_timer();
        auto self = shared_from_this();
        http::async_write(*client_tls, *continue_response,
                          [self](const ErrorCode& error, std::size_t) {
                              if (self->closed)
                                  return;
                              self->continue_response.reset();
                              if (error)
                                  self->close();
                              else
                                  self->read_inspected_body();
                          });
        return;
    }
    read_inspected_body();
}

void Session::read_inspected_body() {
    finish_inspected_request();
}

void Session::finish_inspected_request() {
    request = std::make_unique<Request>();
    request->base() = request_parser->get().base();
    if (!unambiguous_framing(*request) || unsafe_connection_nominations(request->base()) ||
        request->base().count(http::field::host) != 1) {
        send_error(http::status::bad_request);
        return;
    }
    std::vector<std::string_view> credentials;
    std::string_view host;
    for (const auto& field : request->base()) {
        if (field.name() == http::field::proxy_authorization)
            credentials.emplace_back(field.value().data(), field.value().size());
        if (field.name() == http::field::host)
            host = std::string_view(field.value().data(), field.value().size());
    }
    const auto target = std::string_view(request->target().data(), request->target().size());
    if (!access->authorize_inspected_http(*authorized_request, credentials, target, host)) {
        send_error(http::status::forbidden);
        return;
    }
    if (!admit_capture())
        return;
    transferring = true;
    if (generated_continue)
        request->base().erase(http::field::expect);
    strip_hop_by_hop(request->base());
    request->keep_alive(false);
    if (replay_permit) { start_replay_body(); return; }
    std::optional<Request::header_type> before_rule_headers;
    if (!apply_rewrite_headers(*request, rewrite.get(), RewriteTarget::request_header,
                               project_id, generation,
                               {scoped_host, scoped_port, scoped_path, scoped_method, {}, {}},
                               header_limit, &before_rule_headers)) {
        send_error(http::status::unprocessable_entity);
        return;
    }
    if (maybe_pause(ScopePhase::request,
                    {scoped_host, scoped_port, scoped_path, scoped_method, {}, {}})) {
        if (intercept_id && request_source && before_rule_headers)
            request_source->base() = std::move(*before_rule_headers);
        return;
    }
    if (start_auto_body(ScopePhase::request)) return;
    if (origin_tls_ready)
        write_origin_request();
    else
        connect_inspected_origin();
}

void Session::connect_tunnel() {
    connect_authorized_origin(&Session::send_tunnel_established);
}

void Session::send_tunnel_established() {
    if (!remote_current()) { close(); return; }
    refresh_idle_timer();
    auto self = shared_from_this();
    asio::async_write(socket, asio::buffer(tunnel_established, sizeof(tunnel_established) - 1),
                      [self](const ErrorCode& error, std::size_t) {
                          if (self->closed)
                              return;
                          if (error) {
                              self->close();
                              return;
                          }
                          if (auto run = self->owner.lock()) {
                              self->tunnel_active = true;
                              run->active_tunnels.fetch_add(1, std::memory_order_release);
                              run->opaque_passthrough.fetch_add(1, std::memory_order_relaxed);
                              self->flush_tunnel_prefix();
                          } else {
                              self->close();
                          }
                      });
}

void Session::flush_tunnel_prefix() {
    if (!remote_current()) { close(); return; }
    if (client_buffer.size() == 0) {
        start_tunnel_relay();
        return;
    }
    refresh_idle_timer();
    auto self = shared_from_this();
    asio::async_write(*upstream, client_buffer.data(),
                      [self](const ErrorCode& error, std::size_t bytes) {
                          if (self->closed)
                              return;
                          if (error) {
                              self->close();
                              return;
                          }
                          self->client_buffer.consume(bytes);
                          self->start_tunnel_relay();
                      });
}

void Session::start_tunnel_relay() {
    refresh_idle_timer();
    read_tunnel_client();
    read_tunnel_upstream();
}

void Session::read_tunnel_client() {
    if (closed || client_tunnel_eof)
        return;
    if (!remote_current()) { close(); return; }
    auto self = shared_from_this();
    socket.async_read_some(
        asio::buffer(client_tunnel_bytes), [self](const ErrorCode& error, std::size_t bytes) {
            if (self->closed)
                return;
            if (error && error != asio::error::eof) {
                self->close();
                return;
            }
            if (bytes == 0) {
                self->finish_tunnel_leg(true);
                return;
            }
            if (!self->remote_current()) { self->close(); return; }
            self->refresh_idle_timer();
            asio::async_write(
                *self->upstream, asio::buffer(self->client_tunnel_bytes.data(), bytes),
                [self, at_eof = static_cast<bool>(error)](const ErrorCode& written, std::size_t) {
                    if (self->closed)
                        return;
                    if (written) {
                        self->close();
                        return;
                    }
                    self->refresh_idle_timer();
                    if (at_eof)
                        self->finish_tunnel_leg(true);
                    else
                        self->read_tunnel_client();
                });
        });
}

void Session::read_tunnel_upstream() {
    if (closed || upstream_tunnel_eof)
        return;
    auto self = shared_from_this();
    upstream->async_read_some(
        asio::buffer(upstream_tunnel_bytes), [self](const ErrorCode& error, std::size_t bytes) {
            if (self->closed)
                return;
            if (error && error != asio::error::eof) {
                self->close();
                return;
            }
            if (bytes == 0) {
                self->finish_tunnel_leg(false);
                return;
            }
            self->refresh_idle_timer();
            asio::async_write(
                self->socket, asio::buffer(self->upstream_tunnel_bytes.data(), bytes),
                [self, at_eof = static_cast<bool>(error)](const ErrorCode& written, std::size_t) {
                    if (self->closed)
                        return;
                    if (written) {
                        self->close();
                        return;
                    }
                    self->refresh_idle_timer();
                    if (at_eof)
                        self->finish_tunnel_leg(false);
                    else
                        self->read_tunnel_upstream();
                });
        });
}

void Session::finish_tunnel_leg(bool client_leg) {
    ErrorCode ignored;
    if (client_leg) {
        client_tunnel_eof = true;
        upstream->shutdown(tcp::socket::shutdown_send, ignored);
    } else {
        upstream_tunnel_eof = true;
        socket.shutdown(tcp::socket::shutdown_send, ignored);
    }
    if (client_tunnel_eof && upstream_tunnel_eof)
        close();
}

void Session::write_origin_request() {
    if (!remote_current()) { close(); return; }
    // The origin's ALPN is authoritative. A later keep-alive request or
    // resumed interception must never serialize HTTP/1.1 onto an h2 socket.
    if (origin_h2) {
        write_h2_origin_request();
        return;
    }
    refresh_idle_timer();
    auto self = shared_from_this();
    request_serializer = std::make_unique<http::request_serializer<http::dynamic_body>>(*request);
    with_upstream_stream([&](auto& stream) {
        http::async_write_header(
            stream, *request_serializer, [self](const ErrorCode& header_error, std::size_t) {
                if (self->closed)
                    return;
                self->request_serializer.reset();
                if (header_error) {
                    self->send_error(http::status::bad_gateway);
                    return;
                }
                self->request_header_sent = true;
                if (self->trailer_names.empty())
                    self->capture_transmitted_request(false);
                if (self->body_ready)
                    self->write_prepared_request_body();
                else
                    self->stream_request_body();
            });
    });
}

void Session::write_h2_origin_request() {
    if (closed || !h2_origin_wire || !request || !authorized_request ||
        !remote_current() || !inspection_ca_unchanged()) {
        send_error(http::status::bad_gateway);
        return;
    }
    detail::H2Wire::Headers headers;
    try {
        const auto method = std::string(request->method_string().data(),
                                        request->method_string().size());
        const auto target = std::string(request->target().data(), request->target().size());
        const auto authority = request->base()[http::field::host];
        headers.emplace_back(":method", method);
        headers.emplace_back(":scheme", "https");
        headers.emplace_back(":authority", std::string(authority.data(), authority.size()));
        headers.emplace_back(":path", target);
        for (const auto& field : request->base()) {
            const auto name = lower_ascii(std::string_view(field.name_string().data(),
                                                            field.name_string().size()));
            if (name == "host" || name == "transfer-encoding" || name == "trailer" ||
                name == "connection" || name == "proxy-connection" || name == "te")
                continue;
            headers.emplace_back(name, std::string(field.value().data(), field.value().size()));
        }
        auto run = owner.lock();
        if (!run || origin_stream_counted || !run->admit_stream()) {
            transferring = false;
            send_error(http::status::service_unavailable);
            return;
        }
        origin_stream_counted = true;
        h2_origin_stream_id = h2_origin_wire->request(headers);
        if (h2_origin_stream_id <= 0 ||
            (exchange_id && h2_origin_stream_id != 1)) {
            send_error(http::status::bad_gateway);
            return;
        }
        // LiveCapture::start already committed MXL3 with this dedicated
        // origin session's stream 1. request() has not submitted HEADERS;
        // flush() is the first possible origin application write.
        h2_origin_wire->flush();
        request_header_sent = true;
        if (body_ready)
            feed_h2_prepared_body();
        else
            stream_request_body();
    } catch (...) {
        send_error(http::status::bad_gateway);
    }
}

void Session::feed_h2_prepared_body() {
    if (!remote_current()) { close(); return; }
    if (closed || !h2_origin_wire)
        return;
    if (h2_prepared_offset == staged_body.size()) {
        if (!h2_request_finished) {
            h2_request_finished = true;
            if (!h2_origin_wire->finish_body(h2_origin_stream_id)) {
                close();
                return;
            }
            capture_original_request(true);
            request_parser.reset();
            request_header_sent = false;
        }
        return;
    }
    const auto amount = (std::min)(transfer_chunk_bytes,
                                    staged_body.size() - h2_prepared_offset);
    std::string chunk(staged_body.data() + h2_prepared_offset, amount);
    h2_prepared_offset += amount;
    if (!h2_origin_wire->queue_data(h2_origin_stream_id, std::move(chunk)))
        close();
}

void Session::forward_h2_request_chunk(std::size_t size, ErrorCode terminal_error) {
    h2_request_terminal_error = terminal_error;
    if (closed || !remote_current() || !h2_origin_wire || size > transfer_chunk_bytes ||
        !h2_origin_wire->queue_data(h2_origin_stream_id,
                                    std::string(request_bytes.data(), size))) {
        close();
        return;
    }
}

void Session::finish_h2_request_stream() {
    if (!remote_current()) { close(); return; }
    const auto& parsed = request_parser->get();
    detail::H2Wire::Headers trailers;
    for (const auto& name : trailer_names) {
        bool found = false;
        for (const auto& field : parsed.base()) {
            if (lower_ascii(std::string_view(field.name_string().data(),
                                             field.name_string().size())) == name) {
                outbound_trailers.insert(field.name_string(), field.value());
                trailers.emplace_back(name,
                                      std::string(field.value().data(), field.value().size()));
                found = true;
            }
        }
        if (!found) {
            close();
            return;
        }
    }
    h2_request_finished = true;
    if (!h2_origin_wire || !h2_origin_wire->finish_body(h2_origin_stream_id,
                                                         std::move(trailers))) {
        close();
        return;
    }
    capture_original_request(true);
    request_parser.reset();
    request_header_sent = false;
}

void Session::on_h2_origin(detail::H2Wire::Event event) {
    if (closed)
        return;
    if (event.kind == detail::H2Wire::EventKind::failure ||
        event.kind == detail::H2Wire::EventKind::reset ||
        (event.kind == detail::H2Wire::EventKind::goaway &&
         event.last_stream_id < h2_origin_stream_id) ||
        (event.kind == detail::H2Wire::EventKind::closed &&
         event.error_code != NGHTTP2_NO_ERROR && !h2_response_ended)) {
        if (response_header_sent || h2_response_writing ||
            (inspection_counted && !inspection_active))
            close();
        else
            send_error(http::status::bad_gateway);
        return;
    }
    if (event.stream_id != h2_origin_stream_id || h2_origin_stream_id == 0)
        return;
    if (event.kind == detail::H2Wire::EventKind::drained) {
        if (body_ready) {
            feed_h2_prepared_body();
        } else if (request_parser && !h2_request_finished) {
            if (h2_request_terminal_error)
                close();
            else
                stream_request_body();
        }
        return;
    }
    if (event.kind == detail::H2Wire::EventKind::written) {
        if (event.frame_type == NGHTTP2_DATA)
            request_sent += event.bytes;
        if (event.frame_type == NGHTTP2_HEADERS)
            h2_request_end_on_headers =
                (event.frame_flags & NGHTTP2_FLAG_END_STREAM) != 0;
        if ((event.frame_type == NGHTTP2_HEADERS ||
             event.frame_type == NGHTTP2_CONTINUATION) &&
            (event.frame_flags & NGHTTP2_FLAG_END_HEADERS)) {
            if (h2_request_end_on_headers)
                h2_request_wire_finished = true;
            capture_transmitted_request(h2_request_wire_finished);
        } else if (event.frame_type == NGHTTP2_DATA &&
                   (event.frame_flags & NGHTTP2_FLAG_END_STREAM)) {
            h2_request_wire_finished = true;
            capture_transmitted_request(true);
        } else if (request_sent - last_request_capture >= 256 * 1024) {
            capture_transmitted_request(false);
        }
        return;
    }
    if (event.kind == detail::H2Wire::EventKind::headers) {
        if (!response) {
            if (event.header_category != NGHTTP2_HCAT_RESPONSE &&
                !(h2_interim_count && event.header_category == NGHTTP2_HCAT_HEADERS)) {
                send_error(http::status::bad_gateway);
                return;
            }
            unsigned status = 0;
            std::size_t statuses = 0;
            auto received = std::make_unique<Response>();
            received->version(11);
            for (const auto& [name, value] : event.headers) {
                if (name == ":status") {
                    ++statuses;
                    const auto parsed = std::from_chars(value.data(), value.data() + value.size(),
                                                        status);
                    if (parsed.ec != std::errc{} ||
                        parsed.ptr != value.data() + value.size())
                        statuses = 2;
                } else if (!name.empty() && name.front() != ':') {
                    received->insert(name, value);
                } else {
                    statuses = 2;
                }
            }
            if (statuses == 1 && status >= 100 && status < 200 && status != 101 &&
                !event.end_stream && h2_interim_count < 8 &&
                unambiguous_framing(*received) &&
                !unsafe_connection_nominations(received->base()) &&
                declared_content_length(*received).value_or(0) == 0) {
                ++h2_interim_count;
                return;
            }
            if (statuses != 1 || status < 200 || status > 599 || status == 101 ||
                !unambiguous_framing(*received) ||
                unsafe_connection_nominations(received->base()) ||
                declared_content_length(*received).value_or(0) > max_transfer_body_bytes ||
                (event.end_stream && !head_request && status != 204 && status != 205 &&
                 status != 304 && declared_content_length(*received).value_or(0) != 0)) {
                send_error(http::status::bad_gateway);
                return;
            }
            received->result(static_cast<http::status>(status));
            response_origin_metadata = std::move(received);
            response = std::make_unique<Response>();
            response->base() = response_origin_metadata->base();
            response->result(static_cast<http::status>(status));
            response->version(11);
            if (scope && capture_allowed) {
                const auto decision = scope->evaluate(
                    ScopeKind::capture, ScopePhase::response, project_id, generation,
                    response_scope_input(*response));
                if (!decision.include) {
                    response_capture_excluded = true;
                    if (auto run = owner.lock())
                        run->response_capture_excluded.fetch_add(1, std::memory_order_relaxed);
                    if (capture && exchange_id && !capture_gap) {
                        try { capture->mark_response_capture_excluded(*exchange_id); }
                        catch (...) { capture_gap = true; note_capture_failure(false); }
                    }
                }
            }
            capture_received_response(*response, event.end_stream);
            const bool no_body = head_request || status == 204 || status == 205 || status == 304;
            if (!no_body) {
                response->erase(http::field::content_length);
                response->chunked(true);
            }
            response->keep_alive(client_keep_alive);
            std::optional<Response::header_type> before_rule_headers;
            if (!apply_rewrite_headers(*response, rewrite.get(),
                                       RewriteTarget::response_header,
                                       project_id, generation,
                                       response_scope_input(*response), header_limit,
                                       &before_rule_headers)) {
                send_error(http::status::bad_gateway);
                return;
            }
            if (maybe_pause(ScopePhase::response, response_scope_input(*response))) {
                if (intercept_id && response_source && before_rule_headers)
                    response_source->base() = std::move(*before_rule_headers);
                if (event.end_stream)
                    h2_response_ended = true;
                return;
            }
            if (start_auto_body(ScopePhase::response)) return;
            write_h2_response_header();
        } else {
            if (event.header_category != NGHTTP2_HCAT_HEADERS ||
                !event.end_stream || h2_response_ended) {
                close();
                return;
            }
            if (response_origin_metadata && !head_request &&
                response_origin_metadata->result() != http::status::no_content &&
                response_origin_metadata->result() != http::status::reset_content &&
                response_origin_metadata->result() != http::status::not_modified &&
                declared_content_length(*response_origin_metadata) &&
                response_observed !=
                    *declared_content_length(*response_origin_metadata)) {
                close();
                return;
            }
            for (const auto& [name, value] : event.headers) {
                if (name.empty() || name.front() == ':' ||
                    !editable_header_name(name) || !editable_header_value(value)) {
                    close();
                    return;
                }
                outbound_response_trailers.insert(name, value);
            }
        }
        if (event.end_stream)
            h2_response_ended = true;
        if (h2_response_ended) {
            if (body_preparing && intercept_phase == ScopePhase::response)
                read_prepared_body();
            else
                write_h2_response_chunk();
        }
        return;
    }
    if (event.kind == detail::H2Wire::EventKind::data) {
        if (!response || head_request || response->result() == http::status::no_content ||
            response->result() == http::status::reset_content ||
            response->result() == http::status::not_modified || h2_response_ended ||
            (!(body_preparing && intercept_phase == ScopePhase::response) &&
             event.data.size() > 65535 - h2_response_queued) ||
            response_observed + event.data.size() > max_transfer_body_bytes ||
            (response_origin_metadata &&
             declared_content_length(*response_origin_metadata) &&
             response_observed + event.data.size() >
                 *declared_content_length(*response_origin_metadata))) {
            close();
            return;
        }
        response_observed += event.data.size();
        if (body_preparing && intercept_phase == ScopePhase::response) {
            if (event.data.size() > body_limit - source_body.size()) {
                pause_failure_outcome = mapp::LiveOutcome::incomplete;
                close();
                return;
            }
            const auto size = event.data.size();
            source_body.append(event.data);
            if (!h2_origin_wire ||
                !h2_origin_wire->consume_stream(h2_origin_stream_id, size)) {
                pause_failure_outcome = mapp::LiveOutcome::incomplete;
                close();
                return;
            }
            if (response_observed >= last_received_capture &&
                response_observed - last_received_capture >= 256 * 1024)
                capture_received_response(*response, false);
            return;
        }
        h2_response_queued += event.data.size();
        h2_response_chunks.push_back(std::move(event.data));
        if (response_observed - last_received_capture >= 256 * 1024)
            capture_received_response(*response, false);
        write_h2_response_chunk();
        return;
    }
    if (event.kind == detail::H2Wire::EventKind::end) {
        if (response_origin_metadata && !head_request &&
            response_origin_metadata->result() != http::status::no_content &&
            response_origin_metadata->result() != http::status::reset_content &&
            response_origin_metadata->result() != http::status::not_modified &&
            declared_content_length(*response_origin_metadata) &&
            response_observed !=
                *declared_content_length(*response_origin_metadata)) {
            close();
            return;
        }
        h2_response_ended = true;
        if (response)
            capture_received_response(*response, true);
        if (body_preparing && intercept_phase == ScopePhase::response)
            read_prepared_body();
        else
            write_h2_response_chunk();
    }
}

void Session::write_h2_response_header() {
    if (closed || !response || response_header_sent || h2_response_writing)
        return;
    response_serializer =
        std::make_unique<http::response_serializer<http::dynamic_body>>(*response);
    response_serializer->split(true);
    h2_response_writing = true;
    refresh_idle_timer();
    auto self = shared_from_this();
    http::async_write_header(*client_tls, *response_serializer,
        [self](const ErrorCode& error, std::size_t) {
            if (self->closed)
                return;
            self->response_serializer.reset();
            self->h2_response_writing = false;
            if (error) {
                self->close();
                return;
            }
            self->response_header_sent = true;
            if (auto run = self->owner.lock())
                run->response_header_writes_completed.fetch_add(1,
                                                                 std::memory_order_relaxed);
            self->write_h2_response_chunk();
        });
}

void Session::write_h2_response_chunk() {
    if (closed || !response_header_sent || h2_response_writing)
        return;
    const bool prepared = body_ready && intercept_phase == ScopePhase::response;
    if ((prepared && h2_prepared_response_offset < staged_body.size()) ||
        (!prepared && !h2_response_chunks.empty())) {
        if (prepared) {
            const auto size = (std::min)(static_cast<std::size_t>(transfer_chunk_bytes),
                staged_body.size() - h2_prepared_response_offset);
            h2_active_response_chunk = staged_body.substr(h2_prepared_response_offset, size);
        } else {
            h2_active_response_chunk = std::move(h2_response_chunks.front());
            h2_response_chunks.pop_front();
        }
        h2_response_writing = true;
        const auto size = h2_active_response_chunk.size();
        refresh_idle_timer();
        auto self = shared_from_this();
        const auto complete = [self, size, prepared](const ErrorCode& error, std::size_t) {
            if (self->closed)
                return;
            self->h2_response_writing = false;
            self->h2_active_response_chunk.clear();
            if (error || (!prepared && size > self->h2_response_queued)) {
                self->close();
                return;
            }
            if (prepared)
                self->h2_prepared_response_offset += size;
            else
                self->h2_response_queued -= size;
            self->response_sent_bytes += size;
            if (!prepared && (!self->h2_origin_wire ||
                !self->h2_origin_wire->consume_stream(self->h2_origin_stream_id, size))) {
                self->close();
                return;
            }
            if (self->response_sent_bytes - self->last_delivered_capture >= 256 * 1024)
                self->capture_delivered_response(false);
            self->write_h2_response_chunk();
        };
        if (response->chunked())
            asio::async_write(*client_tls,
                              http::make_chunk(asio::buffer(h2_active_response_chunk)),
                              complete);
        else
            asio::async_write(*client_tls, asio::buffer(h2_active_response_chunk), complete);
        return;
    }
    if (!h2_response_ended)
        return;
    capture_received_response(*response, true);
    if (!response->chunked()) {
        response_sent(false);
        return;
    }
    h2_response_writing = true;
    refresh_idle_timer();
    auto self = shared_from_this();
    asio::async_write(*client_tls, http::make_chunk_last(outbound_response_trailers),
        [self](const ErrorCode& error, std::size_t) {
            if (self->closed)
                return;
            self->h2_response_writing = false;
            if (error)
                self->close();
            else
                self->response_sent(false);
        });
}

void Session::write_prepared_request_body() {
    if (!remote_current()) { close(); return; }
    auto self = shared_from_this();
    const auto complete = [self](const ErrorCode& error, std::size_t transferred) {
        if (self->closed)
            return;
        self->request_sent = (std::min)(transferred, self->staged_body.size());
        if (error || self->request_sent != self->staged_body.size()) {
            self->close();
            return;
        }
        self->capture_original_request(true);
        self->capture_transmitted_request();
        self->request_parser.reset();
        self->request_header_sent = false;
        self->read_response();
    };
    if (staged_body.empty()) {
        complete({}, 0);
        return;
    }
    refresh_idle_timer();
    with_upstream_stream([&](auto& stream) {
        asio::async_write(stream, asio::buffer(staged_body), complete);
    });
}

void Session::stream_request_body() {
    if (request_parser->is_done()) {
        finish_request_stream();
        return;
    }
    auto& body = request_parser->get().body();
    body.data = request_bytes.data();
    body.size = request_bytes.size();
    refresh_idle_timer();
    auto self = shared_from_this();
    with_client_stream([&](auto& stream) {
        http::async_read_some(stream, client_buffer, *request_parser,
                              [self](const ErrorCode& error, std::size_t) {
                                  if (self->closed)
                                      return;
                                  if (!self->remote_current()) { self->close(); return; }
                                  const auto size = self->request_bytes.size() -
                                                    self->request_parser->get().body().size;
                                  self->request_observed += size;
                                  if (size && (self->last_original_capture == 0 ||
                                               self->request_observed - self->last_original_capture >=
                                                   256 * 1024))
                                      self->capture_original_request(false);
                                  if (size != 0)
                                      (self->origin_h2
                                           ? self->forward_h2_request_chunk(
                                                 size, error == http::error::need_buffer
                                                           ? ErrorCode{} : error)
                                           : self->forward_request_chunk(
                                                 size, error == http::error::need_buffer
                                                           ? ErrorCode{} : error));
                                  else if (error && error != http::error::need_buffer)
                                      self->close();
                                  else if (self->request_parser->is_done())
                                      self->finish_request_stream();
                                  else
                                      self->stream_request_body();
                              });
    });
}

void Session::forward_request_chunk(std::size_t size, ErrorCode terminal_error) {
    if (!remote_current()) { close(); return; }
    refresh_idle_timer();
    auto self = shared_from_this();
    const auto complete = [self, size, terminal_error](const ErrorCode& error, std::size_t) {
        if (self->closed)
            return;
        if (error) {
            self->close();
            return;
        }
        self->request_sent += size;
        if (self->trailer_names.empty() &&
            (self->last_request_capture == 0 ||
             self->request_sent - self->last_request_capture >= 256 * 1024))
            self->capture_transmitted_request(false);
        if (terminal_error)
            self->close();
        else
            self->stream_request_body();
    };
    with_upstream_stream([&](auto& stream) {
        if (request->chunked())
            asio::async_write(stream, http::make_chunk(asio::buffer(request_bytes.data(), size)),
                              complete);
        else
            asio::async_write(stream, asio::buffer(request_bytes.data(), size), complete);
    });
}

void Session::finish_request_stream() {
    if (!remote_current()) { close(); return; }
    if (origin_h2) {
        finish_h2_request_stream();
        return;
    }
    const auto& parsed = request_parser->get();
    for (const auto& name : trailer_names) {
        bool found = false;
        for (const auto& field : parsed.base()) {
            if (lower_ascii(std::string_view(field.name_string().data(),
                                             field.name_string().size())) == name) {
                outbound_trailers.insert(field.name_string(), field.value());
                found = true;
            }
        }
        if (!found) {
            close();
            return;
        }
    }
    const auto complete = [self = shared_from_this()](const ErrorCode& error, std::size_t) {
        if (self->closed)
            return;
        if (error) {
            self->close();
            return;
        }
        self->capture_original_request(true);
        self->capture_transmitted_request();
        self->request_parser.reset();
        self->request_header_sent = false;
        self->read_response();
    };
    if (!request->chunked()) {
        complete({}, 0);
        return;
    }
    refresh_idle_timer();
    with_upstream_stream([&](auto& stream) {
        asio::async_write(stream, http::make_chunk_last(outbound_trailers), complete);
    });
}

void Session::read_response() {
    if (closed)
        return;
    body_preparing = false;
    body_ready = false;
    auto_body_required = false;
    auto_body_staged = false;
    source_body.clear();
    staged_body.clear();
    h2_prepared_response_offset = 0;
    response_source.reset();
    response_origin_metadata.reset();
    response_trailer_names.clear();
    outbound_response_trailers.clear();
    origin_response_headers.clear();
    origin_response_headers_set = false;
    response_observed = 0;
    response_sent_bytes = 0;
    last_received_capture = 0;
    last_delivered_capture = 0;
    response_header_sent = false;
    response_parser = std::make_unique<http::response_parser<http::buffer_body>>();
    response_parser->header_limit(header_limit);
    response_parser->body_limit(max_transfer_body_bytes);
    if (head_request)
        response_parser->skip(true);
    refresh_idle_timer();
    auto self = shared_from_this();
    with_upstream_stream([&](auto& stream) {
        http::async_read_header(stream, upstream_buffer, *response_parser,
                                [self](const ErrorCode& error, std::size_t) {
                                    if (self->closed)
                                        return;
                                    self->check_header_error(error);
                                    if (error)
                                        self->send_error(http::status::bad_gateway);
                                    else
                                        self->handle_response_header();
                                });
    });
}

void Session::handle_response_header() {
    const auto& header = response_parser->get();
    if (!unambiguous_framing(header) || unsafe_connection_nominations(header.base()) ||
        (!head_request && header.result() != http::status::not_modified &&
         header.result() != http::status::no_content &&
         declared_content_length(header).value_or(0) > max_transfer_body_bytes) ||
        (header.result_int() >= 100 && header.result_int() < 200 &&
         (header.chunked() || header.has_content_length())) ||
        (header.result() == http::status::no_content &&
         (header.chunked() || header.has_content_length())) ||
        header.result() == http::status::switching_protocols) {
        send_error(http::status::bad_gateway);
        return;
    }
    const auto trailers = declared_trailers(header);
    if (!trailers) {
        send_error(http::status::bad_gateway);
        return;
    }
    response = std::make_unique<Response>();
    response->base() = header.base();
    response_origin_metadata = std::make_unique<Response>();
    response_origin_metadata->base() = response->base();
    if (scope && header.result_int() >= 200 && capture_allowed) {
        const auto decision = scope->evaluate(ScopeKind::capture, ScopePhase::response,
                                               project_id, generation,
                                               response_scope_input(*response));
        if (!decision.include) {
            response_capture_excluded = true;
            if (auto run = owner.lock())
                run->response_capture_excluded.fetch_add(1, std::memory_order_relaxed);
            if (capture && exchange_id && !capture_gap) {
                try {
                    capture->mark_response_capture_excluded(*exchange_id);
                } catch (...) {
                    capture_gap = true;
                    note_capture_failure(false);
                }
            }
        }
    }
    if (header.result_int() >= 200)
        capture_received_response(*response, false);
    // A HEAD response advertises the representation's framing but has no
    // payload or actual trailer section on this connection.
    if (!head_request && header.result() != http::status::not_modified &&
        header.result() != http::status::no_content && header.result_int() >= 200)
        response_trailer_names = *trailers;
    if (!response_trailer_names.empty())
        response_parser->merge_all_trailers(true);
    if (header.result_int() >= 200) {
        const auto intercept_input = response_scope_input(*response);
        // The queued staged view and the later write use this same normalized
        // message. A parsed origin header is never presented as original bytes.
        if (response->need_eof() && !response->chunked() && !response->has_content_length())
            client_keep_alive = false;
        strip_hop_by_hop(response->base());
        response->keep_alive(client_keep_alive);
        std::optional<Response::header_type> before_rule_headers;
        if (!apply_rewrite_headers(*response, rewrite.get(), RewriteTarget::response_header,
                                   project_id, generation, intercept_input, header_limit,
                                   &before_rule_headers)) {
            send_error(http::status::bad_gateway);
            return;
        }
        if (maybe_pause(ScopePhase::response, intercept_input)) {
            if (intercept_id && response_source && before_rule_headers)
                response_source->base() = std::move(*before_rule_headers);
            return;
        }
        if (start_auto_body(ScopePhase::response)) return;
    }
    write_response(header.result_int() < 200);
}

void Session::write_response(bool interim) {
    if (interim && response->result_int() == 100 && generated_continue) {
        response.reset();
        response_parser.reset();
        read_response();
        return;
    }
    if (interim) {
        strip_hop_by_hop(response->base());
        response->keep_alive(true);
    }
    refresh_idle_timer();
    auto self = shared_from_this();
    response_serializer =
        std::make_unique<http::response_serializer<http::dynamic_body>>(*response);
    if (auto run = owner.lock())
        run->response_header_writes_started.fetch_add(1, std::memory_order_relaxed);
    with_client_stream([&](auto& stream) {
        http::async_write_header(
            stream, *response_serializer,
            [self, interim](const ErrorCode& header_error, std::size_t) {
                if (self->closed)
                    return;
                self->response_serializer.reset();
                if (auto run = self->owner.lock()) {
                    auto& count = header_error ? run->response_header_writes_failed
                                               : run->response_header_writes_completed;
                    count.fetch_add(1, std::memory_order_relaxed);
                }
                if (header_error) {
                    self->close();
                    return;
                }
                self->response_header_sent = !interim;
                if (interim) {
                    self->response_sent(true);
                    return;
                }
                if (self->body_ready)
                    self->write_prepared_response_body();
                else
                    self->stream_response_body();
            });
    });
}

void Session::write_prepared_response_body() {
    auto self = shared_from_this();
    const auto complete = [self](const ErrorCode& error, std::size_t transferred) {
        if (self->closed)
            return;
        self->response_sent_bytes = (std::min)(transferred, self->staged_body.size());
        if (error || self->response_sent_bytes != self->staged_body.size()) {
            self->close();
            return;
        }
        self->capture_received_response(*self->response, true);
        self->response_parser.reset();
        self->response_sent(false);
    };
    if (staged_body.empty()) {
        complete({}, 0);
        return;
    }
    refresh_idle_timer();
    with_client_stream([&](auto& stream) {
        asio::async_write(stream, asio::buffer(staged_body), complete);
    });
}

void Session::stream_response_body() {
    if (response_parser->is_done()) {
        finish_response_stream();
        return;
    }
    auto& body = response_parser->get().body();
    body.data = response_bytes.data();
    body.size = response_bytes.size();
    refresh_idle_timer();
    auto self = shared_from_this();
    with_upstream_stream([&](auto& stream) {
        http::async_read_some(stream, upstream_buffer, *response_parser,
                              [self](const ErrorCode& error, std::size_t) {
                                  if (self->closed)
                                      return;
                                  const auto size = self->response_bytes.size() -
                                                    self->response_parser->get().body().size;
                                  self->response_observed += size;
                                  if (size && (self->last_received_capture == 0 ||
                                               self->response_observed - self->last_received_capture >=
                                                   256 * 1024))
                                      self->capture_received_response(*self->response, false);
                                  if (size != 0)
                                      self->forward_response_chunk(
                                          size, error == http::error::need_buffer ? ErrorCode{} :
                                                error);
                                  else if (error && error != http::error::need_buffer)
                                      self->close();
                                  else if (self->response_parser->is_done())
                                      self->finish_response_stream();
                                  else
                                      self->stream_response_body();
                              });
    });
}

void Session::forward_response_chunk(std::size_t size, ErrorCode terminal_error) {
    refresh_idle_timer();
    auto self = shared_from_this();
    const auto complete = [self, size, terminal_error](const ErrorCode& error, std::size_t) {
        if (self->closed)
            return;
        if (error) {
            self->close();
            return;
        }
        self->response_sent_bytes += size;
        if (self->response_trailer_names.empty() &&
            (self->last_delivered_capture == 0 ||
             self->response_sent_bytes - self->last_delivered_capture >= 256 * 1024))
            self->capture_delivered_response(false);
        if (terminal_error)
            self->close();
        else
            self->stream_response_body();
    };
    with_client_stream([&](auto& stream) {
        if (response->chunked())
            asio::async_write(stream,
                              http::make_chunk(asio::buffer(response_bytes.data(), size)),
                              complete);
        else
            asio::async_write(stream, asio::buffer(response_bytes.data(), size), complete);
    });
}

void Session::finish_response_stream() {
    const auto& parsed = response_parser->get();
    for (const auto& name : response_trailer_names) {
        bool found = false;
        for (const auto& field : parsed.base()) {
            if (lower_ascii(std::string_view(field.name_string().data(),
                                             field.name_string().size())) == name) {
                outbound_response_trailers.insert(field.name_string(), field.value());
                found = true;
            }
        }
        if (!found) {
            close();
            return;
        }
    }
    response_parser.reset();
    capture_received_response(*response, true);
    const auto complete = [self = shared_from_this()](const ErrorCode& error, std::size_t) {
        if (self->closed)
            return;
        if (error)
            self->close();
        else
            self->response_sent(false);
    };
    if (!response->chunked() || head_request || response->result() == http::status::no_content ||
        response->result() == http::status::not_modified) {
        complete({}, 0);
        return;
    }
    refresh_idle_timer();
    with_client_stream([&](auto& stream) {
        asio::async_write(stream, http::make_chunk_last(outbound_response_trailers), complete);
    });
}

void Session::response_sent(bool interim) {
    const bool early_h2_response = !interim && origin_h2 && !h2_request_wire_finished;
    if (!interim) {
        response_header_sent = false;
        capture_delivered_response();
        if (early_h2_response && request_parser && request)
            capture_original_request(request_parser->is_done());
        finish_capture(early_h2_response ? mapp::LiveOutcome::incomplete
                                         : mapp::LiveOutcome::complete);
    }
    response.reset();
    if (interim) {
        read_response();
        return;
    }
    ErrorCode ignored;
    release_origin_stream();
    if (h2_origin_wire) {
        h2_origin_wire->shutdown();
        h2_origin_wire.reset();
    }
    if (upstream_tls)
        upstream_tls.reset();
    upstream->shutdown(tcp::socket::shutdown_both, ignored);
    upstream->close(ignored);
    upstream.reset();
    selected_upstream_route.reset();
    origin_tls_ready = false;
    origin_h2 = false;
    h2_origin_stream_id = 0;
    h2_response_chunks.clear();
    h2_active_response_chunk.clear();
    h2_response_queued = 0;
    h2_response_ended = false;
    h2_response_writing = false;
    h2_request_finished = false;
    h2_request_wire_finished = false;
    h2_request_end_on_headers = false;
    h2_prepared_offset = 0;
    h2_request_terminal_error.clear();
    // Read-ahead from this origin must not be interpreted as the next
    // authorized request's response, which uses a fresh origin connection.
    upstream_buffer.consume(upstream_buffer.size());
    body_preparing = false;
    body_ready = false;
    auto_rewrite_body = false;
    source_body.clear();
    staged_body.clear();
    request_source.reset();
    response_source.reset();
    request_original_metadata.reset();
    response_origin_metadata.reset();
    request.reset();
    if (early_h2_response) {
        close();
        return;
    }
    auto run = owner.lock();
    if (client_keep_alive && run && run->accepting) {
        if (inspection_active)
            read_inspected_request();
        else
            read_request();
    } else if (inspection_active) {
        refresh_idle_timer();
        auto self = shared_from_this();
        client_tls->async_shutdown([self](const ErrorCode&) { self->close(); });
    } else {
        close();
    }
}

void Session::send_error(http::status status) {
    if (closed)
        return;
    if (client_h2 || response_header_sent || h2_response_writing) {
        close();
        return;
    }
    error_response = std::make_unique<http::response<http::string_body>>(status, 11);
    error_response->set(http::field::content_type, "text/plain; charset=utf-8");
    if (status == http::status::proxy_authentication_required)
        error_response->set(http::field::proxy_authenticate, "Basic realm=\"MAPP local proxy\"");
    error_response->body() = "MAPP proxy request rejected\n";
    error_response->keep_alive(false);
    error_response->prepare_payload();
    refresh_idle_timer();
    auto self = shared_from_this();
    with_client_stream([&](auto& stream) {
        http::async_write(stream, *error_response, [self](const ErrorCode& error, std::size_t) {
            if (self->closed)
                return;
            // A proxy-generated status is delivered metadata
            // only; it is never an origin response.
            if (!error)
                self->capture_delivered_error_response();
            self->finish_capture(mapp::LiveOutcome::incomplete);
            self->close();
        });
    });
}

void Session::close() {
    if (closed)
        return;
    if (ws_bridge && !ws_bridge->closed) {
        ws_bridge->finish(mapp::LiveOutcome::cancelled);
        return;
    }
    closed = true;
    if (h2_connection) {
        h2_connection->shutdown();
        h2_connection.reset();
    }
    release_origin_stream();
    if (h2_origin_wire) {
        h2_origin_wire->shutdown();
        h2_origin_wire.reset();
    }
    if (upstream_operation) {
        upstream_operation->cancel();
        upstream_operation.reset();
    }
    selected_upstream_route.reset();
    const bool was_paused = intercept_id.has_value();
    if (intercept_id) {
        if (auto run = owner.lock())
            run->forget_intercept(*intercept_id);
        intercept_id.reset();
    }
    if (request_parser && request)
        capture_original_request(request_parser->is_done());
    if (request_header_sent && request_parser && request)
        capture_transmitted_request(false);
    if (response_header_sent && response) {
        if (response_parser)
            capture_received_response(*response, body_ready && response_parser->is_done());
        capture_delivered_response(false);
    }
    finish_capture(pause_failure_outcome.value_or(
        was_paused ? mapp::LiveOutcome::cancelled : mapp::LiveOutcome::incomplete));
    if (tunnel_active) {
        tunnel_active = false;
        if (auto run = owner.lock())
            run->active_tunnels.fetch_sub(1, std::memory_order_acq_rel);
    }
    if (inspection_counted) {
        inspection_counted = false;
        if (auto run = owner.lock())
            run->active_inspections.fetch_sub(1, std::memory_order_acq_rel);
    }
    ErrorCode ignored;
    try {
        timer.cancel();
        intercept_timer.cancel();
        remote_expiry_timer.cancel();
    } catch (...) {
        // Socket close below is still required if timer cancellation fails.
    }
    socket.cancel(ignored);
    socket.shutdown(tcp::socket::shutdown_both, ignored);
    socket.close(ignored);
    if (upstream) {
        upstream->cancel(ignored);
        upstream->shutdown(tcp::socket::shutdown_both, ignored);
        upstream->close(ignored);
    }
    // The bridge remains alive in every pending Beast callback and retains
    // this Session until those callbacks return. Break the owner cycle now.
    ws_bridge.reset();
    if (auto run = owner.lock())
        run->remove_session(id);
}
} // namespace

struct Listener::Impl {
    std::shared_ptr<ServiceBudget> service;
    std::mutex operations;
    mutable std::mutex state_mutex;
    std::shared_ptr<Run> run;
    ListenerStatus snapshot;
};

Listener::Listener() : impl_(std::make_unique<Impl>()) {}

Listener::Listener(std::shared_ptr<ServiceBudget> service) : Listener() {
    if (!service)
        throw std::invalid_argument("Missing service budget");
    impl_->service = std::move(service);
}

std::shared_ptr<ServiceBudget> Listener::service_budget() const { return impl_->service; }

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

bool Listener::reserve_replay(ReplayPermit permit) {
    if (!valid_project_id(permit.project_id) || permit.generation == 0 ||
        permit.source_exchange_id == 0 || !lower_hex(permit.command_id, 32) ||
        !lower_hex(permit.token, 64) || !lower_hex(permit.body_sha256, 64) ||
        permit.body_size > 64 * 1024 ||
        (permit.scheme != "http" && permit.scheme != "https") ||
        (permit.protocol != "HTTP/1.1" && permit.protocol != "HTTP/2") ||
        (permit.protocol == "HTTP/2" && (permit.scheme != "https" || permit.body_size != 0)) ||
        permit.method.empty() || permit.method == "CONNECT" ||
        permit.method.size() > 32 || permit.target.empty() ||
        permit.target.size() > 8192 || permit.target.find("[redacted]") != std::string::npos ||
        permit.host.empty() || permit.host.size() > 512 || permit.headers.size() > 64)
        return false;
    for (const auto& header : permit.headers) {
        if (header.name.empty() || header.name.size() > 128 || header.value.size() > 8192 ||
            header.value == "[redacted]" ||
            lower_ascii(header.name) == "proxy-authorization" ||
            header.name.find_first_of("\r\n:") != std::string::npos ||
            header.value.find_first_of("\r\n") != std::string::npos)
            return false;
    }
    std::shared_ptr<Run> run;
    { std::lock_guard lock(impl_->state_mutex); run = impl_->run; }
    if (!run || run->project_id != permit.project_id ||
        run->generation != permit.generation || run->service_internal_only || !run->capture)
        return false;
    auto accepted = std::make_shared<bool>(false);
    return run->intercept_on_worker([accepted, permit = std::move(permit)](Run& owned) mutable {
        if (owned.pending_replay &&
            std::chrono::steady_clock::now() >= owned.pending_replay->expires)
            owned.pending_replay.reset();
        if (!owned.accepting || !owned.replay_access_template || owned.pending_replay)
            return;
        auto config = *owned.replay_access_template;
        config.bearer_token = permit.token;
        auto gate = std::make_shared<AccessGate>(config);
        if (!gate->configured()) return;
        owned.pending_replay.emplace(Run::PendingReplay{
            std::move(permit), std::move(gate),
            std::chrono::steady_clock::now() + std::chrono::seconds(15)});
        *accepted = true;
    }) && *accepted;
}

bool Listener::cancel_replay(std::string_view command_id) {
    if (!lower_hex(command_id, 32)) return false;
    std::shared_ptr<Run> run;
    { std::lock_guard lock(impl_->state_mutex); run = impl_->run; }
    if (!run) return false;
    auto cancelled = std::make_shared<bool>(false);
    const std::string id(command_id);
    return run->intercept_on_worker([cancelled, id](Run& owned) {
        if (owned.pending_replay && owned.pending_replay->permit.command_id == id) {
            owned.pending_replay.reset();
            *cancelled = true;
        }
        std::vector<std::shared_ptr<Session>> matching;
        for (const auto& [_, session] : owned.sessions)
            if (session->replay_permit && session->replay_permit->command_id == id)
                matching.push_back(session);
        for (const auto& session : matching) {
            session->close();
            *cancelled = true;
        }
    }) && *cancelled;
}

StartResult Listener::start(const ListenerConfig& requested) {
    // Only the service overrides local session ceilings.
    std::optional<ListenerConfig> bounded;
    if (impl_->service) {
        try {
            bounded.emplace(requested);
        } catch (...) {
            return {StartError::resource_failure, status()};
        }
        auto& config = *bounded;
        const auto& limits = impl_->service->limits;
        config.connection_limit = (std::min)(config.connection_limit, limits.connections);
        config.intercept_queue_limit = (std::min)(config.intercept_queue_limit, limits.queued);
        config.idle_timeout = (std::min)(config.idle_timeout, limits.idle);
        config.intercept_timeout = (std::min)(config.intercept_timeout, limits.intercept);
    }
    const auto& config = bounded ? *bounded : requested;
    std::lock_guard operation_lock(impl_->operations);
    {
        std::lock_guard state_lock(impl_->state_mutex);
        if (impl_->run) {
            auto current = impl_->snapshot;
            impl_->run->resource_status(current);
            current.active_connections = impl_->run->active.load(std::memory_order_acquire);
            current.active_tunnels = impl_->run->active_tunnels.load(std::memory_order_acquire);
            current.active_inspections =
                impl_->run->active_inspections.load(std::memory_order_acquire);
            current.capture_failures = impl_->run->capture_failures.load(std::memory_order_acquire);
            current.capture_admission_failures =
                impl_->run->capture_admission_failures.load(std::memory_order_acquire);
            current.route_excluded = impl_->run->route_excluded.load(std::memory_order_acquire);
            current.capture_excluded = impl_->run->capture_excluded.load(std::memory_order_acquire);
            current.response_capture_excluded =
                impl_->run->response_capture_excluded.load(std::memory_order_acquire);
            current.response_header_writes_started =
                impl_->run->response_header_writes_started.load(std::memory_order_acquire);
            current.response_header_writes_completed =
                impl_->run->response_header_writes_completed.load(std::memory_order_acquire);
            current.response_header_writes_failed =
                impl_->run->response_header_writes_failed.load(std::memory_order_acquire);
            current.opaque_passthrough =
                impl_->run->opaque_passthrough.load(std::memory_order_acquire);
            current.last_upstream_error =
                impl_->run->last_upstream_error.load(std::memory_order_acquire);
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
    if (!valid_limits(config, impl_->service != nullptr))
        return failed(StartError::invalid_limits);
#ifndef __linux__
    if (config.service_internal_only)
        return failed(StartError::remote_auth_unavailable);
#endif
    if (config.service_internal_only && (config.port != 0 || !config.forwarding_access ||
                                         !config.scope))
        return failed(StartError::invalid_access);

    std::shared_ptr<const AccessGate> access;
    if (config.forwarding_access) {
        if (config.connection_limit > max_buffered_forwarding_connections)
            return failed(StartError::invalid_limits);
        try {
            auto gate = std::make_shared<AccessGate>(*config.forwarding_access);
            if (!gate->configured() || config.forwarding_access->project_id != config.project_id ||
                config.forwarding_access->generation != config.generation)
                return failed(StartError::invalid_access);
            access = std::move(gate);
        } catch (...) {
            return failed(StartError::resource_failure);
        }
    }
    if (config.capture && (!access || !valid_capture_source_label(config.capture_source_label)))
        return failed(StartError::invalid_access);
    std::shared_ptr<const ScopePolicy> scope;
    std::shared_ptr<const RewritePolicy> rewrite;
    if (config.scope) {
        if (!access || config.scope->project_id != config.project_id ||
            config.scope->generation != config.generation)
            return failed(StartError::invalid_access);
        try {
            auto policy = std::make_shared<ScopePolicy>(*config.scope);
            if (!policy->configured())
                return failed(StartError::invalid_access);
            scope = std::move(policy);
        } catch (...) {
            return failed(StartError::resource_failure);
        }
    }
    if (config.rewrite) {
        if (!access || config.rewrite->project_id != config.project_id ||
            config.rewrite->generation != config.generation)
            return failed(StartError::invalid_access);
        try {
            auto policy = std::make_shared<RewritePolicy>(*config.rewrite);
            if (!policy->configured()) return failed(StartError::invalid_access);
            rewrite = std::move(policy);
        } catch (...) { return failed(StartError::resource_failure); }
    }
    if (config.forwarding_access && !config.forwarding_access->tls_inspection.empty() &&
        (!config.inspection_ca ||
         !config.inspection_ca->valid_at(std::chrono::system_clock::now()) ||
         !config.inspection_origin_ca_pem.is_absolute()))
        return failed(StartError::invalid_access);
    if (config.upstream) {
        if (!access || config.upstream->project_id != config.project_id ||
            config.upstream->generation != config.generation)
            return failed(StartError::invalid_upstream);
        try {
            const auto validation = validate_upstream_config(
                *config.upstream, config.credential_provider,
                AllowedOrigin{config.bind_address, config.port});
            if (validation == UpstreamConfigError::invalid)
                return failed(StartError::invalid_upstream);
            if (validation == UpstreamConfigError::loop_detected)
                return failed(StartError::upstream_loop);
        } catch (...) {
            return failed(StartError::resource_failure);
        }
    }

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
        run = std::make_shared<Run>(config, access, scope, rewrite);
        if (impl_->service) {
            run->partition = impl_->service->reserve(config.project_id, run);
            if (!run->partition)
                return failed(StartError::resource_failure);
            run->limits = impl_->service->limits;
        }
    } catch (const std::runtime_error&) {
        return failed(StartError::invalid_access);
    } catch (...) {
        return failed(StartError::resource_failure);
    }
    tcp::endpoint actual(address, 0);
    if (!config.service_internal_only) {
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
        (std::min)(config.connection_limit,
                   static_cast<std::size_t>(asio::socket_base::max_listen_connections)));
    run->acceptor.listen(backlog, error);
    if (error)
        return failed(StartError::bind_failed);
    actual = run->acceptor.local_endpoint(error);
    if (error)
        return failed(StartError::bind_failed);
    }
    run->listener_endpoint = {actual.address().to_string(), actual.port()};
    if (config.upstream) {
        try {
            const auto validation = validate_upstream_config(
                *config.upstream, config.credential_provider, run->listener_endpoint);
            if (validation == UpstreamConfigError::loop_detected)
                return failed(StartError::upstream_loop);
            if (validation != UpstreamConfigError::none)
                return failed(StartError::invalid_upstream);
        } catch (...) {
            return failed(StartError::resource_failure);
        }
    }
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
        started.intercept_queue_limit = config.intercept_queue_limit;
        started.intercept_timeout = config.intercept_timeout;
        started.forwarding_enabled = static_cast<bool>(access);
        started.tls_passthrough_enabled =
            access && !config.forwarding_access->tls_passthrough.empty();
        started.tls_inspection_enabled =
            access && !config.forwarding_access->tls_inspection.empty();
        started.capture_enabled = static_cast<bool>(config.capture);
        started.scope_enabled = static_cast<bool>(scope);
        if (!config.service_internal_only)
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

#ifdef __linux__
bool Listener::admit_authenticated(
    int connected_fd, std::shared_ptr<const RemoteClientPrincipal> principal) {
    if (connected_fd < 0) return false;
    struct OwnedFd {
        int value;
        ~OwnedFd() { if (value >= 0) (void)::close(value); }
    } descriptor{connected_fd};
    try {
    std::shared_ptr<Run> run;
    {
        std::lock_guard state_lock(impl_->state_mutex);
        if (impl_->snapshot.state == ListenerState::running && impl_->run &&
            impl_->run->service_internal_only && principal &&
            principal->project_id() == impl_->snapshot.project_id && principal->current())
            run = impl_->run;
    }
    if (!run) return false;
    auto socket = std::make_shared<tcp::socket>(run->context);
    ErrorCode error;
    socket->assign(tcp::v4(), descriptor.value, error);
    if (error) return false;
    descriptor.value = -1;
    const auto local = socket->local_endpoint(error);
    if (error || !local.address().is_loopback()) return false;
    const auto peer = socket->remote_endpoint(error);
    if (error || !peer.address().is_loopback() || local.port() == 0 || peer.port() == 0)
        return false;
    auto admitted = std::make_shared<bool>(false);
    const bool completed = run->intercept_on_worker(
        [socket, principal = std::move(principal), admitted](Run& owned) mutable {
            *admitted = owned.service_internal_only &&
                        owned.admit_session(std::move(*socket), std::move(principal));
        });
    return completed && *admitted;
    } catch (...) {
        return false;
    }
}

bool Listener::close_authenticated(std::string_view client_id) {
    std::shared_ptr<Run> run;
    {
        std::lock_guard state_lock(impl_->state_mutex);
        run = impl_->run;
    }
    if (!run) return true;
    const std::string identity(client_id);
    return run->intercept_on_worker([identity](Run& owned) {
        owned.close_authenticated(identity);
    });
}
#endif

ListenerStatus Listener::status() const {
    std::lock_guard state_lock(impl_->state_mutex);
    auto result = impl_->snapshot;
    if (impl_->run) {
        impl_->run->resource_status(result);
        result.active_connections = impl_->run->active.load(std::memory_order_acquire);
        result.interception_enabled =
            impl_->run->interception_enabled.load(std::memory_order_acquire);
        result.pending_intercepts =
            impl_->run->pending_intercept_count.load(std::memory_order_acquire);
        result.active_tunnels = impl_->run->active_tunnels.load(std::memory_order_acquire);
        result.active_inspections = impl_->run->active_inspections.load(std::memory_order_acquire);
        result.last_tls_diagnostic =
            impl_->run->last_tls_diagnostic.load(std::memory_order_acquire);
        result.last_upstream_error =
            impl_->run->last_upstream_error.load(std::memory_order_acquire);
        result.origin_tls_verification_failures =
            impl_->run->origin_tls_verification_failures.load(std::memory_order_acquire);
        result.origin_tls_handshake_failures =
            impl_->run->origin_tls_handshake_failures.load(std::memory_order_acquire);
        result.client_tls_handshake_failures =
            impl_->run->client_tls_handshake_failures.load(std::memory_order_acquire);
        result.capture_failures = impl_->run->capture_failures.load(std::memory_order_acquire);
        result.capture_admission_failures =
            impl_->run->capture_admission_failures.load(std::memory_order_acquire);
        result.route_excluded = impl_->run->route_excluded.load(std::memory_order_acquire);
        result.capture_excluded = impl_->run->capture_excluded.load(std::memory_order_acquire);
        result.response_capture_excluded =
            impl_->run->response_capture_excluded.load(std::memory_order_acquire);
        result.response_header_writes_started =
            impl_->run->response_header_writes_started.load(std::memory_order_acquire);
        result.response_header_writes_completed =
            impl_->run->response_header_writes_completed.load(std::memory_order_acquire);
        result.response_header_writes_failed =
            impl_->run->response_header_writes_failed.load(std::memory_order_acquire);
        result.opaque_passthrough =
            impl_->run->opaque_passthrough.load(std::memory_order_acquire);
        if (result.state == ListenerState::running &&
            (impl_->run->worker_failed.load(std::memory_order_acquire) ||
             impl_->run->worker_finished.load(std::memory_order_acquire))) {
            result.state = ListenerState::faulted;
            result.port = 0;
        }
    }
    return result;
}

InterceptSnapshot Listener::interceptions() const {
    std::shared_ptr<Run> run;
    {
        std::lock_guard state_lock(impl_->state_mutex);
        if (impl_->snapshot.state != ListenerState::running)
            return {};
        run = impl_->run;
    }
    if (!run)
        return {};
    auto answer = std::make_shared<InterceptSnapshot>();
    if (!run->intercept_on_worker([answer](Run& owned) {
            if (!owned.accepting)
                return;
            answer->enabled = owned.interception_enabled.load(std::memory_order_relaxed);
            answer->queue_limit = owned.intercept_queue_limit;
            answer->timeout = owned.intercept_timeout;
            answer->pending.reserve(owned.pending_intercepts.size());
            for (const auto& [id, pending] : owned.pending_intercepts) {
                (void)id;
                answer->pending.push_back(pending.item);
            }
            answer->available = true;
        }))
        return {};
    return *answer;
}

QueuedRawResult Listener::read_queued_raw(const std::string& project_id,
                                          std::uint64_t generation, std::uint64_t item_id,
                                          std::uint64_t expected_revision,
                                          QueuedRawRepresentation representation,
                                          std::size_t offset, std::size_t length) const {
    if (length == 0 || length > 65536)
        return {QueuedRawError::invalid_range};
    std::shared_ptr<Run> run;
    {
        std::lock_guard state_lock(impl_->state_mutex);
        if (impl_->snapshot.state != ListenerState::running || !impl_->run)
            return {QueuedRawError::not_running};
        if (impl_->snapshot.project_id != project_id ||
            impl_->snapshot.generation != generation)
            return {QueuedRawError::stale_generation};
        run = impl_->run;
    }
    auto result = std::make_shared<QueuedRawResult>();
    if (!run->intercept_on_worker([result, item_id, expected_revision, representation,
                                   offset, length, project_id, generation](Run& owned) {
            if (!owned.accepting || owned.project_id != project_id ||
                owned.generation != generation) {
                result->error = QueuedRawError::stale_generation;
                return;
            }
            const auto found = owned.pending_intercepts.find(item_id);
            if (found == owned.pending_intercepts.end()) {
                result->error = QueuedRawError::not_found;
                return;
            }
            if (const auto bridge = found->second.ws_bridge.lock()) {
                result->error = found->second.item.revision != expected_revision
                    ? QueuedRawError::stale_revision :
                      bridge->paused_direction(item_id) ? QueuedRawError::unavailable
                                                        : QueuedRawError::not_found;
                return;
            }
            if (const auto stream = found->second.h2_stream.lock()) {
                const auto connection = stream->client.lock();
                const auto session = connection ? connection->session.lock() : nullptr;
                if (!session || stream->closed || stream->intercept_id != item_id ||
                    session->project_id != project_id || session->generation != generation) {
                    result->error = QueuedRawError::not_found;
                    return;
                }
                if (found->second.item.revision != expected_revision) {
                    result->error = QueuedRawError::stale_revision;
                    return;
                }
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - stream->paused_at);
                if (elapsed >= owned.intercept_timeout ||
                    elapsed >= std::chrono::seconds{30}) {
                    result->error = QueuedRawError::not_found;
                    return;
                }
                if (representation == QueuedRawRepresentation::original) {
                    result->error = QueuedRawError::unavailable;
                    return;
                }
                std::string header;
                bool available = false;
                if (found->second.item.phase == ScopePhase::request && stream->request)
                    available = serialize_queued_header(*stream->request, header);
                if (found->second.item.phase == ScopePhase::response && stream->response)
                    available = serialize_queued_header(*stream->response, header);
                if (!available) {
                    result->error = QueuedRawError::unavailable;
                    return;
                }
                if (offset > header.size()) {
                    result->error = QueuedRawError::invalid_range;
                    return;
                }
                result->revision = found->second.item.revision;
                result->total_size = header.size();
                result->display_ttl = (std::min)(owned.intercept_timeout - elapsed,
                                                  std::chrono::milliseconds{30000} - elapsed);
                result->bytes = header.substr(offset,
                    (std::min)(length, header.size() - offset));
                return;
            }
            const auto session = found->second.session.lock();
            if (!session || session->closed || !session->intercept_id ||
                *session->intercept_id != item_id || session->project_id != project_id ||
                session->generation != generation) {
                result->error = QueuedRawError::not_found;
                return;
            }
            if (found->second.item.revision != expected_revision) {
                result->error = QueuedRawError::stale_revision;
                return;
            }
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - session->paused_at);
            if (elapsed >= owned.intercept_timeout || elapsed >= std::chrono::seconds{30}) {
                result->error = QueuedRawError::not_found;
                return;
            }
            if (representation == QueuedRawRepresentation::original) {
                result->error = QueuedRawError::unavailable;
                return;
            }
            std::string header;
            bool available = false;
            if (found->second.item.phase == ScopePhase::request && session->request)
                available = serialize_queued_header(*session->request, header);
            if (found->second.item.phase == ScopePhase::response && session->response)
                available = serialize_queued_header(*session->response, header);
            if (!available) {
                result->error = QueuedRawError::unavailable;
                return;
            }
            if (offset > header.size()) {
                result->error = QueuedRawError::invalid_range;
                return;
            }
            result->revision = found->second.item.revision;
            result->total_size = header.size();
            result->display_ttl = (std::min)(owned.intercept_timeout - elapsed,
                                              std::chrono::milliseconds{30000} - elapsed);
            result->bytes = header.substr(offset, (std::min)(length, header.size() - offset));
        }))
        return {QueuedRawError::worker_unavailable};
    return *result;
}

InterceptView Listener::view_interception(const std::string& project_id,
                                           std::uint64_t generation,
                                           std::uint64_t item_id,
                                           std::uint64_t expected_revision) const {
    std::shared_ptr<Run> run;
    {
        std::lock_guard lock(impl_->state_mutex);
        if (impl_->snapshot.state != ListenerState::running || !impl_->run)
            return {InterceptEditError::not_running};
        if (impl_->snapshot.project_id != project_id ||
            impl_->snapshot.generation != generation)
            return {InterceptEditError::stale_generation};
        run = impl_->run;
    }
    auto result = std::make_shared<InterceptView>();
    if (!run->intercept_on_worker([=](Run& owned) {
            if (!owned.accepting || owned.project_id != project_id ||
                owned.generation != generation) {
                result->error = InterceptEditError::stale_generation;
                return;
            }
            const auto found = owned.pending_intercepts.find(item_id);
            if (found == owned.pending_intercepts.end()) {
                result->error = InterceptEditError::not_found;
                return;
            }
            if (const auto bridge = found->second.ws_bridge.lock()) {
                const auto session = bridge->session.lock();
                if (!session || session->closed || session->project_id != project_id ||
                    session->generation != generation) {
                    result->error = InterceptEditError::not_found;
                    return;
                }
                if (found->second.item.revision != expected_revision) {
                    result->error = InterceptEditError::stale_revision;
                    return;
                }
                *result = bridge->view_pause(item_id, owned.intercept_timeout);
                result->revision = found->second.item.revision;
                return;
            }
            if (const auto stream = found->second.h2_stream.lock()) {
                const auto connection = stream->client.lock();
                const auto session = connection ? connection->session.lock() : nullptr;
                if (!session || stream->closed || stream->intercept_id != item_id ||
                    session->project_id != project_id || session->generation != generation) {
                    result->error = InterceptEditError::not_found;
                    return;
                }
                if (found->second.item.revision != expected_revision) {
                    result->error = InterceptEditError::stale_revision;
                    return;
                }
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - stream->paused_at);
                if (elapsed >= owned.intercept_timeout ||
                    elapsed >= std::chrono::seconds{30}) {
                    result->error = InterceptEditError::not_found;
                    return;
                }
                bool good = false;
                if (found->second.item.phase == ScopePhase::request &&
                    stream->request_source && stream->request)
                    good = serialize_queued_header(*stream->request_source,
                                                   result->source_header) &&
                           serialize_queued_header(*stream->request,
                                                   result->staged_header);
                if (found->second.item.phase == ScopePhase::response &&
                    stream->response_source && stream->response)
                    good = serialize_queued_header(*stream->response_source,
                                                   result->source_header) &&
                           serialize_queued_header(*stream->response,
                                                   result->staged_header);
                if (!good) {
                    result->error = InterceptEditError::unavailable;
                    return;
                }
                result->revision = found->second.item.revision;
                result->display_ttl = (std::min)(owned.intercept_timeout - elapsed,
                                                  std::chrono::milliseconds{30000} - elapsed);
                result->body_preparing = stream->body_preparing;
                result->body_ready = stream->body_ready;
                if (stream->body_ready) {
                    result->source_body = stream->source_body;
                    result->staged_body = stream->staged_body;
                }
                return;
            }
            const auto session = found->second.session.lock();
            if (!session || session->closed || session->intercept_id != item_id ||
                session->project_id != project_id || session->generation != generation) {
                result->error = InterceptEditError::not_found;
                return;
            }
            if (found->second.item.revision != expected_revision) {
                result->error = InterceptEditError::stale_revision;
                return;
            }
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - session->paused_at);
            if (elapsed >= owned.intercept_timeout || elapsed >= std::chrono::seconds{30}) {
                result->error = InterceptEditError::not_found;
                return;
            }
            bool good = false;
            if (found->second.item.phase == ScopePhase::request && session->request_source &&
                session->request)
                good = serialize_queued_header(*session->request_source, result->source_header) &&
                       serialize_queued_header(*session->request, result->staged_header);
            if (found->second.item.phase == ScopePhase::response && session->response_source &&
                session->response)
                good = serialize_queued_header(*session->response_source, result->source_header) &&
                       serialize_queued_header(*session->response, result->staged_header);
            if (!good) {
                result->error = InterceptEditError::unavailable;
                return;
            }
            result->revision = found->second.item.revision;
            result->display_ttl = (std::min)(owned.intercept_timeout - elapsed,
                                              std::chrono::milliseconds{30000} - elapsed);
            result->body_ready = session->body_ready;
            result->body_preparing = session->body_preparing;
            if (session->body_ready) {
                result->source_body = session->source_body;
                result->staged_body = session->staged_body;
            }
        }))
        return {InterceptEditError::worker_unavailable};
    return *result;
}

InterceptEditResult Listener::prepare_intercept_body(const std::string& project_id,
                                                     std::uint64_t generation,
                                                     std::uint64_t item_id,
                                                     std::uint64_t expected_revision) {
    std::shared_ptr<Run> run;
    {
        std::lock_guard lock(impl_->state_mutex);
        if (impl_->snapshot.state != ListenerState::running || !impl_->run)
            return {.error = InterceptEditError::not_running};
        if (impl_->snapshot.project_id != project_id ||
            impl_->snapshot.generation != generation)
            return {.error = InterceptEditError::stale_generation};
        run = impl_->run;
    }
    auto result = std::make_shared<InterceptEditResult>();
    if (!run->intercept_on_worker([=](Run& owned) {
            const auto found = owned.pending_intercepts.find(item_id);
            if (!owned.accepting || owned.project_id != project_id ||
                owned.generation != generation) {
                result->error = InterceptEditError::stale_generation;
                return;
            }
            if (found == owned.pending_intercepts.end()) {
                result->error = InterceptEditError::not_found;
                return;
            }
            if (const auto bridge = found->second.ws_bridge.lock()) {
                if (!bridge->paused_direction(item_id)) {
                    result->error = InterceptEditError::not_found;
                    return;
                }
                if (found->second.item.revision != expected_revision) {
                    result->error = InterceptEditError::stale_revision;
                    return;
                }
                result->revision = found->second.item.revision;
                result->body_ready = true;
                return;
            }
            if (const auto stream = found->second.h2_stream.lock()) {
                const auto connection = stream->client.lock();
                const auto session = connection ? connection->session.lock() : nullptr;
                if (!session || stream->closed || stream->intercept_id != item_id ||
                    session->project_id != project_id || session->generation != generation) {
                    result->error = InterceptEditError::not_found;
                    return;
                }
                if (found->second.item.revision != expected_revision) {
                    result->error = InterceptEditError::stale_revision;
                    return;
                }
                *result = stream->prepare_body();
                if (result->error == InterceptEditError::resource_limit)
                    ++owned.body_refusals;
                result->revision = found->second.item.revision;
                return;
            }
            const auto session = found->second.session.lock();
            if (!session || session->closed || session->intercept_id != item_id ||
                session->project_id != project_id || session->generation != generation) {
                result->error = InterceptEditError::not_found;
                return;
            }
            if (found->second.item.revision != expected_revision) {
                result->error = InterceptEditError::stale_revision;
                return;
            }
            result->revision = found->second.item.revision;
            result->body_ready = session->body_ready;
            if (session->body_ready || session->body_preparing)
                return;
            if (!session->can_prepare_body()) {
                const auto length = found->second.item.phase == ScopePhase::request
                    ? declared_content_length(*session->request)
                    : declared_content_length(session->origin_h2 &&
                                              session->response_origin_metadata
                                                  ? *session->response_origin_metadata
                                                  : *session->response);
                if ((length && *length > session->body_limit) ||
                    (!length && session->h2_response_queued > session->body_limit)) {
                    ++owned.body_refusals;
                    result->error = InterceptEditError::resource_limit;
                } else {
                    result->error = InterceptEditError::unavailable;
                }
                return;
            }
            const auto expected = found->second.item.phase == ScopePhase::request
                ? declared_content_length(*session->request)
                : declared_content_length(session->origin_h2 &&
                                          session->response_origin_metadata
                                              ? *session->response_origin_metadata
                                              : *session->response);
            try {
                session->source_body.reserve(static_cast<std::size_t>(expected.value_or(0)));
                session->staged_body.reserve(static_cast<std::size_t>(expected.value_or(0)));
            } catch (...) {
                result->error = InterceptEditError::resource_limit;
                return;
            }
            session->body_preparing = true;
            session->read_prepared_body();
            result->body_ready = session->body_ready;
        }))
        return {.error = InterceptEditError::worker_unavailable};
    return *result;
}

InterceptEditResult Listener::edit_interception(const std::string& project_id,
                                                std::uint64_t generation,
                                                std::uint64_t item_id,
                                                std::uint64_t expected_revision,
                                                const InterceptEdit& edit) {
    if (edit.value.size() > max_intercept_body_bytes || edit.name.size() > 128)
        return {.error = InterceptEditError::resource_limit};
    std::shared_ptr<Run> run;
    {
        std::lock_guard lock(impl_->state_mutex);
        if (impl_->snapshot.state != ListenerState::running || !impl_->run)
            return {.error = InterceptEditError::not_running};
        if (impl_->snapshot.project_id != project_id ||
            impl_->snapshot.generation != generation)
            return {.error = InterceptEditError::stale_generation};
        run = impl_->run;
    }
    if (edit.kind == InterceptEditKind::replace_body &&
        edit.value.size() > run->limits.retained_bytes) {
        ++run->body_refusals;
        return {.error = InterceptEditError::resource_limit};
    }
    auto result = std::make_shared<InterceptEditResult>();
    if (!run->intercept_on_worker([=](Run& owned) {
            if (!owned.accepting || owned.project_id != project_id ||
                owned.generation != generation) {
                result->error = InterceptEditError::stale_generation;
                return;
            }
            const auto found = owned.pending_intercepts.find(item_id);
            if (found == owned.pending_intercepts.end()) {
                result->error = InterceptEditError::not_found;
                return;
            }
            if (const auto bridge = found->second.ws_bridge.lock()) {
                if (found->second.item.revision != expected_revision) {
                    result->error = InterceptEditError::stale_revision;
                    return;
                }
                try { *result = bridge->edit_pause(item_id, edit); }
                catch (...) { result->error = InterceptEditError::resource_limit; }
                if (*result) {
                    result->revision = ++found->second.item.revision;
                    result->body_ready = true;
                }
                return;
            }
            if (const auto stream = found->second.h2_stream.lock()) {
                const auto connection = stream->client.lock();
                const auto session = connection ? connection->session.lock() : nullptr;
                if (!session || stream->closed || stream->intercept_id != item_id ||
                    session->project_id != project_id || session->generation != generation) {
                    result->error = InterceptEditError::not_found;
                    return;
                }
                if (found->second.item.revision != expected_revision) {
                    result->error = InterceptEditError::stale_revision;
                    return;
                }
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - stream->paused_at);
                if (elapsed >= owned.intercept_timeout ||
                    elapsed >= std::chrono::seconds{30}) {
                    result->error = InterceptEditError::not_found;
                    return;
                }
                try {
                    *result = edit_h2_intercept(*stream, found->second.item, session->header_limit, edit);
                } catch (...) {
                    result->error = InterceptEditError::invalid_edit;
                }
                return;
            }
            const auto session = found->second.session.lock();
            if (!session || session->closed || session->intercept_id != item_id ||
                session->project_id != project_id || session->generation != generation) {
                result->error = InterceptEditError::not_found;
                return;
            }
            if (found->second.item.revision != expected_revision) {
                result->error = InterceptEditError::stale_revision;
                return;
            }
            const auto elapsed = std::chrono::steady_clock::now() - session->paused_at;
            if (elapsed >= owned.intercept_timeout || elapsed >= std::chrono::seconds{30}) {
                result->error = InterceptEditError::not_found;
                return;
            }
            const bool is_request = found->second.item.phase == ScopePhase::request;
            const bool original_no_body = !is_request &&
                (!session->response_origin_metadata || session->head_request ||
                 session->response_origin_metadata->result() == http::status::no_content ||
                 session->response_origin_metadata->result() == http::status::reset_content ||
                 session->response_origin_metadata->result() == http::status::not_modified);
            if ((is_request && (!session->request || !session->request_source)) ||
                (!is_request && (!session->response || !session->response_source))) {
                result->error = InterceptEditError::unavailable;
                return;
            }
            if (edit.kind == InterceptEditKind::replace_body && !session->body_ready) {
                result->error = InterceptEditError::unavailable;
                return;
            }
            if ((edit.kind == InterceptEditKind::set_header ||
                 edit.kind == InterceptEditKind::remove_header) &&
                (!editable_header_name(edit.name) ||
                 (edit.kind == InterceptEditKind::set_header &&
                  !editable_header_value(edit.value)))) {
                result->error = InterceptEditError::invalid_edit;
                return;
            }
            if (edit.kind == InterceptEditKind::set_status &&
                (is_request || original_no_body || edit.status < 200 || edit.status > 599 ||
                 edit.status == 204 || edit.status == 205 || edit.status == 206 ||
                 edit.status == 304 ||
                 session->response->base().count(http::field::content_range))) {
                result->error = InterceptEditError::invalid_edit;
                return;
            }
            const auto limit = session->header_limit;
            std::string next_body;
            if (edit.kind == InterceptEditKind::replace_body)
                next_body = edit.value;
            else if (edit.kind == InterceptEditKind::revert && session->body_ready)
                next_body = session->source_body;
            auto apply = [&](auto& candidate, const auto& previous, const auto& source) {
                using Message = std::decay_t<decltype(candidate)>;
                if (edit.kind == InterceptEditKind::set_header)
                    candidate.set(beast::string_view(edit.name.data(), edit.name.size()),
                                  beast::string_view(edit.value.data(), edit.value.size()));
                else if (edit.kind == InterceptEditKind::remove_header)
                    candidate.erase(beast::string_view(edit.name.data(), edit.name.size()));
                else if (edit.kind == InterceptEditKind::set_status) {
                    if constexpr (std::is_same_v<Message, Response>)
                        candidate.result(static_cast<http::status>(edit.status));
                    else
                        return false;
                } else if (edit.kind == InterceptEditKind::replace_body) {
                    if (candidate.base().count(http::field::content_range))
                        return false;
                    candidate.content_length(edit.value.size());
                    candidate.erase(http::field::content_encoding);
                    candidate.erase("Content-MD5");
                    candidate.erase("Digest");
                    candidate.erase("Content-Digest");
                    candidate.erase("Repr-Digest");
                    candidate.erase(http::field::etag);
                } else if (edit.kind == InterceptEditKind::raw_header) {
                    if (edit.value.size() < 4 ||
                        edit.value.substr(edit.value.size() - 4) != "\r\n\r\n" ||
                        edit.value.size() > limit)
                        return false;
                    http::parser<std::is_same_v<Message, Request>, http::dynamic_body> parser;
                    parser.header_limit(limit);
                    ErrorCode error;
                    const auto used = parser.put(asio::buffer(edit.value), error);
                    if (error || used != edit.value.size() || !parser.is_header_done())
                        return false;
                    if constexpr (std::is_same_v<Message, Request>) {
                        if (parser.get().method() != previous.method() ||
                            parser.get().target() != previous.target())
                            return false;
                    } else {
                        const auto status = parser.get().result_int();
                        if (status < 200 || status > 599 ||
                            ((status == 204 || status == 205 || status == 206 ||
                              status == 304) && status != previous.result_int()) ||
                            (status != previous.result_int() &&
                             (original_no_body ||
                              previous.base().count(http::field::content_range))))
                            return false;
                    }
                    candidate.base() = parser.get().base();
                    if constexpr (std::is_same_v<Message, Response>)
                        candidate.result(parser.get().result());
                } else if (edit.kind == InterceptEditKind::revert) {
                    candidate.base() = source.base();
                    if constexpr (std::is_same_v<Message, Response>)
                        candidate.result(source.result());
                } else {
                    return false;
                }
                if (edit.kind == InterceptEditKind::replace_body) {
                    std::string wire;
                    return unambiguous_framing(candidate) &&
                           !unsafe_connection_nominations(candidate.base()) &&
                           serialize_queued_header(candidate, wire) && wire.size() <= limit;
                }
                return valid_edited_header(candidate, previous, limit) ||
                       (edit.kind == InterceptEditKind::revert &&
                        [&] { std::string wire; return serialize_queued_header(candidate, wire) && wire.size() <= limit; }());
            };
            bool accepted = false;
            if (is_request) {
                auto candidate = std::make_unique<Request>();
                candidate->base() = session->request->base();
                accepted = apply(*candidate, *session->request, *session->request_source);
                if (accepted)
                    session->request.swap(candidate);
            } else {
                auto candidate = std::make_unique<Response>();
                candidate->base() = session->response->base();
                accepted = apply(*candidate, *session->response, *session->response_source);
                if (accepted) {
                    session->response.swap(candidate);
                    found->second.item.status =
                        static_cast<std::uint16_t>(session->response->result_int());
                }
            }
            if (!accepted) {
                result->error = InterceptEditError::invalid_edit;
                return;
            }
            if (edit.kind == InterceptEditKind::replace_body ||
                (edit.kind == InterceptEditKind::revert && session->body_ready))
                session->staged_body.swap(next_body);
            result->revision = ++found->second.item.revision;
            result->body_ready = session->body_ready;
        }))
        return {.error = InterceptEditError::worker_unavailable};
    return *result;
}

InterceptResult Listener::set_interception(std::uint64_t generation, bool enabled) {
    std::shared_ptr<Run> run;
    {
        std::lock_guard state_lock(impl_->state_mutex);
        if (impl_->snapshot.state != ListenerState::running || !impl_->run)
            return {InterceptError::not_running, 0};
        if (impl_->snapshot.generation != generation)
            return {InterceptError::stale_generation, 0};
        run = impl_->run;
    }
    auto answer = std::make_shared<InterceptResult>();
    if (!run->intercept_on_worker([answer, enabled](Run& owned) {
            if (!owned.accepting) {
                answer->error = InterceptError::not_running;
                return;
            }
            owned.interception_enabled.store(enabled, std::memory_order_release);
            if (!enabled)
                answer->affected = owned.resolve_all_intercepts(
                    InterceptDecision::drop, mapp::LiveOutcome::dropped);
        }))
        return {InterceptError::worker_unavailable, 0};
    return *answer;
}

bool Listener::set_rewrite(const RewriteConfig& config) {
    std::shared_ptr<Run> run;
    {
        std::lock_guard state_lock(impl_->state_mutex);
        if (impl_->snapshot.state != ListenerState::running || !impl_->run ||
            impl_->snapshot.project_id != config.project_id ||
            impl_->snapshot.generation != config.generation)
            return false;
        run = impl_->run;
    }
    std::shared_ptr<const RewritePolicy> policy;
    try {
        auto candidate = std::make_shared<RewritePolicy>(config);
        if (!candidate->configured()) return false;
        policy = std::move(candidate);
    } catch (...) { return false; }
    auto accepted = std::make_shared<bool>(false);
    if (!run->intercept_on_worker([accepted, policy](Run& owned) {
            if (!owned.accepting ||
                (owned.rewrite && policy->revision() <= owned.rewrite->revision())) return;
            owned.rewrite = policy;
            *accepted = true;
        })) return false;
    return *accepted;
}

InterceptResult Listener::decide_interception(std::uint64_t generation, std::uint64_t id,
                                               InterceptDecision decision) {
    std::shared_ptr<Run> run;
    {
        std::lock_guard state_lock(impl_->state_mutex);
        if (impl_->snapshot.state != ListenerState::running || !impl_->run)
            return {InterceptError::not_running, 0};
        if (impl_->snapshot.generation != generation)
            return {InterceptError::stale_generation, 0};
        run = impl_->run;
    }
    auto answer = std::make_shared<InterceptResult>();
    if (!run->intercept_on_worker([answer, id, decision](Run& owned) {
            if (!owned.accepting) {
                answer->error = InterceptError::not_running;
            } else if (const auto found = owned.pending_intercepts.find(id);
                       found != owned.pending_intercepts.end() &&
                       decision == InterceptDecision::forward &&
                       ((found->second.session.lock() &&
                         found->second.session.lock()->body_preparing) ||
                        (found->second.h2_stream.lock() &&
                         found->second.h2_stream.lock()->body_preparing))) {
                answer->error = InterceptError::body_preparing;
            } else if (owned.resolve_intercept(
                           id, decision, decision == InterceptDecision::drop
                                             ? mapp::LiveOutcome::dropped
                                             : mapp::LiveOutcome::complete)) {
                answer->affected = 1;
            } else {
                answer->error = InterceptError::not_found;
            }
        }))
        return {InterceptError::worker_unavailable, 0};
    return *answer;
}

InterceptResult Listener::decide_all_interceptions(std::uint64_t generation,
                                                    InterceptDecision decision) {
    std::shared_ptr<Run> run;
    {
        std::lock_guard state_lock(impl_->state_mutex);
        if (impl_->snapshot.state != ListenerState::running || !impl_->run)
            return {InterceptError::not_running, 0};
        if (impl_->snapshot.generation != generation)
            return {InterceptError::stale_generation, 0};
        run = impl_->run;
    }
    auto answer = std::make_shared<InterceptResult>();
    if (!run->intercept_on_worker([answer, decision](Run& owned) {
            if (!owned.accepting) {
                answer->error = InterceptError::not_running;
                return;
            }
            if (decision == InterceptDecision::forward) {
                for (const auto& [id, pending] : owned.pending_intercepts) {
                    (void)id;
                    if (auto session = pending.session.lock(); session && session->body_preparing) {
                        answer->error = InterceptError::body_preparing;
                        return;
                    }
                    if (auto stream = pending.h2_stream.lock(); stream && stream->body_preparing) {
                        answer->error = InterceptError::body_preparing;
                        return;
                    }
                }
            }
            answer->affected = owned.resolve_all_intercepts(
                decision, decision == InterceptDecision::drop ? mapp::LiveOutcome::dropped
                                                               : mapp::LiveOutcome::complete);
        }))
        return {InterceptError::worker_unavailable, 0};
    return *answer;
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
        run->resource_status(impl_->snapshot);
        impl_->snapshot.forced_drains = outcome == StopOutcome::forced ? 1 : 0;
        impl_->snapshot.state = ListenerState::stopped;
        impl_->snapshot.active_connections = 0;
        impl_->snapshot.interception_enabled = false;
        impl_->snapshot.pending_intercepts = 0;
        impl_->snapshot.active_tunnels = 0;
        impl_->snapshot.active_inspections = 0;
        impl_->snapshot.origin_tls_verification_failures =
            run->origin_tls_verification_failures.load(std::memory_order_acquire);
        impl_->snapshot.origin_tls_handshake_failures =
            run->origin_tls_handshake_failures.load(std::memory_order_acquire);
        impl_->snapshot.client_tls_handshake_failures =
            run->client_tls_handshake_failures.load(std::memory_order_acquire);
        impl_->snapshot.last_tls_diagnostic =
            run->last_tls_diagnostic.load(std::memory_order_acquire);
        impl_->snapshot.last_upstream_error =
            run->last_upstream_error.load(std::memory_order_acquire);
        impl_->snapshot.capture_failures = run->capture_failures.load(std::memory_order_acquire);
        impl_->snapshot.capture_admission_failures =
            run->capture_admission_failures.load(std::memory_order_acquire);
        impl_->snapshot.route_excluded = run->route_excluded.load(std::memory_order_acquire);
        impl_->snapshot.capture_excluded = run->capture_excluded.load(std::memory_order_acquire);
        impl_->snapshot.response_capture_excluded =
            run->response_capture_excluded.load(std::memory_order_acquire);
        impl_->snapshot.response_header_writes_started =
            run->response_header_writes_started.load(std::memory_order_acquire);
        impl_->snapshot.response_header_writes_completed =
            run->response_header_writes_completed.load(std::memory_order_acquire);
        impl_->snapshot.response_header_writes_failed =
            run->response_header_writes_failed.load(std::memory_order_acquire);
        impl_->snapshot.opaque_passthrough =
            run->opaque_passthrough.load(std::memory_order_acquire);
        impl_->snapshot.port = 0;
        impl_->snapshot.forwarding_enabled = false;
        impl_->snapshot.tls_passthrough_enabled = false;
        impl_->snapshot.tls_inspection_enabled = false;
        impl_->snapshot.capture_enabled = false;
        impl_->snapshot.scope_enabled = false;
        impl_->run.reset();
        return outcome;
    };
    if (!run->on_worker([](Run& owned) { owned.close_acceptor(); }))
        return finish(StopOutcome::forced, true);
    if (impl_->service)
        grace = (std::min)(grace, run->limits.drain);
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
