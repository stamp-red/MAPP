#include "admin.hpp"

#include <cerrno>
#include <charconv>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <pthread.h>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

// Nonroot native contract host. The installed package uses mapp_proxyd and
// resolves the fixed mapp-admin group itself; this test injects a GID to
// exercise both authorized peers and deny-before-parse behavior.
int main(int argc, char** argv) {
    if (argc != 4 && argc != 5)
        return 2;
    const std::string_view path(argv[1]);
    const std::string_view gid_text(argv[2]);
    unsigned int group = 0;
    const auto parsed = std::from_chars(gid_text.data(), gid_text.data() + gid_text.size(), group);
    if (parsed.ec != std::errc{} || parsed.ptr != gid_text.data() + gid_text.size() ||
        path.empty() || path.front() != '/')
        return 2;
    sigset_t signals;
    ::sigemptyset(&signals);
    ::sigaddset(&signals, SIGTERM);
    ::sigaddset(&signals, SIGINT);
    if (::pthread_sigmask(SIG_BLOCK, &signals, nullptr) != 0)
        return 2;
    const int directory = ::open(argv[1], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0)
        return 2;
    const int state = argc == 5 ? ::open(argv[4], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
                                : -1;
    if (argc == 5 && state < 0) {
        ::close(directory);
        return 2;
    }
    mapp::service::AdminServer admin(directory, argv[1], static_cast<gid_t>(group), argv[3],
                                     state, argc == 5 ? argv[4] : "");
    const auto result = admin.start();
    if (result != mapp::service::AdminStartError::none) {
        std::cerr << "ADMIN_HOST_ERROR " << mapp::service::admin_error_code(result) << '\n';
        ::close(directory);
        if (state >= 0) ::close(state);
        return 1;
    }
    std::cout << "ADMIN_HOST_READY\n" << std::flush;
    int signal = 0;
    const int waited = ::sigwait(&signals, &signal);
    const bool clean = admin.stop();
    ::close(directory);
    if (state >= 0) ::close(state);
    if (!clean) {
        std::cerr << "ADMIN_HOST_ERROR E_SPOOL_CLEANUP\n";
        return 1;
    }
    if (waited != 0)
        return 1;
    std::cout << "ADMIN_HOST_STOPPED\n" << std::flush;
    return 0;
}
