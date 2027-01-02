#include "project_acl.hpp"
#include "mapp/proxy/listener.hpp"

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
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
            need(acl.permits_pinned(id, 10001, "alpha", ProjectGrant::operate,
                                    *created.writer) &&
                     acl.owner_pinned(id, 10001, "alpha", *created.writer) &&
                     !acl.permits_pinned(id, 10002, "beta", ProjectGrant::read,
                                         *created.writer),
                 "active writer retains exact project grant boundaries");
            need(acl.grant(id, 10001, "alpha", 10002, "beta", ProjectGrant::read,
                           created.writer.get()) &&
                     acl.permits_pinned(id, 10002, "beta", ProjectGrant::read,
                                        *created.writer),
                 "owner grants a real reader while its writer is active");
            need(acl.revoke(id, 10001, "alpha", 10002, created.writer.get()) &&
                     !acl.permits_pinned(id, 10002, "beta", ProjectGrant::read,
                                         *created.writer),
                 "active owner revoke removes the real reader grant");
            const auto held_file = project_file + ".held";
            std::filesystem::rename(project_file, held_file);
            std::filesystem::copy_file(held_file, project_file);
            std::filesystem::permissions(project_file,
                std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
            need(!acl.permits_pinned(id, 10001, "alpha", ProjectGrant::operate,
                                     *created.writer) &&
                     !acl.owner_pinned(id, 10001, "alpha", *created.writer),
                 "replaced project inode denies active writer grant replay");
            std::filesystem::remove(project_file);
            std::filesystem::rename(held_file, project_file);
            need(acl.permits_pinned(id, 10001, "alpha", ProjectGrant::operate,
                                    *created.writer),
                 "restored original inode permits validated writer");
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
        // A prior 0.3 service has random root filenames in an ACL v1 registry.
        // Simulate a crash after moving one file but before publishing ACL v2.
        std::string legacy = std::string(temporary ? temporary : "/tmp") +
                             "/mapp-acl-upgrade-XXXXXX";
        need(::mkdtemp(legacy.data()) != nullptr, "create legacy state");
        std::string registry = "MAPP-ACL/1\n";
        std::string first_id, second_id;
        for (int index = 0; index < 2; ++index) {
            const auto basename = "project-legacy-" + std::to_string(index) + ".mapp";
            const auto file = legacy + '/' + basename;
            {
                mapp::Project writer(file);
                if (index == 0) first_id = writer.id();
                else second_id = writer.id();
            }
            need(::chmod(file.c_str(), 0600) == 0, "private legacy SQLite");
            struct stat info{};
            need(::stat(file.c_str(), &info) == 0, "legacy inode");
            const auto project_id = index == 0 ? first_id : second_id;
            registry += "P " + project_id + ' ' + basename + " 10001 " +
                        std::to_string(info.st_dev) + ' ' + std::to_string(info.st_ino) +
                        " alpha\n";
            registry += "G " + project_id + " 10002 beta 1\n";
            if (index == 0) {
                need(::mkdir((legacy + "/projects").c_str(), 0700) == 0 &&
                         ::mkdir((legacy + "/projects/" + project_id).c_str(), 0700) == 0,
                     "partial migration directories");
                std::filesystem::rename(file, legacy + "/projects/" + project_id +
                                              "/project.mapp");
            } else {
                need(::mkdir((legacy + "/projects/" + project_id).c_str(), 0700) == 0,
                     "crash after creating the second destination directory");
            }
        }
        const auto registry_file = legacy + "/project-acl.v1";
        const int fixture = ::open(registry_file.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        need(fixture >= 0 && ::write(fixture, registry.data(), registry.size()) ==
                              static_cast<ssize_t>(registry.size()), "legacy ACL fixture");
        ::close(fixture);
        const int legacy_fd = ::open(legacy.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        need(legacy_fd >= 0, "open legacy state");
        need(::mkdir((legacy + "/trust").c_str(), 0700) == 0,
             "legacy trust directory fixture");
        const auto bad_upgrade = legacy + "/trust/unsafe-link";
        std::filesystem::create_symlink(registry_file, bad_upgrade);
        {
            ProjectAcl refused(legacy_fd, legacy);
            std::ifstream still_v1(registry_file);
            std::string unchanged;
            std::getline(still_v1, unchanged);
            need(!refused.ready() && unchanged == "MAPP-ACL/1" &&
                     std::filesystem::exists(legacy + "/project-legacy-1.mapp"),
                 "unsafe trust preflight leaves legacy ACL and remaining file unmoved");
        }
        std::filesystem::remove(bad_upgrade);
        {
            ProjectAcl upgraded(legacy_fd, legacy);
            need(upgraded.ready() && upgraded.permits(first_id, 10002, "beta", ProjectGrant::read) &&
                     upgraded.permits(second_id, 10002, "beta", ProjectGrant::read),
                 "partial v1 move resumes with grants");
            for (const auto& project_id : {first_id, second_id}) {
                const auto file = upgraded.path(project_id);
                need(std::filesystem::exists(file) &&
                         std::filesystem::path(file).parent_path().filename() == project_id,
                     "service project migrated into private ID directory");
            }
        }
        std::ifstream published(registry_file);
        std::string header;
        std::getline(published, header);
        need(header == "MAPP-ACL/2", "new ACL format published after all files moved");
        {
            ProjectAcl restarted(legacy_fd, legacy);
            need(restarted.ready() && restarted.owner(first_id, 10001, "alpha"),
                 "v2 registry reopens after restart");
        }
        const auto runtime = legacy + "/run";
        need(::mkdir(runtime.c_str(), 0750) == 0, "runtime fixture");
        const int runtime_fd = ::open(runtime.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        need(runtime_fd >= 0, "open runtime fixture");
        using Result = ProjectAcl::SpoolResult;
        std::string spool_name;
        {
            mapp::proxy::ServiceLimits limits;
            limits.retained_bytes = 16;
            limits.spool_bytes = 24;
            auto budget = std::make_shared<mapp::proxy::ServiceBudget>(limits);
            ProjectAcl running(legacy_fd, legacy, runtime_fd, budget);
            need(running.ready(), "runtime project directories ready");
            const auto body = std::string(16, 'x');
            need(running.create_spool(first_id, body + "!", spool_name) == Result::body_limit &&
                     spool_name.empty(), "oversized directional body refused");
            need(running.create_spool(first_id, body, spool_name) == Result::saved &&
                     std::filesystem::file_size(runtime + "/projects/" + first_id + '/' +
                                                spool_name) == 16,
                 "one complete bounded range");
            need(running.create_spool(first_id, "12345678", spool_name) == Result::saved &&
                     running.create_spool(first_id, "!", spool_name) == Result::spool_limit &&
                     spool_name.empty(), "no partial spool past project byte limit");
            need(running.create_spool(second_id, body, spool_name) == Result::saved &&
                     running.create_spool(second_id, "abcdefgh", spool_name) == Result::saved,
                 "A cannot use B's reserved 24 bytes");
            need(!budget->reserve(std::string(32, '9')), "both partitions occupied");
            mapp::proxy::ListenerStatus status;
            status.project_id = first_id;
            status.capture_admission_failures = 5;
            status.transfer_failures = 3;
            status.capture_gaps = 2;
            const auto report = running.resource_status(first_id, status);
            need(report.find("spooled=24,admission_failures=5,transfer_failures=3,capture_gaps=2")
                     != std::string::npos &&
                     report.find("body_refusals=1,spool_refusals=1") != std::string::npos &&
                     running.resource_status(second_id, status).find("spooled=24,admission_failures=0")
                         != std::string::npos, "resource diagnostics are scoped by project");
            need(running.cleanup_runtime_spools() &&
                     std::filesystem::is_empty(runtime + "/projects/" + first_id) &&
                     std::filesystem::is_empty(runtime + "/projects/" + second_id) &&
                     budget->reserve(std::string(32, '9')), "stop cleans both reservations");
            for (int index = 0; index < 64; ++index)
                need(running.create_spool(first_id, "", spool_name) == Result::saved,
                     "up to 64 private spools allowed");
            need(running.create_spool(first_id, "", spool_name) == Result::spool_limit &&
                     spool_name.empty(), "a 65th spool cannot brick restart");
        }
        {
            ProjectAcl recovered(legacy_fd, legacy, runtime_fd);
            need(recovered.ready() &&
                     std::filesystem::is_empty(runtime + "/projects/" + first_id),
                 "restart removes all 64 owned transient spools");
            std::string oversized_name;
            need(recovered.create_spool(first_id, "", oversized_name) == Result::saved,
                 "create interrupted spool fixture");
            const auto path = runtime + "/projects/" + first_id + '/' + oversized_name;
            const int oversized = ::open(path.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
            need(oversized >= 0 && ::ftruncate(oversized, 257LL * 1024 * 1024) == 0,
                 "sparse interrupted spool exceeds live capture limit");
            ::close(oversized);
        }
        {
            ProjectAcl recovered(legacy_fd, legacy, runtime_fd);
            need(recovered.ready() &&
                     std::filesystem::is_empty(runtime + "/projects/" + first_id),
                 "restart removes verified oversized transient spool");
        }
        const auto unrelated = runtime + "/projects/" + first_id + "/user-source.txt";
        { std::ofstream output(unrelated); output << "fictional-source"; }
        need(::chmod(unrelated.c_str(), 0600) == 0, "private unknown runtime source");
        {
            ProjectAcl guarded(legacy_fd, legacy, runtime_fd);
            need(!guarded.ready() && std::filesystem::exists(unrelated),
                 "unknown runtime file fails closed without deletion");
        }
        std::filesystem::remove(unrelated);
        const auto unknown_id = first_id == std::string(32, 'e') ? std::string(32, 'f')
                                                              : std::string(32, 'e');
        const auto unknown_runtime = runtime + "/projects/" + unknown_id;
        need(::mkdir(unknown_runtime.c_str(), 0700) == 0, "unknown runtime project fixture");
        {
            ProjectAcl guarded(legacy_fd, legacy, runtime_fd);
            need(!guarded.ready() && std::filesystem::exists(unknown_runtime),
                 "unknown runtime project fails closed without deletion");
        }
        std::filesystem::remove(unknown_runtime);
        const auto unsafe_trust = legacy + "/trust/client-auth/linked-key";
        std::filesystem::create_symlink(registry_file, unsafe_trust);
        {
            ProjectAcl guarded(legacy_fd, legacy, runtime_fd);
            need(!guarded.ready(), "trust symlink fails closed");
        }
        std::filesystem::remove(unsafe_trust);
        ::close(runtime_fd);
        ::close(legacy_fd);
        std::filesystem::remove_all(legacy);
        std::cout << "project ACL, restart, revocation, detached readers, duplicate ID and "
                     "cross-process leases passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
