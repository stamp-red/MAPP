#include "upstream_internal.hpp"

#include <boost/asio.hpp>

#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mapp::proxy {
namespace {
namespace asio = boost::asio;
using tcp = asio::ip::tcp;
using ErrorCode = boost::system::error_code;

constexpr std::size_t max_proxy_header = 8192;
constexpr std::size_t max_routes = 128;
constexpr std::size_t max_identity_pem = 64 * 1024;

void wipe(std::string& value) noexcept {
    if (!value.empty())
        OPENSSL_cleanse(value.data(), value.size());
    value.clear();
}

void wipe(std::vector<unsigned char>& value) noexcept {
    if (!value.empty())
        OPENSSL_cleanse(value.data(), value.size());
    value.clear();
}

bool valid_reference(std::string_view value) {
    return !value.empty() && value.size() <= 64 &&
           ((value.front() >= 'a' && value.front() <= 'z') ||
            (value.front() >= '0' && value.front() <= '9')) &&
           std::all_of(value.begin(), value.end(), [](unsigned char c) {
               return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                      c == '.' || c == '_' || c == '-';
           });
}

bool valid_logical_host(std::string_view value) {
    if (value.empty())
        return true;
    if (value == "::1")
        return true;
    if (value.size() > 253)
        return false;
    for (std::size_t begin = 0; begin < value.size();) {
        const auto end = value.find('.', begin);
        const auto label = value.substr(begin, end == std::string_view::npos
                                                 ? value.size() - begin : end - begin);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-' ||
            !std::all_of(label.begin(), label.end(), [](unsigned char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (c >= '0' && c <= '9') || c == '-';
            }))
            return false;
        if (end == std::string_view::npos)
            break;
        begin = end + 1;
    }
    return value.back() != '.';
}

bool numeric_loopback(const AllowedOrigin& endpoint) {
    if (endpoint.port == 0)
        return false;
    ErrorCode error;
    const auto address = asio::ip::make_address(endpoint.address, error);
    return !error && address.is_loopback() && address.to_string() == endpoint.address;
}

bool ascii_equal_ignore_case(std::string_view left, std::string_view right) {
    if (left.size() != right.size())
        return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        const auto lower = [](unsigned char c) {
            return c >= 'A' && c <= 'Z' ? static_cast<unsigned char>(c - 'A' + 'a') : c;
        };
        if (lower(static_cast<unsigned char>(left[index])) !=
            lower(static_cast<unsigned char>(right[index])))
            return false;
    }
    return true;
}

std::string authority(const AllowedOrigin& origin) {
    if (origin.address.find(':') != std::string::npos)
        return "[" + origin.address + "]:" + std::to_string(origin.port);
    return origin.address + ":" + std::to_string(origin.port);
}

bool safe_auth_component(std::string_view value, bool username) {
    if (value.empty() || value.size() > 255)
        return false;
    return std::all_of(value.begin(), value.end(), [username](unsigned char c) {
        return c >= 0x20 && c <= 0x7e && (!username || c != ':');
    });
}

int refuse_pem_passphrase(char*, int, int, void*) { return 0; }

bool bodyless_connect_response(std::string_view header, std::size_t first_line_end) {
    // RFC 9110 forbids transfer framing on a successful CONNECT. Accept a
    // single explicit zero length for ordinary proxies, but never consume a
    // purported body as tunnel data or let a duplicate length be ambiguous.
    bool length_seen = false;
    for (std::size_t begin = first_line_end + 2; begin + 2 < header.size();) {
        const auto end = header.find("\r\n", begin);
        if (end == std::string_view::npos || end == begin)
            return false;
        const auto line = header.substr(begin, end - begin);
        const auto colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0 ||
            !std::all_of(line.begin(), line.begin() + static_cast<std::ptrdiff_t>(colon),
                         [](unsigned char c) {
                             return (c >= 'A' && c <= 'Z') ||
                                    (c >= 'a' && c <= 'z') ||
                                    (c >= '0' && c <= '9') ||
                                    std::string_view{"!#$%&'*+-.^_`|~"}.find(
                                        static_cast<char>(c)) != std::string_view::npos;
                         }))
            return false;
        for (unsigned char c : line.substr(colon + 1)) {
            if (c != '\t' && (c < 0x20 || c > 0x7e))
                return false;
        }
        const auto name = line.substr(0, colon);
        if (ascii_equal_ignore_case(name, "transfer-encoding"))
            return false;
        if (ascii_equal_ignore_case(name, "content-length")) {
            if (length_seen)
                return false;
            length_seen = true;
            auto value = line.substr(colon + 1);
            while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
                value.remove_prefix(1);
            while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
                value.remove_suffix(1);
            if (value != "0")
                return false;
        }
        begin = end + 2;
    }
    return true;
}

