#include "mapp/proxy/listener.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <pthread.h>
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

namespace {

// The candidate package writes v1 but can read v2, permitting a tested binary
// rollback after a successful v1 -> v2 upgrade. Unknown future schemas fail
// before any service state is changed.
constexpr int supported_schema_max = 2;
constexpr char schema_name[] = "schema.version";
constexpr char schema_next[] = ".schema.version.next";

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

File directory_from_environment(const char* variable, mode_t expected_mode,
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
    if (!S_ISDIR(info.st_mode) || info.st_uid != ::geteuid() || info.st_gid != ::getegid() ||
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

int prepare_schema(int directory) {
    const int found = read_schema(directory);
    if (found > supported_schema_max)
        throw Failure{"E_SCHEMA_UNSUPPORTED", 0};
    if (found == 0 || (found == 1 && MAPP_SERVICE_WRITE_SCHEMA == 2)) {
        write_schema(directory, MAPP_SERVICE_WRITE_SCHEMA);
        return MAPP_SERVICE_WRITE_SCHEMA;
    }
    return found;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        std::cout << "mapp_proxyd " << MAPP_SERVICE_VERSION
                  << " schema=" << MAPP_SERVICE_WRITE_SCHEMA << '\n';
        return 0;
    }
    // A separately invoked, loopback-only lifecycle probe can exercise the
    // real listener's drain and port release before MAP-206 supplies the
    // authenticated admin Start contract. It never enables forwarding.
    const bool lifecycle_probe = argc == 2 && std::string_view(argv[1]) == "--lifecycle-probe";
    if (argc != 1 && !lifecycle_probe) {
        std::cerr << "MAPP_SERVICE_ERROR E_ARGUMENT\n";
        return 2;
    }
    if (::geteuid() == 0) {
        std::cerr << "MAPP_SERVICE_ERROR E_ROOT\n";
        return 1;
    }

    try {
        sigset_t signals;
        ::sigemptyset(&signals);
        ::sigaddset(&signals, SIGTERM);
        ::sigaddset(&signals, SIGINT);
        if (::pthread_sigmask(SIG_BLOCK, &signals, nullptr) != 0)
            throw Failure{"E_SIGNAL", 0};

        auto state = directory_from_environment("STATE_DIRECTORY", 0700, "E_STATE_DIR");
        auto runtime = directory_from_environment("RUNTIME_DIRECTORY", 0750, "E_RUNTIME_DIR");
        (void)runtime;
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

        const int schema = prepare_schema(state.get());
        mapp::proxy::Listener listener;
        if (listener.status().state != mapp::proxy::ListenerState::stopped)
            throw Failure{"E_LISTENER_STATE", 0};
        if (lifecycle_probe) {
            mapp::proxy::ListenerConfig config;
            config.project_id = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
            config.generation = 1;
            config.bind_address = "127.0.0.1";
            config.port = 0;
            config.connection_limit = 2;
            const auto started = listener.start(config);
            if (!started)
                throw Failure{"E_PROBE_START", 0};
            std::cout << "MAPP_SERVICE_READY schema=" << schema
                      << " listener=probe port=" << started.status.port << '\n'
                      << std::flush;
        } else {
            std::cout << "MAPP_SERVICE_READY schema=" << schema << " listener=stopped\n"
                      << std::flush;
        }

        int signal = 0;
        if (::sigwait(&signals, &signal) != 0)
            throw Failure{"E_SIGNAL", 0};
        const auto outcome = listener.stop(std::chrono::milliseconds(1500));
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
