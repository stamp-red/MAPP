#include "project_acl.hpp"

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using mapp::service::ProjectAcl;
using mapp::service::ProjectGrant;

void need(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

int child(int argc, char** argv) {
    if (argc != 6)
        return 2;
    const int directory = ::open(argv[2], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0)
        return 2;
    const auto lock_name = std::string(".mapp-id-") + argv[3] + ".lock";
    const int lease = ::openat(directory, lock_name.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    const bool lock_held = lease >= 0 && ::flock(lease, LOCK_EX | LOCK_NB) == 0;
    ::close(directory);
    bool project_busy = false;
    try {
        mapp::Project writer(argv[5], mapp::Project::Open::existing);
    } catch (const mapp::ProjectWriterBusy&) {
        project_busy = true;
    }
    const bool blocked = std::string(argv[4]) == "blocked";
    if (lease >= 0)
        ::close(lease);
    return blocked ? (!lock_held && project_busy ? 0 : 4)
                   : (lock_held && !project_busy ? 0 : 5);
}

void probe(const char* executable, const std::string& directory,
           const std::string& id, const std::string& file, const char* expected) {
    const auto pid = ::fork();
    need(pid >= 0, "fork writer probe");
    if (pid == 0) {
        ::execl(executable, executable, "--probe", directory.c_str(), id.c_str(),
                expected, file.c_str(), static_cast<char*>(nullptr));
        ::_exit(99);
    }
    int status = 0;
    need(::waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
         "cross-process ID and SQLite writer lease");
}

void probe_registry(const char* executable, const std::string& directory, bool blocked) {
    const auto pid = ::fork();
    need(pid >= 0, "fork registry probe");
    if (pid == 0) {
        ::execl(executable, executable, "--registry-probe", directory.c_str(),
                blocked ? "blocked" : "free", static_cast<char*>(nullptr));
        ::_exit(99);
    }
    int status = 0;
    need(::waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
         "registry denies concurrent service process and permits restart");
}
} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string(argv[1]) == "--probe")
        return child(argc, argv);
    if (argc == 4 && std::string(argv[1]) == "--registry-probe") {
        const int directory = ::open(argv[2], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (directory < 0) return 2;
        ProjectAcl acl(directory, argv[2]);
        ::close(directory);
        return acl.ready() == (std::string(argv[3]) == "free") ? 0 : 3;
    }
    try {
        const char* temporary = ::getenv("TMPDIR");
        const auto root = std::string(temporary ? temporary : "/tmp") +
                          "/mapp-acl-XXXXXX";
        std::string name = root;
        need(::mkdtemp(name.data()) != nullptr, "create owned temporary state");
        const int directory = ::open(name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        need(directory >= 0, "open owned temporary state");
        std::string id;
        std::string project_file;
        {
            ProjectAcl acl(directory, name);
            need(acl.ready(), "private registry ready");
            probe_registry(argv[0], name, true);
            auto created = acl.create(10001, "alpha");
            id = created.id;
            need(ProjectAcl::valid_id(id) && created.writer != nullptr,
                 "service-created project is canonical and writer-held");
            project_file = acl.path(id);
            need(acl.permits(id, 10001, "alpha", ProjectGrant::read) &&
                     acl.permits(id, 10001, "alpha", ProjectGrant::operate) &&
                     !acl.permits(id, 10001, "replacement", ProjectGrant::read),
                 "owner is bound to UID and local name");
            need(!acl.permits(id, 10002, "beta", ProjectGrant::read),
                 "ungranted controller denied");
            need(acl.grant(id, 10001, "alpha", 10002, "beta", ProjectGrant::read),
                 "persist reader grant");
            need(acl.permits(id, 10002, "beta", ProjectGrant::read) &&
                     !acl.permits(id, 10002, "beta", ProjectGrant::edit) &&
                     !acl.permits(id, 10002, "replacement", ProjectGrant::read),
                 "reader grant is narrow and identity-bound");
            need(acl.grant(id, 10001, "alpha", 10002, "beta", ProjectGrant::edit),
                 "add independent editor grant");
            need(acl.permits(id, 10002, "beta", ProjectGrant::edit), "editor grant applied");
            need(acl.revoke(id, 10001, "alpha", 10002) &&
                     !acl.permits(id, 10002, "beta", ProjectGrant::read) &&
                     !acl.permits(id, 10002, "beta", ProjectGrant::edit),
                 "revocation invalidates all grants immediately");
            mapp::Project detached_a(project_file, mapp::Project::Open::read_only);
            mapp::Project detached_b(project_file, mapp::Project::Open::read_only);
            need(detached_a.id() == id && detached_b.id() == id,
                 "two detached readers coexist with writer");
            need(created.lease >= 0 && acl.acquire_writer(id) < 0,
                 "new project holds its ID lease before publication");
            probe(argv[0], name, id, project_file, "blocked");
            created.writer.reset();
            ::close(created.release_lease());
            probe(argv[0], name, id, project_file, "free");
        }
        const auto stale = name + "/.project-acl.v1.next";
        const int interrupted = ::open(stale.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
                                       0600);
        need(interrupted >= 0 && ::write(interrupted, "fictional", 9) == 9,
             "simulate interrupted registry write");
        ::close(interrupted);
        probe_registry(argv[0], name, false);
        need(!std::filesystem::exists(stale), "safe stale ACL temp removed on restart");
        {
            ProjectAcl reopened(directory, name);
            need(reopened.ready() && reopened.owner(id, 10001, "alpha") &&
                     !reopened.permits(id, 10002, "beta", ProjectGrant::read),
                 "owner and revoked grant persist across restart");
            need(reopened.grant(id, 10001, "alpha", 10002, "beta", ProjectGrant::read) &&
                     reopened.revoke(id, 10001, "alpha", 10002),
                 "grant and emergency revocation work after stale temp recovery");
        }
        std::filesystem::create_symlink(project_file, stale);
        {
            ProjectAcl unsafe(directory, name);
            need(!unsafe.ready(), "unsafe stale ACL temp fails closed");
        }
        std::filesystem::remove(stale);
        const auto duplicate = name + "/project-duplicate.mapp";
        std::filesystem::copy_file(project_file, duplicate);
        std::filesystem::permissions(duplicate, std::filesystem::perms::owner_read |
                                                   std::filesystem::perms::owner_write);
        {
            ProjectAcl rejected(directory, name);
            need(!rejected.ready(), "dormant duplicate ID at another path fails closed");
        }
        std::filesystem::remove(duplicate);
        probe_registry(argv[0], name, false);
        ::close(directory);
        std::filesystem::remove_all(name);
        std::cout << "project ACL, restart, revocation, detached readers, duplicate ID and "
                     "cross-process leases passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