class Operation final : public UpstreamOperation,
                        public std::enable_shared_from_this<Operation> {
  public:
    Operation(tcp::socket& socket, const UpstreamConfig* config, UpstreamRoute route,
              AllowedOrigin origin, std::shared_ptr<CredentialProvider> provider,
              std::function<void(UpstreamError)> completion)
        : socket_(socket), timer_(socket.get_executor()), route_(std::move(route)),
          origin_(std::move(origin)), provider_(std::move(provider)),
          project_id_(config ? config->project_id : std::string{}),
          connect_timeout_(config ? config->connect_timeout : std::chrono::milliseconds{5000}),
          handshake_timeout_(config ? config->handshake_timeout : std::chrono::milliseconds{5000}),
          completion_(std::move(completion)) {}

    ~Operation() override { wipe(outbound_); }

    void start() {
        if (finished_)
            return;
        if (!same_numeric_endpoint(route_.origin, origin_)) {
            finish(UpstreamError::connect_failed);
            return;
        }
        if (!route_.credential_id.empty()) {
            try {
                if (!provider_ ||
                    !(credential_ = provider_->upstream_credential(project_id_,
                                                                  route_.credential_id))) {
                    finish(UpstreamError::credential_unavailable);
                    return;
                }
            } catch (...) {
                finish(UpstreamError::credential_unavailable);
                return;
            }
            if (!safe_auth_component(credential_->username, true) ||
                !safe_auth_component(credential_->password, false)) {
                finish(UpstreamError::credential_unavailable);
                return;
            }
        }
        const auto& target = route_.mode == UpstreamMode::direct ? origin_ : route_.proxy;
        ErrorCode error;
        const auto address = asio::ip::make_address(target.address, error);
        if (error || !address.is_loopback() || target.port == 0) {
            finish(UpstreamError::connect_failed);
            return;
        }
        arm_timer(connect_timeout_);
        auto self = shared_from_this();
        socket_.async_connect(tcp::endpoint(address, target.port),
                              [self](const ErrorCode& connected) {
                                  if (self->finished_)
                                      return;
                                  if (connected) {
                                      self->finish(UpstreamError::connect_failed);
                                      return;
                                  }
                                  if (self->route_.mode == UpstreamMode::direct) {
                                      self->finish(UpstreamError::none);
                                      return;
                                  }
                                  self->arm_timer(self->handshake_timeout_);
                                  if (self->route_.mode == UpstreamMode::http_connect)
                                      self->send_http_connect();
                                  else
                                      self->send_socks_greeting();
                              });
    }

    void cancel() noexcept override {
        if (finished_)
            return;
        finished_ = true;
        ErrorCode ignored;
        try {
            timer_.cancel();
        } catch (...) {
            // The owned session still closes both sockets.
        }
        socket_.cancel(ignored);
        // Asio retains a view into outbound_ until the write handler runs.
        // Keep its allocation intact even after the session cancels us.
        if (!write_pending_)
            wipe(outbound_);
        wipe(http_header_);
        credential_.reset();
        completion_ = {};
    }

  private:
    void arm_timer(std::chrono::milliseconds duration) {
        timer_.expires_after(duration);
        auto self = shared_from_this();
        timer_.async_wait([self](const ErrorCode& error) {
            if (error || self->finished_)
                return;
            ErrorCode ignored;
            self->socket_.cancel(ignored);
            self->finish(UpstreamError::timeout);
        });
    }

    void finish(UpstreamError result) {
        if (finished_)
            return;
        finished_ = true;
        try {
            timer_.cancel();
        } catch (...) {
            // The completion still reports the original handshake outcome.
        }
        if (!write_pending_)
            wipe(outbound_);
        wipe(http_header_);
        credential_.reset();
        auto completion = std::move(completion_);
        if (completion)
            completion(result);
    }

    void send_bytes(std::vector<unsigned char> bytes,
                    std::function<void()> continuation) {
        if (finished_ || write_pending_) {
            wipe(bytes);
            finish(UpstreamError::handshake_failed);
            return;
        }
        wipe(outbound_);
        outbound_ = std::move(bytes);
        write_pending_ = true;
        auto self = shared_from_this();
        try {
            asio::async_write(socket_, asio::buffer(outbound_),
                              [self, continuation = std::move(continuation)](
                                  const ErrorCode& error, std::size_t) {
                                  self->write_pending_ = false;
                                  wipe(self->outbound_);
                                  if (self->finished_)
                                      return;
                                  if (error)
                                      self->finish(UpstreamError::handshake_failed);
                                  else
                                      continuation();
                              });
        } catch (...) {
            write_pending_ = false;
            wipe(outbound_);
            finish(UpstreamError::handshake_failed);
        }
    }

    void read_bytes(std::size_t count, std::function<void()> continuation) {
        if (count > incoming_.size()) {
            finish(UpstreamError::handshake_failed);
            return;
        }
        auto self = shared_from_this();
        asio::async_read(socket_, asio::buffer(incoming_.data(), count),
                         [self, continuation = std::move(continuation)](const ErrorCode& error,
                                                                         std::size_t) {
                             if (self->finished_)
                                 return;
                             if (error)
                                 self->finish(UpstreamError::handshake_failed);
                             else
                                 continuation();
                         });
    }

    void send_http_connect() {
        std::string request = "CONNECT " + authority(origin_) + " HTTP/1.1\r\nHost: " +
                              authority(origin_) + "\r\n";
        if (credential_) {
            std::string clear = credential_->username + ":" + credential_->password;
            std::string encoded(4 * ((clear.size() + 2) / 3), '\0');
            const int length = EVP_EncodeBlock(
                reinterpret_cast<unsigned char*>(encoded.data()),
                reinterpret_cast<const unsigned char*>(clear.data()),
                static_cast<int>(clear.size()));
            wipe(clear);
            if (length < 0) {
                wipe(encoded);
                finish(UpstreamError::credential_unavailable);
                return;
            }
            encoded.resize(static_cast<std::size_t>(length));
            request += "Proxy-Authorization: Basic " + encoded + "\r\n";
            wipe(encoded);
        }
        request += "\r\n";
        std::vector<unsigned char> bytes(request.begin(), request.end());
        wipe(request);
        credential_.reset();
        auto self = shared_from_this();
        send_bytes(std::move(bytes), [self] { self->read_http_header_byte(); });
    }

    void read_http_header_byte() {
        if (http_header_.size() >= max_proxy_header) {
            finish(UpstreamError::handshake_failed);
            return;
        }
        auto self = shared_from_this();
        asio::async_read(socket_, asio::buffer(one_byte_),
                         [self](const ErrorCode& error, std::size_t) {
                             if (self->finished_)
                                 return;
                             if (error) {
                                 self->finish(UpstreamError::handshake_failed);
                                 return;
                             }
                             self->http_header_.push_back(self->one_byte_[0]);
                             if (!self->http_header_.ends_with("\r\n\r\n")) {
                                 self->read_http_header_byte();
                                 return;
                             }
                             const auto line_end = self->http_header_.find("\r\n");
                             const auto line = self->http_header_.substr(0, line_end);
                             const bool printable_line = std::all_of(
                                 line.begin(), line.end(), [](unsigned char c) {
                                     return c >= 0x20 && c <= 0x7e;
                                 });
                             if (!printable_line) {
                                 self->finish(UpstreamError::handshake_failed);
                             } else if (line.starts_with("HTTP/1.1 200 ") ||
                                 line == "HTTP/1.1 200" ||
                                 line.starts_with("HTTP/1.0 200 ") ||
                                 line == "HTTP/1.0 200") {
                                 self->finish(bodyless_connect_response(self->http_header_, line_end)
                                                  ? UpstreamError::none
                                                  : UpstreamError::handshake_failed);
                             } else if (line.starts_with("HTTP/1.1 407 ") ||
                                        line == "HTTP/1.1 407" ||
                                        line.starts_with("HTTP/1.0 407 ") ||
                                        line == "HTTP/1.0 407") {
                                 self->finish(UpstreamError::authentication_failed);
                             } else {
                                 self->finish(UpstreamError::handshake_failed);
                             }
                         });
    }

    void send_socks_greeting() {
        const std::vector<unsigned char> greeting{5, 1,
                                                   static_cast<unsigned char>(credential_ ? 2 : 0)};
        auto self = shared_from_this();
        send_bytes(greeting, [self] {
            self->read_bytes(2, [self] {
                if (self->incoming_[0] != 5) {
                    self->finish(UpstreamError::handshake_failed);
                } else if (self->incoming_[1] == 0 && !self->credential_) {
                    self->send_socks_connect();
                } else if (self->incoming_[1] == 2 && self->credential_) {
                    self->send_socks_auth();
                } else {
                    self->finish(UpstreamError::authentication_failed);
                }
            });
        });
    }

    void send_socks_auth() {
        if (!credential_) {
            finish(UpstreamError::authentication_failed);
            return;
        }
        std::vector<unsigned char> auth;
        auth.reserve(3 + credential_->username.size() + credential_->password.size());
        auth.push_back(1);
        auth.push_back(static_cast<unsigned char>(credential_->username.size()));
        auth.insert(auth.end(), credential_->username.begin(), credential_->username.end());
        auth.push_back(static_cast<unsigned char>(credential_->password.size()));
        auth.insert(auth.end(), credential_->password.begin(), credential_->password.end());
        credential_.reset();
        auto self = shared_from_this();
        send_bytes(std::move(auth), [self] {
            self->read_bytes(2, [self] {
                if (self->incoming_[0] != 1 || self->incoming_[1] != 0)
                    self->finish(UpstreamError::authentication_failed);
                else
                    self->send_socks_connect();
            });
        });
    }

    void send_socks_connect() {
        ErrorCode error;
        const auto address = asio::ip::make_address(origin_.address, error);
        if (error || !address.is_loopback()) {
            finish(UpstreamError::connect_failed);
            return;
        }
        std::vector<unsigned char> request{5, 1, 0,
                                           static_cast<unsigned char>(address.is_v4() ? 1 : 4)};
        if (address.is_v4()) {
            const auto bytes = address.to_v4().to_bytes();
            request.insert(request.end(), bytes.begin(), bytes.end());
        } else {
            const auto bytes = address.to_v6().to_bytes();
            request.insert(request.end(), bytes.begin(), bytes.end());
        }
        request.push_back(static_cast<unsigned char>(origin_.port >> 8));
        request.push_back(static_cast<unsigned char>(origin_.port & 0xff));
        auto self = shared_from_this();
        send_bytes(std::move(request), [self] {
            self->read_bytes(4, [self] {
                if (self->incoming_[0] != 5 || self->incoming_[2] != 0 ||
                    self->incoming_[1] != 0) {
                    self->finish(UpstreamError::handshake_failed);
                    return;
                }
                const auto type = self->incoming_[3];
                if (type == 1)
                    self->read_socks_bound(6);
                else if (type == 4)
                    self->read_socks_bound(18);
                else if (type == 3)
                    self->read_bytes(1, [self] {
                        const auto length = self->incoming_[0];
                        if (length == 0)
                            self->finish(UpstreamError::handshake_failed);
                        else
                            self->read_socks_bound(static_cast<std::size_t>(length) + 2);
                    });
                else
                    self->finish(UpstreamError::handshake_failed);
            });
        });
    }

    void read_socks_bound(std::size_t count) {
        auto self = shared_from_this();
        read_bytes(count, [self] { self->finish(UpstreamError::none); });
    }

    tcp::socket& socket_;
    asio::steady_timer timer_;
    UpstreamRoute route_;
    AllowedOrigin origin_;
    std::shared_ptr<CredentialProvider> provider_;
    std::string project_id_;
    std::chrono::milliseconds connect_timeout_;
    std::chrono::milliseconds handshake_timeout_;
    std::function<void(UpstreamError)> completion_;
    std::optional<UpstreamCredential> credential_;
    std::vector<unsigned char> outbound_;
    bool write_pending_ = false;
    std::array<unsigned char, 260> incoming_{};
    std::array<char, 1> one_byte_{};
    std::string http_header_;
    bool finished_ = false;
};

} // namespace

