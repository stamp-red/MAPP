#pragma once

#include "mapp/proxy/upstream.hpp"

#include <boost/asio/ip/tcp.hpp>
#include <openssl/ssl.h>

#include <functional>
#include <memory>

namespace mapp::proxy {

enum class UpstreamConfigError { none, invalid, loop_detected };

[[nodiscard]] UpstreamConfigError validate_upstream_config(
    const UpstreamConfig& config, const std::shared_ptr<CredentialProvider>& credentials,
    const AllowedOrigin& listener_endpoint);
[[nodiscard]] UpstreamRoute select_upstream_route(const UpstreamConfig* config,
                                                   const AllowedOrigin& authorized_origin,
                                                   std::string_view logical_host);
[[nodiscard]] bool same_numeric_endpoint(const AllowedOrigin& left,
                                         const AllowedOrigin& right);

class UpstreamOperation {
  public:
    virtual ~UpstreamOperation() = default;
    virtual void cancel() noexcept = 0;
};

// The supplied socket is owned by the calling client session. Success means
// the direct connection or complete proxy tunnel is ready for origin bytes.
[[nodiscard]] std::shared_ptr<UpstreamOperation> async_connect_upstream(
    boost::asio::ip::tcp::socket& socket, const UpstreamConfig* config,
    const UpstreamRoute& route, const AllowedOrigin& authorized_origin,
    std::shared_ptr<CredentialProvider> credentials,
    std::function<void(UpstreamError)> completion);

// Installs a client certificate only on this SSL connection. The shared origin
// trust context stays unchanged for other routes and projects.
[[nodiscard]] bool install_origin_client_identity(SSL* ssl,
                                                   const OriginClientIdentity& identity);

} // namespace mapp::proxy
