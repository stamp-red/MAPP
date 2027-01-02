#include "admin.hpp"
#include "client_auth.hpp"
#include "project_acl.hpp"
#include "remote_ingress.hpp"
#include "mapp/live_history.hpp"
#include "mapp/project.hpp"
#include "mapp/proxy/listener.hpp"

#include <algorithm>
#include <charconv>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <optional>
#include <pthread.h>
#include <grp.h>
#include <pwd.h>
#include <string>
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef MAPP_SERVICE_VERSION
#error MAPP_SERVICE_VERSION must be set by CMake
#endif

#ifndef MAPP_SERVICE_WRITE_SCHEMA
#error MAPP_SERVICE_WRITE_SCHEMA must be set by CMake
#endif

#ifndef MAPP_SERVICE_READ_SCHEMA
#error MAPP_SERVICE_READ_SCHEMA must be set by CMake
#endif

namespace {

// Schema 4 requires durable remote-client revocation state. An older binary
// with a lower read ceiling must refuse rather than reopen that state.
constexpr int supported_schema_max = 4;
constexpr char schema_name[] = "schema.version";
constexpr char schema_next[] = ".schema.version.next";

bool canonical_id(std::string_view text) {
    return text.size() == 32 && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool same_directory(int held, const char* installed) {
    struct stat opened{}, named{};
    return ::fstat(held, &opened) == 0 && ::stat(installed, &named) == 0 &&
           S_ISDIR(named.st_mode) && opened.st_dev == named.st_dev &&
           opened.st_ino == named.st_ino;
}

struct Failure {
    const char* code;
    int error_number;
};

[[noreturn]] void fail(const char* code) {
    throw Failure{code, errno};
}

class File {
  public:
    explicit File(int descriptor = -1) : descriptor_(descriptor) {}
    ~File() {
        if (descriptor_ >= 0)
            ::close(descriptor_);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    File(File&& other) noexcept : descriptor_(other.descriptor_) {
        other.descriptor_ = -1;
    }
    [[nodiscard]] int get() const {
        return descriptor_;
    }

  private:
    int descriptor_;
};

std::string private_probe_token(std::string_view path) {
    if (path.empty() || path.front() != '/' || path.find('\0') != std::string_view::npos)
        throw Failure{"E_PROBE_TOKEN", 0};
    File file(::open(std::string(path).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    struct stat details{};
    if (file.get() < 0 || ::fstat(file.get(), &details) != 0 ||
        !S_ISREG(details.st_mode) || details.st_uid != ::geteuid() ||
        (details.st_mode & 07777) != 0600 || details.st_nlink != 1)
        throw Failure{"E_PROBE_TOKEN", 0};
    char bytes[66]{};
    const auto count = ::read(file.get(), bytes, sizeof(bytes));
    if (count != 64 && !(count == 65 && bytes[64] == '\n'))
        throw Failure{"E_PROBE_TOKEN", 0};
    const std::string_view value(bytes, 64);
    if (!std::all_of(value.begin(), value.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        })) throw Failure{"E_PROBE_TOKEN", 0};
    return std::string(value);
}

class RuntimeGroupReset {
  public:
    RuntimeGroupReset(int directory, gid_t original) : directory_(directory), original_(original) {}
    ~RuntimeGroupReset() {
        (void)restore();
    }
    void arm() noexcept {
        changed_ = true;
    }
    [[nodiscard]] bool restore() noexcept {
        if (!changed_)
            return true;
        if (::fchown(directory_, static_cast<uid_t>(-1), original_) != 0)
            return false;
        struct stat restored{};
        if (::fstat(directory_, &restored) != 0 || restored.st_gid != original_)
            return false;
        changed_ = false;
        return true;
    }

  private:
    int directory_;
    gid_t original_;
    bool changed_ = false;
};

File directory_from_environment(const char* variable, mode_t expected_mode, gid_t expected_group,
                                const char* error_code) {
    const char* path = ::getenv(variable);
    if (!path || path[0] != '/' || std::strchr(path, ':'))
        throw Failure{error_code, 0};
    File directory(::open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (directory.get() < 0)
        fail(error_code);
    struct stat info{};
    if (::fstat(directory.get(), &info) != 0)
        fail(error_code);
    if (!S_ISDIR(info.st_mode) || info.st_uid != ::geteuid() || info.st_gid != expected_group ||
        (info.st_mode & 07777) != expected_mode)
        throw Failure{error_code, 0};
    return directory;
}

int read_schema(int directory) {
    File file(::openat(directory, schema_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (file.get() < 0) {
        if (errno == ENOENT)
            return 0;
        fail("E_SCHEMA_READ");
    }
    struct stat info{};
    if (::fstat(file.get(), &info) != 0)
        fail("E_SCHEMA_READ");
    if (!S_ISREG(info.st_mode) || info.st_uid != ::geteuid() || (info.st_mode & 07777) != 0600)
        throw Failure{"E_SCHEMA_UNSAFE", 0};
    char content[16]{};
    const auto length = ::read(file.get(), content, sizeof(content));
    if (length < 0)
        fail("E_SCHEMA_READ");
    if (length != 2 || content[1] != '\n' || content[0] < '1' || content[0] > '9')
        throw Failure{"E_SCHEMA_UNSUPPORTED", 0};
    return content[0] - '0';
}

void write_schema(int directory, int version) {
    File next(::openat(directory, schema_next, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                       0600));
    if (next.get() < 0)
        fail("E_SCHEMA_MIGRATION");
    const char value[] = {static_cast<char>('0' + version), '\n'};
    const auto bytes = ::write(next.get(), value, sizeof(value));
    if (bytes != static_cast<ssize_t>(sizeof(value)) || ::fsync(next.get()) != 0) {
        const int saved = errno;
        ::unlinkat(directory, schema_next, 0);
        throw Failure{"E_SCHEMA_MIGRATION", saved};
    }
    if (::renameat(directory, schema_next, directory, schema_name) != 0) {
        const int saved = errno;
        ::unlinkat(directory, schema_next, 0);
        throw Failure{"E_SCHEMA_MIGRATION", saved};
    }
    if (::fsync(directory) != 0)
        fail("E_SCHEMA_DURABILITY_UNKNOWN");
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        std::cout << "mapp_proxyd " << MAPP_SERVICE_VERSION
                  << " schema=" << MAPP_SERVICE_WRITE_SCHEMA << '\n';
        return 0;
    }
    // Explicit test modes preserve the nonroot lifecycle fixtures. The
    // installed systemd unit passes no flag and always starts local admin.
    const bool lifecycle_probe = argc == 2 && std::string_view(argv[1]) == "--lifecycle-probe";
    const bool lifecycle_only = argc == 2 && std::string_view(argv[1]) == "--lifecycle-only";
    const bool owned_probe = argc == 5 &&
        std::string_view(argv[1]) == "--owned-mtls-probe";
    std::uint16_t owned_origin_port = 0;
    if (owned_probe) {
        const std::string_view text(argv[3]);
        unsigned parsed_port = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), parsed_port);
        if (!canonical_id(argv[2]) || parsed.ec != std::errc{} ||
            parsed.ptr != text.data() + text.size() || parsed_port == 0 ||
            parsed_port > 65535 || (text.size() > 1 && text.front() == '0')) {
            std::cerr << "MAPP_SERVICE_ERROR E_ARGUMENT\n";
            return 2;
        }
        owned_origin_port = static_cast<std::uint16_t>(parsed_port);
    }
    if (argc != 1 && !lifecycle_probe && !lifecycle_only && !owned_probe) {
        std::cerr << "MAPP_SERVICE_ERROR E_ARGUMENT\n";
        return 2;
    }
    if (::geteuid() == 0) {
        std::cerr << "MAPP_SERVICE_ERROR E_ROOT\n";
        return 1;
    }

    try {
        mapp::proxy::ServiceLimits limits;
        if (const char* value = ::getenv("MAPP_RESOURCE_LIMITS")) {
            const auto parsed = mapp::proxy::ServiceLimits::parse(value);
            if (!parsed) throw Failure{"E_RESOURCE_LIMITS", 0};
            limits = *parsed;
        }
        auto budget = std::make_shared<mapp::proxy::ServiceBudget>(limits);
        sigset_t signals;
        ::sigemptyset(&signals);
        ::sigaddset(&signals, SIGTERM);
        ::sigaddset(&signals, SIGINT);
        if (::pthread_sigmask(SIG_BLOCK, &signals, nullptr) != 0)
            throw Failure{"E_SIGNAL", 0};

        const bool installed_mode = !lifecycle_probe && !lifecycle_only && !owned_probe;
        gid_t admin_group_id = 0;
        if (installed_mode) {
            const auto* runtime_name = ::getenv("RUNTIME_DIRECTORY");
            if (!runtime_name || std::string_view(runtime_name) != "/run/mapp")
                throw Failure{"E_ADMIN_RUNTIME", 0};
            const auto* group = ::getgrnam("mapp-admin");
            if (!group)
                throw Failure{"E_ADMIN_IDENTITY", 0};
            admin_group_id = group->gr_gid;
            const auto* account = ::getpwnam("mapp");
            if (!account || admin_group_id == 0 || admin_group_id == account->pw_gid ||
                account->pw_uid != ::geteuid() || account->pw_gid != ::getegid())
                throw Failure{"E_ADMIN_IDENTITY", 0};
        }
        auto state = directory_from_environment("STATE_DIRECTORY", 0700, ::getegid(),
                                                "E_STATE_DIR");
        auto runtime = directory_from_environment("RUNTIME_DIRECTORY", 0750, ::getegid(),
                                                  "E_RUNTIME_DIR");
        if (owned_probe &&
            (same_directory(state.get(), "/var/lib/mapp") ||
             same_directory(runtime.get(), "/run/mapp")))
            throw Failure{"E_PROBE_ENV", 0};
        RuntimeGroupReset runtime_group(runtime.get(), ::getegid());
        if (installed_mode) {
            // systemd owns StateDirectory under the stable primary mapp group.
            // Change only the runtime directory after systemd has finished
            // preparing it, using the process's admin supplementary group.
            if (::fchown(runtime.get(), static_cast<uid_t>(-1), admin_group_id) != 0)
                fail("E_ADMIN_RUNTIME_GROUP");
            runtime_group.arm();
            struct stat admin_runtime{};
            if (::fstat(runtime.get(), &admin_runtime) != 0 ||
                admin_runtime.st_gid != admin_group_id)
                throw Failure{"E_ADMIN_RUNTIME_GROUP", 0};
        }
        const std::string runtime_path(::getenv("RUNTIME_DIRECTORY"));
        File lock(
            ::openat(state.get(), "service.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (lock.get() < 0)
            fail("E_LOCK_OPEN");
        struct stat lock_info{};
        if (::fstat(lock.get(), &lock_info) != 0 || !S_ISREG(lock_info.st_mode) ||
            lock_info.st_uid != ::geteuid() || (lock_info.st_mode & 07777) != 0600)
            throw Failure{"E_LOCK_UNSAFE", 0};
        if (::flock(lock.get(), LOCK_EX | LOCK_NB) != 0)
            fail("E_LOCK_BUSY");

        const int old_schema = read_schema(state.get());
        if (old_schema > supported_schema_max ||
            old_schema > MAPP_SERVICE_READ_SCHEMA)
            throw Failure{"E_SCHEMA_UNSUPPORTED", 0};
        mapp::proxy::Listener listener(budget);
        if (listener.status().state != mapp::proxy::ListenerState::stopped)
            throw Failure{"E_LISTENER_STATE", 0};
        std::unique_ptr<mapp::service::AdminServer> admin;
        std::unique_ptr<mapp::service::ProjectAcl> probe_acl;
        std::shared_ptr<mapp::service::ClientAuthRegistry> probe_clients;
        std::unique_ptr<mapp::service::RemoteIngress> remote_ingress;
        std::optional<File> probe_lease;
        std::unique_ptr<mapp::Project> probe_writer;
        std::shared_ptr<mapp::LiveHistory> probe_history;
        if (installed_mode) {
            // The installed service uses only its reviewed systemd runtime
            // directory and account. Its primary group remains mapp so
            // systemd leaves private StateDirectory ownership unchanged.
            admin = std::make_unique<mapp::service::AdminServer>(
                runtime.get(), runtime_path, admin_group_id, "mapp-admin", state.get(),
                ::getenv("STATE_DIRECTORY"), &listener, old_schema,
                [&remote_ingress](std::string_view client_id) {
                    return !remote_ingress || remote_ingress->close_client(client_id);
                },
                [&remote_ingress] {
                    return remote_ingress ? remote_ingress->status()
                                          : mapp::service::RemoteIngressStatus{};
                });
            if (!admin->state_ready())
                throw Failure{"E_STATE_DIR", 0};
            // Normal installed Start remains denied until MAP-210 supplies a
            // reviewed destination policy. The ingress object is still owned
            // by this executable for live revocation/stop ordering.
            remote_ingress = std::make_unique<mapp::service::RemoteIngress>(
                admin->client_auth_registry(), listener);
        } else {
            probe_acl = std::make_unique<mapp::service::ProjectAcl>(
                state.get(), ::getenv("STATE_DIRECTORY"), runtime.get(), budget);
            if (!probe_acl->ready())
                throw Failure{"E_STATE_DIR", 0};
            probe_clients = std::make_shared<mapp::service::ClientAuthRegistry>(
                state.get(), old_schema);
            if (!probe_clients->ready()) throw Failure{"E_STATE_DIR", 0};
        }
        // The ACL migration has durably published its new layout before the
        // schema is advanced. No admin socket can accept a command yet.
        if (old_schema < MAPP_SERVICE_WRITE_SCHEMA)
            write_schema(state.get(), MAPP_SERVICE_WRITE_SCHEMA);
        const int schema = std::max(old_schema, MAPP_SERVICE_WRITE_SCHEMA);
        if (installed_mode) {
            const auto error = admin->start();
            if (error != mapp::service::AdminStartError::none)
                throw Failure{mapp::service::admin_error_code(error), 0};
        }
        if (owned_probe) {
            const std::string project_id(argv[2]);
            const auto project_path = probe_acl->path(project_id);
            if (project_path.empty()) throw Failure{"E_PROBE_PROJECT", 0};
            const int lease = probe_acl->acquire_writer(project_id);
            if (lease < 0) throw Failure{"E_PROBE_WRITER", 0};
            probe_lease.emplace(lease);
            probe_writer = std::make_unique<mapp::Project>(
                project_path, mapp::Project::Open::existing);
            if (probe_writer->id() != project_id)
                throw Failure{"E_PROBE_PROJECT", 0};
            const auto bearer = private_probe_token(argv[4]);
            mapp::proxy::ListenerConfig config;
            config.project_id = project_id;
            config.generation = probe_writer->reserve_live_generation();
            config.bind_address = "127.0.0.1";
            config.service_internal_only = true;
            config.port = 0;
            config.connection_limit = (std::min)(std::size_t{8}, limits.connections);
            config.idle_timeout = limits.idle;
            config.intercept_timeout = limits.intercept;
            config.intercept_queue_limit = limits.queued;
            mapp::proxy::AccessConfig access;
            access.project_id = project_id;
            access.generation = config.generation;
            access.bearer_token = bearer;
            access.origins.push_back({"127.0.0.1", owned_origin_port});
            config.forwarding_access = std::move(access);
            mapp::proxy::ScopeConfig scope;
            scope.project_id = project_id;
            scope.generation = config.generation;
            config.scope = scope;
            probe_history = std::make_shared<mapp::LiveHistory>(*probe_writer, config.generation);
            config.capture = probe_history;
            if (!listener.start(config)) throw Failure{"E_PROBE_START", 0};
            remote_ingress = std::make_unique<mapp::service::RemoteIngress>(
                probe_clients, listener);
            if (!remote_ingress->start(project_id, config.generation))
                throw Failure{"E_PROBE_TLS", 0};
            std::cout << "MAPP_SERVICE_READY schema=" << schema
                      << " listener=owned-loopback port=" << remote_ingress->port()
                      << " admin=disabled\n" << std::flush;
        } else if (lifecycle_probe) {
            mapp::proxy::ListenerConfig config;
            config.project_id = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
            config.generation = 1;
            config.bind_address = "127.0.0.1";
            config.port = 0;
            config.connection_limit = 2;
            config.idle_timeout = limits.idle;
            config.intercept_timeout = limits.intercept;
            config.intercept_queue_limit = limits.queued;
            const auto started = listener.start(config);
            if (!started)
                throw Failure{"E_PROBE_START", 0};
            std::cout << "MAPP_SERVICE_READY schema=" << schema
                      << " listener=probe port=" << started.status.port << '\n'
                      << std::flush;
        } else {
            std::cout << "MAPP_SERVICE_READY schema=" << schema << " listener=stopped";
            if (admin)
                std::cout << " admin=ready";
            std::cout << '\n' << std::flush;
        }

        int signal = 0;
        if (::sigwait(&signals, &signal) != 0)
            throw Failure{"E_SIGNAL", 0};
        if (admin)
            admin->stop_ingress();
        if (remote_ingress) remote_ingress->stop();
        const auto outcome = listener.stop(lifecycle_probe ? std::chrono::milliseconds(1500)
                                                            : limits.drain);
        const bool admin_clean = !admin || admin->stop();
        if (!runtime_group.restore())
            fail("E_ADMIN_RUNTIME_GROUP_RESTORE");
        if (!admin_clean)
            throw Failure{"E_SPOOL_CLEANUP", 0};
        if (outcome == mapp::proxy::StopOutcome::forced) {
            std::cerr << "MAPP_SERVICE_ERROR E_DRAIN_FORCED\n";
            return 1;
        }
        std::cout << "MAPP_SERVICE_STOP listener=stopped\n";
        return 0;
    } catch (const Failure& error) {
        std::cerr << "MAPP_SERVICE_ERROR " << error.code;
        if (error.error_number != 0)
            std::cerr << " errno=" << error.error_number;
        std::cerr << '\n';
        return 1;
    } catch (...) {
        std::cerr << "MAPP_SERVICE_ERROR E_INTERNAL\n";
        return 1;
    }
}