UpstreamCredential::UpstreamCredential(std::string user, std::string pass)
    : username(std::move(user)), password(std::move(pass)) {}
UpstreamCredential::~UpstreamCredential() noexcept {
    wipe(username);
    wipe(password);
}
UpstreamCredential::UpstreamCredential(UpstreamCredential&& other) noexcept
    : username(std::move(other.username)), password(std::move(other.password)) {}
UpstreamCredential& UpstreamCredential::operator=(UpstreamCredential&& other) noexcept {
    if (this != &other) {
        wipe(username);
        wipe(password);
        username = std::move(other.username);
        password = std::move(other.password);
    }
    return *this;
}

OriginClientIdentity::OriginClientIdentity(std::string certificate_chain, std::string private_key)
    : certificate_chain_pem(std::move(certificate_chain)),
      private_key_pem(std::move(private_key)) {}
OriginClientIdentity::~OriginClientIdentity() noexcept {
    wipe(certificate_chain_pem);
    wipe(private_key_pem);
}
OriginClientIdentity::OriginClientIdentity(OriginClientIdentity&& other) noexcept
    : certificate_chain_pem(std::move(other.certificate_chain_pem)),
      private_key_pem(std::move(other.private_key_pem)) {}
OriginClientIdentity& OriginClientIdentity::operator=(OriginClientIdentity&& other) noexcept {
    if (this != &other) {
        wipe(certificate_chain_pem);
        wipe(private_key_pem);
        certificate_chain_pem = std::move(other.certificate_chain_pem);
        private_key_pem = std::move(other.private_key_pem);
    }
    return *this;
}

