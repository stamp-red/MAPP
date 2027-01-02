#pragma once

#include "mapp/proxy/listener.hpp"

#include <chrono>
#include <filesystem>
#include <stop_token>
#include <string>

namespace mapp::proxy {

struct ReplayWireResult {
    enum class Error { none, cancelled, refused, trust_failed, timeout, transport,
                       unsupported_protocol } error = Error::transport;
    int status = 0;
};

// Sends one already confirmed, bounded request through the existing local
// listener. The listener, not this client, authorizes the one-use permit and
// records the linked exchange before any origin application byte.
[[nodiscard]] ReplayWireResult send_replay_wire(
    const ReplayPermit& permit, std::string body, std::string_view bind_address,
    std::uint16_t port, const std::filesystem::path& inspection_ca,
    std::chrono::milliseconds timeout, std::stop_token stop = {});

} // namespace mapp::proxy
