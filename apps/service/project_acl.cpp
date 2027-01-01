#include "project_acl.hpp"

#include "mapp/project.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace mapp::service {
namespace {
constexpr char registry_name[] = "project-acl.v1";
constexpr char registry_next[] = ".project-acl.v1.next";
constexpr char registry_lock_name[] = ".project-acl.v1.lock";
constexpr std::size_t max_registry = 1024 * 1024;
constexpr std::size_t max_projects = 64;
constexpr std::size_t max_grants_per_project = 256;
constexpr unsigned all_grants = 15;

bool number(std::string_view text, std::uint64_t& value) {
    if (text.empty() || text.size() > 20 || (text.size() > 1 && text.front() == '0'))
        return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

bool write_all(int descriptor, std::string_view data) {
    while (!data.empty()) {
        const auto count = ::write(descriptor, data.data(), data.size());
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        data.remove_prefix(static_cast<std::size_t>(count));
    }
    return true;
}
} // namespace

ProjectAcl::CreatedProject::CreatedProject(std::string value,
                                            std::unique_ptr<mapp::Project> held, int descriptor)
    : id(std::move(value)), writer(std::move(held)), lease(descriptor) {}

ProjectAcl::CreatedProject::CreatedProject(CreatedProject&& other) noexcept
    : id(std::move(other.id)), writer(std::move(other.writer)),
      lease(std::exchange(other.lease, -1)) {}

ProjectAcl::CreatedProject& ProjectAcl::CreatedProject::operator=(CreatedProject&& other) noexcept {
    if (this != &other) {
        writer.reset();
        if (lease >= 0) (void)::close(lease);
        id = std::move(other.id);
        writer = std::move(other.writer);
        lease = std::exchange(other.lease, -1);
    }
    return *this;
}

ProjectAcl::CreatedProject::~CreatedProject() {
    writer.reset();
    if (lease >= 0) (void)::close(lease);
}

int ProjectAcl::CreatedProject::release_lease() noexcept {
    return std::exchange(lease, -1);
}

ProjectAcl::ProjectAcl(int state_directory_fd, std::string state_directory_path)
    : directory_(::fcntl(state_directory_fd, F_DUPFD_CLOEXEC, 3)),
      directory_path_(std::move(state_directory_path)) {
    struct stat held{}, named{};
    ready_ = directory_ >= 0 && !directory_path_.empty() && directory_path_.front() == '/' &&
             ::fstat(directory_, &held) == 0 && ::lstat(directory_path_.c_str(), &named) == 0 &&
             S_ISDIR(held.st_mode) && S_ISDIR(named.st_mode) && held.st_dev == named.st_dev &&
             held.st_ino == named.st_ino && held.st_uid == ::geteuid() &&
             (held.st_mode & 07777) == 0700 &&
             (registry_lease_ = lock_registry()) >= 0 && load();
}

ProjectAcl::~ProjectAcl() {
    if (registry_lease_ >= 0)
        (void)::close(registry_lease_);
    if (directory_ >= 0)
        (void)::close(directory_);
}

bool ProjectAcl::valid_id(std::string_view id) noexcept {
    return id.size() == 32 && id != "00000000000000000000000000000000" &&
           std::all_of(id.begin(), id.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

bool ProjectAcl::valid_basename(std::string_view name) noexcept {
    return !name.empty() && name.size() <= 80 && name.front() != '.' &&
           std::all_of(name.begin(), name.end(), [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
           });
}

bool ProjectAcl::valid_username(std::string_view name) noexcept {
    return !name.empty() && name.size() <= 64 &&
           std::all_of(name.begin(), name.end(), [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
           });
}

ProjectAcl::CreatedProject ProjectAcl::create(uid_t owner, std::string_view owner_name) {
    if (!ready_ || owner == 0 || !valid_username(owner_name) ||
        entries_.size() >= max_projects)
        return {};
    std::array<unsigned char, 16> entropy{};
    std::size_t offset = 0;
    while (offset < entropy.size()) {
        const auto count = ::getrandom(entropy.data() + offset, entropy.size() - offset, 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return {};
        offset += static_cast<std::size_t>(count);
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string basename = "project-";
    for (const auto byte : entropy) {
        basename += hex[byte >> 4];
        basename += hex[byte & 15];
    }
    basename += ".mapp";
    const int descriptor = ::openat(directory_, basename.c_str(),
                                    O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (descriptor < 0)
        return {};
    (void)::close(descriptor);
    std::unique_ptr<mapp::Project> writer;
    std::string id;
    try {
        writer = std::make_unique<mapp::Project>(directory_path_ + '/' + basename,
                                                  mapp::Project::Open::initialize);
        id = writer->id();
    } catch (...) {
        (void)::unlinkat(directory_, basename.c_str(), 0);
        return {};
    }
    std::uint64_t device = 0, inode = 0;
    if (!valid_id(id) || entries_.contains(id) || !file_identity(basename, device, inode)) {
        writer.reset();
        (void)::unlinkat(directory_, basename.c_str(), 0);
        return {};
    }
    auto next = entries_;
    next.emplace(id, Entry{basename, owner, std::string(owner_name), device, inode, {}});
    const int lease = lock_id(id);
    if (lease < 0) {
        writer.reset();
        (void)::unlinkat(directory_, basename.c_str(), 0);
        return {};
    }
    const auto saved = save(next);
    if (saved != SaveOutcome::durable) {
        if (saved == SaveOutcome::uncertain) ready_ = false;
        (void)::close(lease);
        writer.reset();
        // A successful rename with a failed directory fsync may already have
        // published the ACL. Never orphan that possible committed entry.
        if (saved != SaveOutcome::uncertain)
            (void)::unlinkat(directory_, basename.c_str(), 0);
        return {};
    }
    entries_ = std::move(next);
    return {id, std::move(writer), lease};
}

bool ProjectAcl::file_identity(std::string_view basename, std::uint64_t& device,
                               std::uint64_t& inode) const {
    if (directory_ < 0 || !valid_basename(basename))
        return false;
    const std::string name(basename);
    const int descriptor = ::openat(directory_, name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (descriptor < 0)
        return false;
    struct stat info{};
    const bool good = ::fstat(descriptor, &info) == 0 && S_ISREG(info.st_mode) &&
                      info.st_uid == ::geteuid() && (info.st_mode & 07777) == 0600 &&
                      info.st_nlink == 1;
    (void)::close(descriptor);
    if (!good)
        return false;
    device = static_cast<std::uint64_t>(info.st_dev);
    inode = static_cast<std::uint64_t>(info.st_ino);
    return true;
}

bool ProjectAcl::load() {
    if (!recover_stale_next())
        return false;
    const int descriptor = ::openat(directory_, registry_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (descriptor < 0)
        return errno == ENOENT && inventory({});
    struct stat info{};
    if (::fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_uid != ::geteuid() || (info.st_mode & 07777) != 0600 ||
        info.st_nlink != 1 || info.st_size < 11 || info.st_size > static_cast<off_t>(max_registry)) {
        (void)::close(descriptor);
        return false;
    }
    std::string data(static_cast<std::size_t>(info.st_size), '\0');
    std::size_t offset = 0;
    while (offset < data.size()) {
        const auto count = ::read(descriptor, data.data() + offset, data.size() - offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            (void)::close(descriptor);
            return false;
        }
        offset += static_cast<std::size_t>(count);
    }
    (void)::close(descriptor);
    if (!data.starts_with("MAPP-ACL/1\n") || data.back() != '\n')
        return false;
    std::istringstream lines(data.substr(11));
    std::string line;
    std::map<std::string, Entry> parsed;
    while (std::getline(lines, line)) {
        if (line.empty() || line.size() > 256)
            return false;
        std::istringstream fields(line);
        std::string kind, id, first, second, third, fourth, fifth, extra;
        fields >> kind >> id >> first >> second >> third >> fourth >> fifth;
        if (!valid_id(id))
            return false;
        if (kind == "P") {
            if (fields >> extra || !valid_basename(first) || !valid_username(fifth))
                return false;
            std::uint64_t owner = 0, device = 0, inode = 0;
            if (!number(second, owner) || !number(third, device) || !number(fourth, inode) ||
                owner == 0 || owner > std::numeric_limits<uid_t>::max() ||
                parsed.size() >= max_projects ||
                !parsed.emplace(id, Entry{first, static_cast<uid_t>(owner), fifth, device, inode, {}}).second)
                return false;
        } else if (kind == "G") {
            if (!fourth.empty() || !fifth.empty() || fields >> extra ||
                !valid_username(second))
                return false;
            std::uint64_t subject = 0, mask = 0;
            const auto project = parsed.find(id);
            if (project == parsed.end() || !number(first, subject) || !number(third, mask) ||
                subject == 0 || subject > std::numeric_limits<uid_t>::max() ||
                subject == project->second.owner || mask == 0 || mask > all_grants ||
                project->second.grants.size() >= max_grants_per_project ||
                !project->second.grants.emplace(static_cast<uid_t>(subject),
                                                Entry::Grant{second, static_cast<unsigned>(mask)}).second)
                return false;
        } else {
            return false;
        }
    }
    if (!inventory(parsed))
        return false;
    entries_ = std::move(parsed);
    return true;
}

bool ProjectAcl::recover_stale_next() const {
    // The registry lease excludes another writer. A crash before rename can
    // leave this owned temporary file behind and must not disable revocation.
    const int descriptor = ::openat(directory_, registry_next,
                                    O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (descriptor < 0)
        return errno == ENOENT;
    struct stat held{}, named{};
    const bool safe = ::fstat(descriptor, &held) == 0 &&
                      ::fstatat(directory_, registry_next, &named,
                                AT_SYMLINK_NOFOLLOW) == 0 &&
                      S_ISREG(held.st_mode) && S_ISREG(named.st_mode) &&
                      held.st_dev == named.st_dev && held.st_ino == named.st_ino &&
                      held.st_uid == ::geteuid() && (held.st_mode & 07777) == 0600 &&
                      held.st_nlink == 1;
    (void)::close(descriptor);
    if (!safe || ::unlinkat(directory_, registry_next, 0) != 0)
        return false;
    return ::fsync(directory_) == 0;
}

bool ProjectAcl::inventory(const std::map<std::string, Entry>& entries) const {
    // dup() shares the directory offset with the caller. A fresh open file
    // description is required so every restart scans dormant files from zero.
    const int duplicate = ::openat(directory_, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (duplicate < 0)
        return false;
    DIR* stream = ::fdopendir(duplicate);
    if (!stream) {
        (void)::close(duplicate);
        return false;
    }
    bool valid = true;
    for (;;) {
        errno = 0;
        const auto* item = ::readdir(stream);
        if (!item) {
            if (errno != 0)
                valid = false;
            break;
        }
        const std::string_view name(item->d_name);
        if (!name.ends_with(".mapp"))
            continue;
        std::uint64_t device = 0, inode = 0;
        if (!file_identity(name, device, inode)) {
            valid = false;
            break;
        }
        try {
            const auto id = mapp::Project::read_existing_id(directory_path_ + '/' +
                                                             std::string(name));
            const auto found = entries.find(id);
            if (found == entries.end() || found->second.basename != name ||
                found->second.device != device || found->second.inode != inode) {
                valid = false;
                break;
            }
        } catch (...) {
            valid = false;
            break;
        }
    }
    (void)::closedir(stream);
    if (valid) {
        for (const auto& [id, entry] : entries) {
            std::uint64_t device = 0, inode = 0;
            if (!entry.basename.starts_with("project-") || !entry.basename.ends_with(".mapp") ||
                !file_identity(entry.basename, device, inode) ||
                device != entry.device || inode != entry.inode) {
                valid = false;
                break;
            }
        }
    }
    return valid;
}

ProjectAcl::SaveOutcome ProjectAcl::save(const std::map<std::string, Entry>& replacement) const {
    std::string data = "MAPP-ACL/1\n";
    for (const auto& [id, entry] : replacement) {
        data += "P " + id + ' ' + entry.basename + ' ' + std::to_string(entry.owner) + ' ' +
                std::to_string(entry.device) + ' ' + std::to_string(entry.inode) + ' ' +
                entry.owner_name + '\n';
        for (const auto& [uid, grant] : entry.grants)
            data += "G " + id + ' ' + std::to_string(uid) + ' ' + grant.username + ' ' +
                    std::to_string(grant.mask) + '\n';
        if (data.size() > max_registry)
            return SaveOutcome::resource;
    }
    const int descriptor = ::openat(directory_, registry_next,
                                     O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (descriptor < 0)
        return SaveOutcome::failed;
    const bool written = write_all(descriptor, data) && ::fsync(descriptor) == 0;
    (void)::close(descriptor);
    if (!written) {
        (void)::unlinkat(directory_, registry_next, 0);
        return SaveOutcome::failed;
    }
    if (::renameat(directory_, registry_next, directory_, registry_name) != 0) {
        (void)::unlinkat(directory_, registry_next, 0);
        return SaveOutcome::failed;
    }
    // A failed directory fsync is a durability uncertainty. Refuse further
    // mutations in this process rather than claiming a committed ACL update.
    return ::fsync(directory_) == 0 ? SaveOutcome::durable : SaveOutcome::uncertain;
}

bool ProjectAcl::grant(std::string_view id, uid_t actor, std::string_view actor_name,
                       uid_t subject, std::string_view subject_name, ProjectGrant role) {
    const auto found = entries_.find(std::string(id));
    if (!ready_ || found == entries_.end() || !owner(id, actor, actor_name) || subject == 0 ||
        subject == actor || !valid_username(subject_name))
        return false;
    auto next = entries_;
    auto& entry = next.at(std::string(id)).grants[subject];
    if (next.at(std::string(id)).grants.size() > max_grants_per_project)
        return false;
    if (!entry.username.empty() && entry.username != subject_name)
        return false;
    entry.username = subject_name;
    entry.mask |= static_cast<unsigned>(role);
    const auto saved = save(next);
    if (saved != SaveOutcome::durable) {
        if (saved == SaveOutcome::uncertain) ready_ = false;
        return false;
    }
    entries_ = std::move(next);
    return true;
}

bool ProjectAcl::revoke(std::string_view id, uid_t actor, std::string_view actor_name,
                        uid_t subject) {
    const auto found = entries_.find(std::string(id));
    if (!ready_ || found == entries_.end() || !owner(id, actor, actor_name) || subject == actor)
        return false;
    auto next = entries_;
    next.at(std::string(id)).grants.erase(subject);
    const auto saved = save(next);
    if (saved != SaveOutcome::durable) {
        if (saved == SaveOutcome::uncertain) ready_ = false;
        return false;
    }
    entries_ = std::move(next);
    return true;
}

bool ProjectAcl::permits(std::string_view id, uid_t subject, std::string_view subject_name,
                         ProjectGrant role) const {
    const auto found = entries_.find(std::string(id));
    if (!ready_ || found == entries_.end() || !matching_file(id))
        return false;
    if (found->second.owner == subject && found->second.owner_name == subject_name)
        return true;
    const auto grant = found->second.grants.find(subject);
    return grant != found->second.grants.end() &&
           grant->second.username == subject_name &&
           (grant->second.mask & static_cast<unsigned>(role)) != 0;
}

bool ProjectAcl::known(std::string_view id) const {
    return ready_ && entries_.contains(std::string(id)) && matching_file(id);
}

std::vector<std::string> ProjectAcl::ids() const {
    std::vector<std::string> result;
    for (const auto& [id, entry] : entries_)
        result.push_back(id);
    return result;
}

bool ProjectAcl::owner(std::string_view id, uid_t subject,
                        std::string_view subject_name) const {
    const auto found = entries_.find(std::string(id));
    return found != entries_.end() && found->second.owner == subject &&
           found->second.owner_name == subject_name && known(id);
}

bool ProjectAcl::matching_file(std::string_view id) const {
    const auto found = entries_.find(std::string(id));
    if (found == entries_.end())
        return false;
    std::uint64_t device = 0, inode = 0;
    return file_identity(found->second.basename, device, inode) &&
           device == found->second.device && inode == found->second.inode;
}

std::string ProjectAcl::path(std::string_view id) const {
    const auto found = entries_.find(std::string(id));
    return known(id) ? directory_path_ + '/' + found->second.basename : std::string{};
}

int ProjectAcl::acquire_writer(std::string_view id) const {
    if (!known(id))
        return -1;
    return lock_id(id);
}

int ProjectAcl::lock_id(std::string_view id) const {
    if (!valid_id(id) || directory_ < 0)
        return -1;
    const std::string name = ".mapp-id-" + std::string(id) + ".lock";
    const int descriptor = ::openat(directory_, name.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    struct stat info{};
    if (descriptor < 0 || ::fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_uid != ::geteuid() || (info.st_mode & 07777) != 0600 || info.st_nlink != 1 ||
        ::flock(descriptor, LOCK_EX | LOCK_NB) != 0) {
        if (descriptor >= 0)
            (void)::close(descriptor);
        return -1;
    }
    return descriptor;
}

int ProjectAcl::lock_registry() const {
    const int descriptor = ::openat(directory_, registry_lock_name,
                                    O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    struct stat info{};
    if (descriptor < 0 || ::fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_uid != ::geteuid() || (info.st_mode & 07777) != 0600 || info.st_nlink != 1 ||
        ::flock(descriptor, LOCK_EX | LOCK_NB) != 0) {
        if (descriptor >= 0)
            (void)::close(descriptor);
        return -1;
    }
    return descriptor;
}

} // namespace mapp::service