bool same_numeric_endpoint(const AllowedOrigin& left, const AllowedOrigin& right) {
    if (left.port == 0 || right.port == 0 || left.port != right.port)
        return false;
    ErrorCode left_error, right_error;
    const auto a = asio::ip::make_address(left.address, left_error);
    const auto b = asio::ip::make_address(right.address, right_error);
    return !left_error && !right_error && a == b;
}

UpstreamConfigError validate_upstream_config(
    const UpstreamConfig& config, const std::shared_ptr<CredentialProvider>& credentials,
    const AllowedOrigin& listener_endpoint) {
    if (config.project_id.empty() || config.generation == 0 || config.routes.size() > max_routes ||
        config.connect_timeout < std::chrono::milliseconds{1} ||
        config.connect_timeout > std::chrono::seconds{60} ||
        config.handshake_timeout < std::chrono::milliseconds{1} ||
        config.handshake_timeout > std::chrono::seconds{60})
        return UpstreamConfigError::invalid;
    for (std::size_t index = 0; index < config.routes.size(); ++index) {
        const auto& route = config.routes[index];
        if (!numeric_loopback(route.origin) || !valid_logical_host(route.logical_host) ||
            (!route.credential_id.empty() && !valid_reference(route.credential_id)) ||
            (!route.client_identity_id.empty() && !valid_reference(route.client_identity_id)) ||
            ((!route.credential_id.empty() || !route.client_identity_id.empty()) && !credentials))
            return UpstreamConfigError::invalid;
        if (route.mode == UpstreamMode::direct) {
            if (!route.proxy.address.empty() || route.proxy.port != 0 ||
                !route.credential_id.empty())
                return UpstreamConfigError::invalid;
        } else if (route.mode == UpstreamMode::http_connect || route.mode == UpstreamMode::socks5) {
            if (!numeric_loopback(route.proxy))
                return UpstreamConfigError::invalid;
            if (same_numeric_endpoint(route.proxy, route.origin) ||
                same_numeric_endpoint(route.proxy, listener_endpoint))
                return UpstreamConfigError::loop_detected;
        } else {
            return UpstreamConfigError::invalid;
        }
        if (same_numeric_endpoint(route.origin, listener_endpoint))
            return UpstreamConfigError::loop_detected;
        for (std::size_t earlier = 0; earlier < index; ++earlier) {
            const auto& prior = config.routes[earlier];
            if (same_numeric_endpoint(prior.origin, route.origin) &&
                ascii_equal_ignore_case(prior.logical_host, route.logical_host))
                return UpstreamConfigError::invalid;
        }
    }
    return UpstreamConfigError::none;
}

