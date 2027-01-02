#pragma once

#include <functional>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <sys/types.h>
#include "remote_ingress.hpp"

namespace mapp::proxy { class Listener; }
namespace mapp { class LiveHistory; }

namespace mapp::service {
class ClientAuthRegistry;

// The local administrative transport is separate from proxy ingress. The
// caller keeps runtime_directory_fd open for the lifetime of this object.
// The supplied absolute path must name that same validated directory.
// The named group must resolve to the supplied GID and have one unambiguous
// local /etc/group entry. Only directly listed local users are authorized.
// The service starts with no project listener; Start and Stop remain denied
// until later milestones provide authenticated clients and destination policy.
enum class AdminStartError {
    none,
    unsafe_runtime_directory,
    unsafe_socket_path,
    invalid_group,
    entropy_failed,
    socket_failed,
    bind_failed,
    permission_failed,
    listen_failed,
    worker_failed,
    unsafe_state_directory,
};

[[nodiscard]] const char* admin_error_code(AdminStartError error) noexcept;

// Linux AF_UNIX/SOCK_SEQPACKET contract v1. Each request is exactly one packet
// of at most 4096 bytes with six newline-terminated ASCII fields:
// MAPP/1, command_id, operation, project_id, session_generation, argument.
// IDs are 32 lowercase hex digits. The all-zero project ID denotes the
// service-wide Status/SubscribeStatus scope; project commands require a
// nonzero project ID and positive generation. Status/Start/Stop use "-" as
// argument; SubscribeStatus uses <epoch>:<canonical decimal cursor>, where
// epoch is the current 32-character lowercase hexadecimal stream ID from a
// Status result. Every result and event appends that epoch as field 11. A
// previous service process's epoch receives E_CURSOR_GAP on subscription.
// The parser rejects noncanonical spellings, extra fields, CR/NUL and
// oversized packets.
// Every result is a typed MAPP/1 packet; status events contain only projected
// service counters and never headers, bodies, credentials or project data.
// SubscribeStatus is a bounded one-event long poll. The client may issue the
// next request on the same connection after its event or typed timeout result.
// MAPP/2 keeps the same request envelope and adds service-created projects,
// owner-managed project grants, scoped status/history/subscriptions, and a
// one-shot queued-raw command. Its normal result has eight ASCII fields; a
// successful RAW result has an eight-field header followed by an exact binary
// byte count. See docs/guides/linux-service.md for commands and grant checks.
class AdminServer {
  public:
    AdminServer(int runtime_directory_fd, std::string runtime_directory_path, gid_t admin_group,
                std::string admin_group_name, int state_directory_fd = -1,
                std::string state_directory_path = {}, mapp::proxy::Listener* listener = nullptr,
                int prior_schema = 3,
                std::function<bool(std::string_view)> close_remote_client = {},
                std::function<RemoteIngressStatus()> remote_status = {});
    ~AdminServer() noexcept;
    AdminServer(const AdminServer&) = delete;
    AdminServer& operator=(const AdminServer&) = delete;

    [[nodiscard]] AdminStartError start() noexcept;
    [[nodiscard]] bool state_ready() const noexcept;
    // Close public administration before listener drain, retaining project
    // writer leases until stop() after all listener callbacks have ended.
    void stop_ingress() noexcept;
    [[nodiscard]] bool stop() noexcept;
    [[nodiscard]] bool running() const noexcept;
    [[nodiscard]] std::shared_ptr<ClientAuthRegistry> client_auth_registry() const noexcept;
    // The caller must stop the listener before stopping administration. The
    // returned capture shares this server's one project writer and lease.
    [[nodiscard]] std::shared_ptr<mapp::LiveHistory>
    capture_for_project(std::string_view project_id, std::uint64_t generation);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace mapp::service
