#pragma once

#include "mapp/proxy/listener.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace mapp::service {
class ClientAuthRegistry;

struct RemoteIngressStatus {
    std::uint16_t loopback_port = 0;
    std::size_t pending_handshakes = 0;
    std::size_t active_bridges = 0;
    std::size_t tls_denials = 0;
    std::size_t identity_denials = 0;
    std::size_t handoff_denials = 0;
    std::size_t capacity_denials = 0;
    std::size_t current_closures = 0;
    std::size_t worker_faults = 0;
};

// Controlled Linux service ingress for one selected project. The installed
// daemon does not expose this until MAP-210 supplies a destination policy.
// TLS admission gives the listener an in-process, server-derived principal;
// client bytes cannot address the internal listener directly.
class RemoteIngress {
  public:
    RemoteIngress(std::shared_ptr<ClientAuthRegistry> registry, proxy::Listener& listener);
    ~RemoteIngress();
    RemoteIngress(const RemoteIngress&) = delete;
    RemoteIngress& operator=(const RemoteIngress&) = delete;

    [[nodiscard]] bool start(std::string project_id, std::uint64_t generation,
                             std::string bind_address = "127.0.0.1",
                             std::uint16_t port = 0);
    [[nodiscard]] std::uint16_t port() const noexcept;
    [[nodiscard]] RemoteIngressStatus status() const noexcept;
    // Called after the durable revocation tombstone. Returns only when every
    // matching outer bridge has closed; backend closure is a separate barrier.
    [[nodiscard]] bool close_client(std::string_view client_id) noexcept;
    void stop() noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace mapp::service