UpstreamRoute select_upstream_route(const UpstreamConfig* config,
                                     const AllowedOrigin& authorized_origin,
                                     std::string_view logical_host) {
    UpstreamRoute direct;
    direct.origin = authorized_origin;
    if (!config)
        return direct;
    const UpstreamRoute* fallback = nullptr;
    for (const auto& route : config->routes) {
        if (!same_numeric_endpoint(route.origin, authorized_origin))
            continue;
        if (!route.logical_host.empty() &&
            ascii_equal_ignore_case(route.logical_host, logical_host))
            return route;
        if (route.logical_host.empty())
            fallback = &route;
    }
    return fallback ? *fallback : direct;
}

std::shared_ptr<UpstreamOperation> async_connect_upstream(
    tcp::socket& socket, const UpstreamConfig* config, const UpstreamRoute& route,
    const AllowedOrigin& authorized_origin, std::shared_ptr<CredentialProvider> credentials,
    std::function<void(UpstreamError)> completion) {
    auto operation = std::make_shared<Operation>(socket, config, route, authorized_origin,
                                                 std::move(credentials), std::move(completion));
    // Always complete after the caller has retained the cancellation handle.
    asio::post(socket.get_executor(), [operation] { operation->start(); });
    return operation;
}

bool install_origin_client_identity(SSL* ssl, const OriginClientIdentity& identity) {
    if (!ssl || identity.certificate_chain_pem.empty() || identity.private_key_pem.empty() ||
        identity.certificate_chain_pem.size() > max_identity_pem ||
        identity.private_key_pem.size() > max_identity_pem ||
        identity.certificate_chain_pem.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()) ||
        identity.private_key_pem.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
        return false;
    std::unique_ptr<BIO, decltype(&BIO_free)> certificates(
        BIO_new_mem_buf(identity.certificate_chain_pem.data(),
                        static_cast<int>(identity.certificate_chain_pem.size())), BIO_free);
    std::unique_ptr<BIO, decltype(&BIO_free)> key_buffer(
        BIO_new_mem_buf(identity.private_key_pem.data(),
                        static_cast<int>(identity.private_key_pem.size())), BIO_free);
    if (!certificates || !key_buffer)
        return false;
    std::unique_ptr<X509, decltype(&X509_free)> leaf(
        PEM_read_bio_X509(certificates.get(), nullptr, nullptr, nullptr), X509_free);
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
        PEM_read_bio_PrivateKey(key_buffer.get(), nullptr, refuse_pem_passphrase, nullptr),
        EVP_PKEY_free);
    if (!leaf || !key || SSL_use_certificate(ssl, leaf.get()) != 1 ||
        SSL_use_PrivateKey(ssl, key.get()) != 1 || SSL_check_private_key(ssl) != 1)
        return false;
    for (;;) {
        std::unique_ptr<X509, decltype(&X509_free)> chain(
            PEM_read_bio_X509(certificates.get(), nullptr, nullptr, nullptr), X509_free);
        if (!chain) {
            ERR_clear_error();
            break;
        }
        if (SSL_add1_chain_cert(ssl, chain.get()) != 1)
            return false;
    }
    return true;
}

} // namespace mapp::proxy
