#include "project_acl.hpp"

#include "mapp/project.hpp"
#include "mapp/proxy/listener.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <mutex>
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

// A closed list of numeric fields keeps paths and request data out of both
// the status packet and the validated on-disk diagnostic.
constexpr std::array resource_keys{
    "projects", "connections", "streams", "queued", "header_bytes", "retained_bytes",
    "spool_bytes", "idle_ms", "intercept_ms", "drain_ms", "active_connections",
    "active_streams", "pending", "spooled", "admission_failures", "transfer_failures",
    "capture_gaps", "connection_refusals", "stream_refusals", "queue_refusals",
    "header_refusals", "body_refusals", "spool_refusals", "spool_failures",
    "idle_expiries", "intercept_expiries", "forced_drains"};

bool valid_diagnostic(std::string_view text, std::string_view id) {
    const bool legacy = text.starts_with("MAPP-DIAG/1\n");
    const auto prefix = std::string(legacy ? "MAPP-DIAG/1\n" : "MAPP-DIAG/2\n") +
                        "project=" + std::string(id) + "\npolicy_revision=";
    if (!text.starts_with(prefix) || !text.ends_with('\n')) return false;
    text.remove_prefix(prefix.size());
    const auto end = text.find('\n');
    std::uint64_t value = 0;
    if (end == text.npos || !number(text.substr(0, end), value) || !value) return false;
    text.remove_prefix(end + 1);
    if (legacy) return text.empty();
    for (std::size_t i = 0; i < resource_keys.size(); ++i) {
        const auto label = std::string(resource_keys[i]) + '=';
        if (!text.starts_with(label)) return false;
        text.remove_prefix(label.size());
        const auto delimiter = text.find_first_of(",\n");
        if (delimiter == text.npos || !number(text.substr(0, delimiter), value) ||
            text[delimiter] != (i + 1 == resource_keys.size() ? '\n' : ',')) return false;
        text.remove_prefix(delimiter + 1);
    }
    return text.empty();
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

std::string random_name(std::string_view prefix, std::string_view suffix) {
    std::array<unsigned char, 16> entropy{};
    std::size_t offset = 0;
    while (offset < entropy.size()) {
        const auto count = ::getrandom(entropy.data() + offset, entropy.size() - offset, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return {};
        offset += static_cast<std::size_t>(count);
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string name(prefix);
    for (const auto byte : entropy) {
        name += hex[byte >> 4];
        name += hex[byte & 15];
    }
    name += suffix;
    return name;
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

ProjectAcl::ProjectAcl(int state_directory_fd, std::string state_directory_path,
                       int runtime_directory_fd, std::shared_ptr<proxy::ServiceBudget> budget)
    : directory_(::fcntl(state_directory_fd, F_DUPFD_CLOEXEC, 3)),
      directory_path_(std::move(state_directory_path)),
      budget_(budget ? std::move(budget) : std::make_shared<proxy::ServiceBudget>()) {
    struct stat held{}, named{};
    const bool safe_root = directory_ >= 0 && !directory_path_.empty() &&
             directory_path_.front() == '/' &&
             ::fstat(directory_, &held) == 0 && ::lstat(directory_path_.c_str(), &named) == 0 &&
             S_ISDIR(held.st_mode) && S_ISDIR(named.st_mode) && held.st_dev == named.st_dev &&
             held.st_ino == named.st_ino && held.st_uid == ::geteuid() &&
             (held.st_mode & 07777) == 0700;
    if (!safe_root || (registry_lease_ = lock_registry()) < 0)
        return;
    projects_ = private_directory(directory_, "projects", true);
    trust_ = private_directory(directory_, "trust", true);
    if (runtime_directory_fd >= 0)
        runtime_projects_ = private_directory(runtime_directory_fd, "projects", true);
    ready_ = projects_ >= 0 && trust_ >= 0 &&
             (runtime_directory_fd < 0 || runtime_projects_ >= 0) && load() &&
             validate_trust() && cleanup_runtime_spools();
}

ProjectAcl::~ProjectAcl() {
    if (runtime_projects_ >= 0)
        (void)::close(runtime_projects_);
    if (trust_ >= 0)
        (void)::close(trust_);
    if (projects_ >= 0)
        (void)::close(projects_);
    if (registry_lease_ >= 0)
        (void)::close(registry_lease_);
    if (directory_ >= 0)
        (void)::close(directory_);
}

int ProjectAcl::private_directory(int parent, std::string_view name, bool create) {
    if (parent < 0 || !valid_basename(name))
        return -1;
    const std::string label(name);
    bool created = false;
    if (create) {
        if (::mkdirat(parent, label.c_str(), 0700) == 0)
            created = true;
        else if (errno != EEXIST)
            return -1;
    }
    const int descriptor = ::openat(parent, label.c_str(),
                                    O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat held{}, named{};
    if (descriptor < 0 || ::fstat(descriptor, &held) != 0 ||
        ::fstatat(parent, label.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0 ||
        !S_ISDIR(held.st_mode) || !S_ISDIR(named.st_mode) ||
        held.st_dev != named.st_dev || held.st_ino != named.st_ino ||
        held.st_uid != ::geteuid() || (held.st_mode & 07777) != 0700 ||
        (created && ::fsync(parent) != 0)) {
        if (descriptor >= 0)
            (void)::close(descriptor);
        return -1;
    }
    return descriptor;
}

int ProjectAcl::project_directory(std::string_view id, bool create) const {
    return valid_id(id) ? private_directory(projects_, id, create) : -1;
}

int ProjectAcl::runtime_project_directory(std::string_view id, bool create) const {
    return runtime_projects_ >= 0 && valid_id(id)
               ? private_directory(runtime_projects_, id, create) : -1;
}

int ProjectAcl::artifact_directory(std::string_view id,
                                   std::string_view category, bool create) const {
    if (category != "diagnostics" && category != "backups") return -1;
    const int project = project_directory(id, false);
    if (project < 0) return -1;
    const int directory = private_directory(project, category, create);
    (void)::close(project);
    return directory;
}

bool ProjectAcl::scan_artifact_directory(std::string_view id,
                                         std::string_view category,
                                         std::vector<Artifact>* found) const {
    const int directory = artifact_directory(id, category, false);
    if (directory < 0) return errno == ENOENT;
    const int duplicate = ::openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* stream = duplicate < 0 ? nullptr : ::fdopendir(duplicate);
    if (!stream) {
        if (duplicate >= 0) (void)::close(duplicate);
        (void)::close(directory);
        return false;
    }
    bool valid = true;
    std::size_t count = 0;
    std::size_t seen = 0;
    for (;;) {
        errno = 0;
        const auto* item = ::readdir(stream);
        if (!item) { if (errno != 0) valid = false; break; }
        const std::string_view name(item->d_name);
        if (name == "." || name == "..") continue;
        if (++seen > 128) { valid = false; break; }
        const auto prefix = category == "diagnostics" ? std::string_view{"diag-"}
                                                       : std::string_view{"backup-"};
        const auto suffix = category == "diagnostics" ? std::string_view{".txt"}
                                                       : std::string_view{".mapp"};
        const auto stage_prefix = category == "diagnostics" ? std::string_view{".diag-"}
                                                              : std::string_view{".backup-"};
        const bool staged = name.starts_with(stage_prefix) &&
            name.size() >= stage_prefix.size() + 32 + 5 &&
            valid_id(name.substr(stage_prefix.size(), 32)) &&
            (name.substr(stage_prefix.size() + 32) == ".next" ||
             name.substr(stage_prefix.size() + 32) == ".next-journal" ||
             name.substr(stage_prefix.size() + 32) == ".next-wal" ||
             name.substr(stage_prefix.size() + 32) == ".next-shm");
        if ((!staged && (++count > 64 ||
             name.size() != prefix.size() + 32 + suffix.size() ||
             !name.starts_with(prefix) || !name.ends_with(suffix) ||
             !valid_id(name.substr(prefix.size(), 32))))) { valid = false; break; }
        const std::string label(name);
        const int file = ::openat(directory, label.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        struct stat held{}, named{};
        if (file < 0 || ::fstat(file, &held) != 0 ||
            ::fstatat(directory, label.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(held.st_mode) || !S_ISREG(named.st_mode) ||
            held.st_dev != named.st_dev || held.st_ino != named.st_ino ||
            held.st_uid != ::geteuid() || (held.st_mode & 07777) != 0600 ||
            held.st_nlink != 1 || held.st_size < 0 ||
            held.st_size > (category == "diagnostics" ? 4096 : 256 * 1024 * 1024) ||
            held.st_mtim.tv_sec < 0 || held.st_mtim.tv_sec > INT64_MAX / 1000000000) valid = false;
        if (file >= 0) (void)::close(file);
        if (!valid) break;
        if (staged) {
            if (::unlinkat(directory, label.c_str(), 0) != 0 || ::fsync(directory) != 0) {
                valid = false;
                break;
            }
            continue;
        }
        try {
            const auto path = directory_path_ + "/projects/" + std::string(id) + '/' +
                              std::string(category) + '/' + label;
            if (category == "backups") {
                if (mapp::Project::read_existing_id(path) != id) valid = false;
            } else {
                const int payload = ::openat(directory, label.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
                if (payload < 0) valid = false;
                else {
                    std::string contents(static_cast<std::size_t>(held.st_size), '\0');
                    const auto count = ::read(payload, contents.data(), contents.size());
                    (void)::close(payload);
                    if (count != static_cast<ssize_t>(contents.size()) ||
                        !valid_diagnostic(contents, id)) valid = false;
                }
            }
        } catch (...) { valid = false; }
        if (!valid) break;
        if (found)
            found->push_back({std::string(category), label,
                              static_cast<std::uint64_t>(held.st_dev),
                              static_cast<std::uint64_t>(held.st_ino),
                              static_cast<std::uint64_t>(held.st_size),
                              static_cast<std::int64_t>(held.st_mtim.tv_sec) * 1000000000 +
                                  held.st_mtim.tv_nsec});
    }
    (void)::closedir(stream);
    (void)::close(directory);
    return valid;
}

bool ProjectAcl::validate_trust() const {
    // Each key role has a separate private path. Existing owned regular trust
    // files from a prior package remain untouched and are checked as 0600.
    for (const auto role : {"inspection-ca", "client-auth", "listener-server"}) {
        const int child = private_directory(trust_, role, true);
        if (child < 0) return false;
        (void)::close(child);
    }
    const auto scan = [this](int directory, bool root) {
        const int duplicate = ::openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (duplicate < 0) return false;
        DIR* stream = ::fdopendir(duplicate);
        if (!stream) { (void)::close(duplicate); return false; }
        bool valid = true;
        for (;;) {
            errno = 0;
            const auto* item = ::readdir(stream);
            if (!item) { if (errno != 0) valid = false; break; }
            const std::string_view name(item->d_name);
            if (name == "." || name == "..") continue;
            if (!valid_basename(name)) { valid = false; break; }
            if (root && (name == "inspection-ca" || name == "client-auth" ||
                         name == "listener-server"))
                continue;
            const int file = ::openat(directory, std::string(name).c_str(),
                                      O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            struct stat held{}, named{};
            if (file < 0 || ::fstat(file, &held) != 0 ||
                ::fstatat(directory, std::string(name).c_str(), &named,
                          AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(held.st_mode) ||
                !S_ISREG(named.st_mode) || held.st_dev != named.st_dev ||
                held.st_ino != named.st_ino || held.st_uid != ::geteuid() ||
                (held.st_mode & 07777) != 0600 || held.st_nlink != 1) valid = false;
            if (file >= 0) (void)::close(file);
            if (!valid) break;
        }
        (void)::closedir(stream);
        return valid;
    };
    if (!scan(trust_, true)) return false;
    for (const auto role : {"inspection-ca", "client-auth", "listener-server"}) {
        const int child = private_directory(trust_, role, false);
        if (child < 0) return false;
        const bool valid = scan(child, false);
        (void)::close(child);
        if (!valid) return false;
    }
    return true;
}

bool ProjectAcl::clean_runtime_project(std::string_view id) const {
    if (runtime_projects_ < 0) return true;
    const int child = runtime_project_directory(id, true);
    if (child < 0) return false;
    const int duplicate = ::openat(child, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* stream = duplicate < 0 ? nullptr : ::fdopendir(duplicate);
    if (!stream) {
        if (duplicate >= 0) (void)::close(duplicate);
        (void)::close(child);
        return false;
    }
    bool valid = true;
    for (;;) {
        errno = 0;
        const auto* item = ::readdir(stream);
        if (!item) { if (errno != 0) valid = false; break; }
        const std::string_view name(item->d_name);
        if (name == "." || name == "..") continue;
        if (!name.starts_with("spool-") || !valid_id(name.substr(6))) {
            valid = false;
            break;
        }
        const std::string label(name);
        const int file = ::openat(child, label.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        struct stat held{}, named{};
        if (file < 0 || ::fstat(file, &held) != 0 ||
            ::fstatat(child, label.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(held.st_mode) || !S_ISREG(named.st_mode) ||
            held.st_dev != named.st_dev || held.st_ino != named.st_ino ||
            held.st_uid != ::geteuid() || (held.st_mode & 07777) != 0600 ||
            held.st_nlink != 1) valid = false;
        if (file >= 0) (void)::close(file);
        if (!valid || ::unlinkat(child, label.c_str(), 0) != 0) { valid = false; break; }
    }
    (void)::closedir(stream);
    if (valid) valid = ::fsync(child) == 0;
    (void)::close(child);
    return valid;
}

bool ProjectAcl::scan_runtime_spools(std::string_view id,
                                     std::vector<Artifact>& found) const {
    if (runtime_projects_ < 0) return true;
    const int child = runtime_project_directory(id, false);
    if (child < 0) return false;
    const int duplicate = ::openat(child, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* stream = duplicate < 0 ? nullptr : ::fdopendir(duplicate);
    if (!stream) {
        if (duplicate >= 0) (void)::close(duplicate);
        (void)::close(child);
        return false;
    }
    bool valid = true;
    std::size_t count = 0;
    for (;;) {
        errno = 0;
        const auto* item = ::readdir(stream);
        if (!item) { if (errno != 0) valid = false; break; }
        const std::string_view name(item->d_name);
        if (name == "." || name == "..") continue;
        if (++count > 64 || !name.starts_with("spool-") ||
            !valid_id(name.substr(6))) { valid = false; break; }
        const std::string label(name);
        const int file = ::openat(child, label.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        struct stat held{}, named{};
        if (file < 0 || ::fstat(file, &held) != 0 ||
            ::fstatat(child, label.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(held.st_mode) || !S_ISREG(named.st_mode) ||
            held.st_dev != named.st_dev || held.st_ino != named.st_ino ||
            held.st_uid != ::geteuid() || (held.st_mode & 07777) != 0600 ||
            held.st_nlink != 1 || held.st_size < 0 ||
            held.st_mtim.tv_sec < 0 || held.st_mtim.tv_sec > INT64_MAX / 1000000000) valid = false;
        if (file >= 0) (void)::close(file);
        if (!valid) break;
        found.push_back({"spools", label, static_cast<std::uint64_t>(held.st_dev),
                         static_cast<std::uint64_t>(held.st_ino),
                         static_cast<std::uint64_t>(held.st_size),
                         static_cast<std::int64_t>(held.st_mtim.tv_sec) * 1000000000 +
                             held.st_mtim.tv_nsec});
    }
    (void)::closedir(stream);
    (void)::close(child);
    return valid;
}

bool ProjectAcl::preflight_runtime(const std::map<std::string, Entry>& entries) const {
    if (runtime_projects_ < 0) return true;
    const int duplicate = ::openat(runtime_projects_, ".",
                                    O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* stream = duplicate < 0 ? nullptr : ::fdopendir(duplicate);
    if (!stream) {
        if (duplicate >= 0) (void)::close(duplicate);
        return false;
    }
    bool valid = true;
    for (;;) {
        errno = 0;
        const auto* item = ::readdir(stream);
        if (!item) { if (errno != 0) valid = false; break; }
        const std::string_view id(item->d_name);
        if (id == "." || id == "..") continue;
        if (!valid_id(id) || !entries.contains(std::string(id))) {
            valid = false;
            break;
        }
        std::vector<Artifact> safe_spools;
        if (!scan_runtime_spools(id, safe_spools)) { valid = false; break; }
    }
    (void)::closedir(stream);
    return valid;
}

std::optional<ProjectAcl::ArtifactPlan> ProjectAcl::preview_artifacts(
    std::string_view id, const mapp::Project::ServiceRetentionPolicy& policy,
    std::int64_t now_ms) const {
    if (!known(id) || now_ms < 0) return {};
    std::vector<Artifact> all;
    if (!scan_artifact_directory(id, "diagnostics", &all) ||
        !scan_artifact_directory(id, "backups", &all) ||
        !scan_runtime_spools(id, all)) return {};
    ArtifactPlan plan;
    plan.project_id = id;
    for (const auto& artifact : all) {
        const auto hours = artifact.category == "diagnostics" ? policy.diagnostic_hours :
                           artifact.category == "backups" ? policy.backup_hours :
                           policy.spool_hours;
        const auto cutoff = now_ms - static_cast<std::int64_t>(hours) * 3600000;
        if (artifact.modified_ns / 1000000 < cutoff) {
            if (plan.expired.size() >= 192 ||
                plan.bytes > std::numeric_limits<std::uint64_t>::max() - artifact.bytes) return {};
            plan.bytes += artifact.bytes;
            plan.expired.push_back(artifact);
        }
    }
    return plan;
}

bool ProjectAcl::purge_artifacts(const ArtifactPlan& plan) const {
    std::lock_guard guard(spool_mutex_);
    if (!known(plan.project_id)) return false;
    std::vector<Artifact> current;
    if (!scan_artifact_directory(plan.project_id, "diagnostics", &current) ||
        !scan_artifact_directory(plan.project_id, "backups", &current) ||
        !scan_runtime_spools(plan.project_id, current)) return false;
    for (const auto& selected : plan.expired)
        if (std::find(current.begin(), current.end(), selected) == current.end()) return false;
    for (const auto& selected : plan.expired) {
        const int directory = selected.category == "spools"
            ? runtime_project_directory(plan.project_id, false)
            : artifact_directory(plan.project_id, selected.category, false);
        if (directory < 0) return false;
        const bool removed = ::unlinkat(directory, selected.name.c_str(), 0) == 0 &&
                             ::fsync(directory) == 0;
        (void)::close(directory);
        if (!removed) return false;
    }
    std::vector<Artifact> remaining;
    if (!scan_runtime_spools(plan.project_id, remaining)) return false;
    if (remaining.empty()) spool_slots_.erase(plan.project_id);
    return true;
}

std::string ProjectAcl::resource_status(std::string_view id,
                                        const proxy::ListenerStatus& status) const {
    std::lock_guard guard(spool_mutex_);
    std::vector<Artifact> active;
    if (!known(id) || !scan_runtime_spools(id, active)) return {};
    std::uint64_t spooled = 0;
    for (const auto& file : active) {
        if (file.bytes > UINT64_MAX - spooled) return {};
        spooled += file.bytes;
    }
    const auto found = spool_counts_.find(std::string(id));
    const auto counts = found == spool_counts_.end() ? SpoolCounts{} : found->second;
    const auto& limits = budget_->limits;
    proxy::ListenerStatus current;
    // The administrative listener can belong to another project. Only a
    // matching stopped generation can supply fallback counters.
    const bool active_listener = budget_->sample(std::string(id), current);
    const auto& live = active_listener || status.project_id != id ? current : status;
    const std::uint64_t values[] = {
        limits.projects, limits.connections, limits.streams, limits.queued, limits.header_bytes,
        limits.retained_bytes, limits.spool_bytes, static_cast<std::uint64_t>(limits.idle.count()),
        static_cast<std::uint64_t>(limits.intercept.count()),
        static_cast<std::uint64_t>(limits.drain.count()), live.active_connections,
        live.active_streams, live.pending_intercepts, spooled, live.capture_admission_failures,
        live.transfer_failures, live.capture_gaps, live.connection_refusals, live.stream_refusals,
        live.queue_refusals, live.header_refusals, live.body_refusals + counts.body, counts.spool, counts.failures,
        live.idle_expiries, live.intercept_expiries, live.forced_drains};
    static_assert(std::size(values) == resource_keys.size());
    std::string output;
    for (std::size_t i = 0; i < resource_keys.size(); ++i) {
        if (i) output += ',';
        output += resource_keys[i];
        output += '=' + std::to_string(values[i]);
    }
    return output;
}

std::string ProjectAcl::create_diagnostic(std::string_view id,
                                          std::uint64_t policy_revision,
                                          const proxy::ListenerStatus& status) {
    const auto resources = resource_status(id, status);
    if (resources.empty()) return {};
    std::vector<Artifact> existing;
    if (!scan_artifact_directory(id, "diagnostics", &existing) || existing.size() >= 64) return {};
    const int directory = artifact_directory(id, "diagnostics", true);
    if (directory < 0) return {};
    const auto name = random_name("diag-", ".txt");
    const auto staging = name.empty() ? std::string{} :
                         ".diag-" + name.substr(5, 32) + ".next";
    const int file = staging.empty() ? -1 : ::openat(directory, staging.c_str(),
        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    const auto contents = "MAPP-DIAG/2\nproject=" + std::string(id) +
                          "\npolicy_revision=" + std::to_string(policy_revision) + "\n" +
                          resources + "\n";
    const bool written = file >= 0 && write_all(file, contents) && ::fsync(file) == 0;
    if (file >= 0) (void)::close(file);
    bool published = false;
    if (written) {
        struct stat existing_final{};
        published = ::fstatat(directory, name.c_str(), &existing_final,
                              AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT &&
                    ::renameat(directory, staging.c_str(), directory, name.c_str()) == 0;
    }
    const bool saved = published && ::fsync(directory) == 0;
    if (!published && file >= 0) (void)::unlinkat(directory, staging.c_str(), 0);
    if (published && !saved) ready_ = false;
    (void)::close(directory);
    return saved ? name : std::string{};
}

std::string ProjectAcl::create_backup(std::string_view id,
                                      const mapp::Project& project) {
    if (!known(id) || project.id() != id) return {};
    const int project_dir = project_directory(id, false);
    const int source = project_dir < 0 ? -1 : ::openat(project_dir, "project.mapp",
                                            O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    struct stat source_info{};
    const bool bounded_source = source >= 0 && ::fstat(source, &source_info) == 0 &&
        S_ISREG(source_info.st_mode) && source_info.st_size >= 0 &&
        source_info.st_size <= 256 * 1024 * 1024;
    if (source >= 0) (void)::close(source);
    if (project_dir >= 0) (void)::close(project_dir);
    if (!bounded_source) return {};
    std::vector<Artifact> existing;
    if (!scan_artifact_directory(id, "backups", &existing) || existing.size() >= 64) return {};
    const int directory = artifact_directory(id, "backups", true);
    if (directory < 0) return {};
    const auto name = random_name("backup-", ".mapp");
    const auto staging = name.empty() ? std::string{} :
                         ".backup-" + name.substr(7, 32) + ".next";
    const int file = staging.empty() ? -1 : ::openat(directory, staging.c_str(),
        O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    bool complete = false;
    const auto path = directory_path_ + "/projects/" + std::string(id) + "/backups/" + staging;
    if (file >= 0) {
        try {
            struct stat target_info{};
            complete = project.backup_service_owned(path) &&
                    mapp::Project::read_existing_id(path) == id &&
                    ::fstat(file, &target_info) == 0 &&
                    target_info.st_size <= 256 * 1024 * 1024 &&
                    ::fsync(file) == 0;
        } catch (...) { complete = false; }
        (void)::close(file);
    }
    bool published = false;
    if (complete) {
        struct stat existing_final{};
        published = ::fstatat(directory, name.c_str(), &existing_final,
                              AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT &&
                    ::renameat(directory, staging.c_str(), directory, name.c_str()) == 0;
    }
    const bool saved = published && ::fsync(directory) == 0;
    if (!published && file >= 0) (void)::unlinkat(directory, staging.c_str(), 0);
    if (published && !saved) ready_ = false;
    (void)::close(directory);
    return saved ? name : std::string{};
}

bool ProjectAcl::cleanup_runtime_spools() const {
    std::lock_guard guard(spool_mutex_);
    if (runtime_projects_ < 0) return true;
    const int duplicate = ::openat(runtime_projects_, ".",
                                    O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* stream = duplicate < 0 ? nullptr : ::fdopendir(duplicate);
    if (!stream) {
        if (duplicate >= 0) (void)::close(duplicate);
        return false;
    }
    bool valid = true;
    for (;;) {
        errno = 0;
        const auto* item = ::readdir(stream);
        if (!item) { if (errno != 0) valid = false; break; }
        const std::string_view name(item->d_name);
        if (name == "." || name == "..") continue;
        if (!valid_id(name) || !entries_.contains(std::string(name))) {
            valid = false;
            break;
        }
        const int child = runtime_project_directory(name, false);
        if (child < 0) { valid = false; break; }
        (void)::close(child);
    }
    (void)::closedir(stream);
    if (!valid) return false;
    for (const auto& [id, entry] : entries_)
        if (!clean_runtime_project(id)) return false;
    spool_slots_.clear();
    return true;
}

ProjectAcl::SpoolResult ProjectAcl::create_spool(std::string_view id, std::string_view bytes,
                                                  std::string& name) {
    std::lock_guard guard(spool_mutex_);
    name.clear();
    if (!known(id) || runtime_projects_ < 0) return SpoolResult::unavailable;
    const std::string project(id);
    auto& counts = spool_counts_[project];
    if (bytes.size() > budget_->limits.retained_bytes) {
        ++counts.body;
        return SpoolResult::body_limit;
    }
    auto slot = budget_->reserve(project);
    std::vector<Artifact> active;
    if (!scan_runtime_spools(id, active)) {
        ++counts.failures;
        return SpoolResult::unavailable;
    }
    auto available = budget_->limits.spool_bytes;
    for (const auto& file : active)
        available -= (std::min<std::uint64_t>)(available, file.bytes);
    if (!slot || active.size() >= 64 || bytes.size() > available) {
        ++counts.spool;
        return SpoolResult::spool_limit;
    }
    auto label = random_name("spool-", "");
    if (label.empty() || !valid_id(std::string_view(label).substr(6))) {
        ++counts.failures;
        return SpoolResult::unavailable;
    }
    spool_slots_[project] = std::move(slot);
    const int child = runtime_project_directory(id, false);
    const int file = child < 0 ? -1 : ::openat(child, label.c_str(), O_WRONLY | O_CREAT |
                                               O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    bool saved = file >= 0 && write_all(file, bytes) && ::fsync(file) == 0;
    if (file >= 0 && ::close(file) != 0) saved = false;
    saved = saved && ::fsync(child) == 0;
    if (!saved) {
        ++counts.failures;
        const bool clean = file < 0 || ::unlinkat(child, label.c_str(), 0) == 0;
        if (clean && active.empty()) spool_slots_.erase(project);
    }
    if (child >= 0) (void)::close(child);
    if (!saved) return SpoolResult::unavailable;
    name = std::move(label);
    return SpoolResult::saved;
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
    std::string id;
    for (const auto byte : entropy) {
        id += hex[byte >> 4];
        id += hex[byte & 15];
    }
    if (!valid_id(id) || entries_.contains(id))
        return {};
    const int lease = lock_id(id);
    if (lease < 0)
        return {};
    const int child = project_directory(id, true);
    if (child < 0) {
        (void)::close(lease);
        return {};
    }
    const int descriptor = ::openat(child, "project.mapp",
                                    O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (descriptor < 0) {
        (void)::close(child);
        (void)::close(lease);
        return {};
    }
    (void)::close(descriptor);
    std::unique_ptr<mapp::Project> writer;
    try {
        writer = std::make_unique<mapp::Project>(directory_path_ + "/projects/" + id +
                                                  "/project.mapp",
                                                  mapp::Project::Open::initialize,
                                                  std::span<const std::string>{}, id);
    } catch (...) {
        ready_ = false; // Cleanup after a failed SQLite open may be incomplete.
        (void)::unlinkat(child, "project.mapp", 0);
        (void)::close(child);
        (void)::unlinkat(projects_, id.c_str(), AT_REMOVEDIR);
        (void)::close(lease);
        return {};
    }
    std::uint64_t device = 0, inode = 0;
    const int runtime_child = runtime_projects_ >= 0 ? runtime_project_directory(id, true) : -1;
    if (runtime_child >= 0) (void)::close(runtime_child);
    if ((runtime_projects_ >= 0 && runtime_child < 0) ||
        writer->id() != id || !nested_file_identity(id, device, inode) ||
        ::fsync(child) != 0 || ::fsync(projects_) != 0) {
        ready_ = false;
        writer.reset();
        (void)::unlinkat(child, "project.mapp", 0);
        (void)::close(child);
        (void)::unlinkat(projects_, id.c_str(), AT_REMOVEDIR);
        if (runtime_projects_ >= 0)
            (void)::unlinkat(runtime_projects_, id.c_str(), AT_REMOVEDIR);
        (void)::close(lease);
        return {};
    }
    auto next = entries_;
    next.emplace(id, Entry{"project.mapp", owner, std::string(owner_name), device, inode, {}});
    const auto saved = save(next);
    if (saved != SaveOutcome::durable) {
        ready_ = false;
        writer.reset();
        (void)::close(lease);
        // A successful rename with a failed directory fsync may already have
        // published the ACL. Never orphan that possible committed entry.
        if (saved != SaveOutcome::uncertain) {
            (void)::unlinkat(child, "project.mapp", 0);
            (void)::unlinkat(projects_, id.c_str(), AT_REMOVEDIR);
            if (runtime_projects_ >= 0)
                (void)::unlinkat(runtime_projects_, id.c_str(), AT_REMOVEDIR);
        }
        (void)::close(child);
        return {};
    }
    (void)::close(child);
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

bool ProjectAcl::nested_file_identity(std::string_view id, std::uint64_t& device,
                                      std::uint64_t& inode) const {
    const int child = project_directory(id, false);
    if (child < 0)
        return false;
    const int descriptor = ::openat(child, "project.mapp", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    (void)::close(child);
    struct stat info{};
    if (descriptor < 0 || ::fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_uid != ::geteuid() || (info.st_mode & 07777) != 0600 || info.st_nlink != 1) {
        if (descriptor >= 0)
            (void)::close(descriptor);
        return false;
    }
    (void)::close(descriptor);
    device = static_cast<std::uint64_t>(info.st_dev);
    inode = static_cast<std::uint64_t>(info.st_ino);
    return true;
}

bool ProjectAcl::load() {
    if (!recover_stale_next())
        return false;
    const int descriptor = ::openat(directory_, registry_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (descriptor < 0)
        return errno == ENOENT && inventory({}, false);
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
    const bool legacy = data.starts_with("MAPP-ACL/1\n");
    if ((!legacy && !data.starts_with("MAPP-ACL/2\n")) || data.back() != '\n')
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
            if (fields >> extra || !valid_basename(first) || !valid_username(fifth) ||
                (legacy ? (!first.starts_with("project-") || !first.ends_with(".mapp"))
                        : first != "project.mapp"))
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
    // Check ancillary state before opening a journal-bearing registered DB.
    // SQLite, rather than a file cleanup routine, must perform hot rollback.
    if (!validate_trust() || !preflight_runtime(parsed) ||
        !recover_registered_journals(parsed, legacy) || !inventory(parsed, legacy) ||
        (legacy && !migrate_legacy(parsed)))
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

bool ProjectAcl::recover_registered_journals(
    const std::map<std::string, Entry>& entries, bool legacy) const {
    // The registry lease is held. Preflight every sidecar before recovering any
    // database, so a foreign file cannot be hidden by SQLite's journal removal.
    if (legacy) {
        for (const auto& [id, entry] : entries) {
            for (const auto suffix : {"-journal", "-wal", "-shm"}) {
                struct stat sidecar{};
                if (::fstatat(directory_, (entry.basename + suffix).c_str(), &sidecar,
                              AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT)
                    return false;
            }
        }
    }
    std::vector<std::string> pending;
    for (const auto& [id, entry] : entries) {
        const int child = project_directory(id, false);
        if (child < 0) {
            if (errno == ENOENT) continue; // unmoved ACL/1 project
            return false;
        }
        std::uint64_t device = 0, inode = 0;
        const bool matches = nested_file_identity(id, device, inode) &&
                             device == entry.device && inode == entry.inode;
        if (!matches && legacy) {
            // ACL/1 migration can stop after creating the destination
            // directory but before moving its still-registered root file.
            std::uint64_t root_device = 0, root_inode = 0;
            const bool still_at_root = file_identity(entry.basename, root_device, root_inode) &&
                                       root_device == entry.device && root_inode == entry.inode;
            (void)::close(child);
            if (still_at_root) continue; // the inventory pass checks the empty child
            return false;
        }
        struct stat main{};
        if (!matches || ::fstatat(child, "project.mapp", &main, AT_SYMLINK_NOFOLLOW) != 0) {
            (void)::close(child);
            return false;
        }
        bool hot = false;
        for (const auto suffix : {"-journal", "-wal", "-shm"}) {
            const std::string label = std::string("project.mapp") + suffix;
            struct stat named{};
            if (::fstatat(child, label.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0) {
                if (errno != ENOENT) { (void)::close(child); return false; }
                continue;
            }
            if (std::string_view(suffix) != "-journal") {
                (void)::close(child);
                return false;
            }
            const int journal = ::openat(child, label.c_str(),
                                         O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            struct stat held{};
            const bool safe = journal >= 0 && ::fstat(journal, &held) == 0 &&
                S_ISREG(held.st_mode) && S_ISREG(named.st_mode) &&
                held.st_dev == named.st_dev && held.st_ino == named.st_ino &&
                held.st_dev == main.st_dev && held.st_uid == ::geteuid() &&
                (held.st_mode & 07777) == 0600 && held.st_nlink == 1 &&
                held.st_size >= 0 && main.st_size >= 0 &&
                static_cast<std::uint64_t>(held.st_size) <=
                    2 * static_cast<std::uint64_t>(main.st_size) + 1024 * 1024;
            if (journal >= 0) (void)::close(journal);
            if (!safe) { (void)::close(child); return false; }
            hot = true;
        }
        (void)::close(child);
        if (hot) pending.push_back(id);
    }
    // Do not mutate a registered DB while another part of the private state
    // tree would prevent readiness. This pass tolerates only the sidecars just
    // checked above; the final pass remains strict after SQLite recovery.
    if (!inventory(entries, legacy, true)) return false;
    for (const auto& id : pending) {
        const int lease = lock_id(id); // bypass read-only matching_file on a hot journal
        if (lease < 0) return false;
        bool recovered = false;
        try {
            const auto file = directory_path_ + "/projects/" + id + "/project.mapp";
            {
                mapp::Project writer(file, mapp::Project::Open::existing);
                recovered = writer.id() == id;
            }
            const auto& entry = entries.at(id);
            std::uint64_t device = 0, inode = 0;
            recovered = recovered && nested_file_identity(id, device, inode) &&
                        device == entry.device && inode == entry.inode;
            if (recovered) {
                const int child = project_directory(id, false);
                recovered = child >= 0;
                if (child >= 0) {
                    for (const auto suffix : {"-journal", "-wal", "-shm"}) {
                        const std::string label = std::string("project.mapp") + suffix;
                        struct stat sidecar{};
                        if (::fstatat(child, label.c_str(), &sidecar,
                                      AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT)
                            recovered = false;
                    }
                    (void)::close(child);
                }
            }
        } catch (...) {
            recovered = false;
        }
        (void)::close(lease);
        if (!recovered) return false;
    }
    return true;
}

bool ProjectAcl::inventory(const std::map<std::string, Entry>& entries, bool legacy,
                           bool allow_hot_journal) const {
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
        if (!legacy) {
            valid = false;
            break;
        }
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
    if (!valid)
        return false;
    const int projects_scan = ::openat(projects_, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (projects_scan < 0)
        return false;
    DIR* projects_stream = ::fdopendir(projects_scan);
    if (!projects_stream) {
        (void)::close(projects_scan);
        return false;
    }
    std::map<std::string, bool> nested;
    for (;;) {
        errno = 0;
        const auto* item = ::readdir(projects_stream);
        if (!item) {
            if (errno != 0) valid = false;
            break;
        }
        const std::string_view id(item->d_name);
        if (id == "." || id == "..") continue;
        const auto found = entries.find(std::string(id));
        if (!valid_id(id) || found == entries.end()) {
            valid = false;
            break;
        }
        const int child = project_directory(id, false);
        if (child < 0) {
            valid = false;
            break;
        }
        const int scan = ::openat(child, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        DIR* contents = scan < 0 ? nullptr : ::fdopendir(scan);
        if (!contents) {
            if (scan >= 0) (void)::close(scan);
            (void)::close(child);
            valid = false;
            break;
        }
        bool has_file = false;
        bool has_journal = false;
        for (;;) {
            errno = 0;
            const auto* nested_item = ::readdir(contents);
            if (!nested_item) {
                if (errno != 0) valid = false;
                break;
            }
            const std::string_view name(nested_item->d_name);
            if (name == "." || name == "..") continue;
            if (name == "diagnostics" || name == "backups") {
                if (!scan_artifact_directory(id, name, nullptr)) valid = false;
                if (!valid) break;
                continue;
            }
            if (name == "project.mapp-journal" && allow_hot_journal && !has_journal) {
                has_journal = true;
                continue;
            }
            if (name == ".mapp-writer-" + std::to_string(found->second.inode)) {
                const std::string label(name);
                const int lease = ::openat(child, label.c_str(),
                                            O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
                struct stat held{}, named{};
                valid = lease >= 0 && ::fstat(lease, &held) == 0 &&
                        ::fstatat(child, label.c_str(), &named, AT_SYMLINK_NOFOLLOW) == 0 &&
                        S_ISDIR(held.st_mode) && S_ISDIR(named.st_mode) &&
                        held.st_dev == named.st_dev && held.st_ino == named.st_ino &&
                        held.st_uid == ::geteuid() && (held.st_mode & 07777) == 0700 &&
                        ::flock(lease, LOCK_EX | LOCK_NB) == 0;
                if (valid) {
                    const int empty_scan = ::openat(lease, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
                    DIR* empty = empty_scan < 0 ? nullptr : ::fdopendir(empty_scan);
                    if (!empty) {
                        if (empty_scan >= 0) (void)::close(empty_scan);
                        valid = false;
                    } else {
                        for (;;) {
                            errno = 0;
                            const auto* candidate = ::readdir(empty);
                            if (!candidate) { if (errno != 0) valid = false; break; }
                            if (std::string_view(candidate->d_name) != "." &&
                                std::string_view(candidate->d_name) != "..") {
                                valid = false;
                                break;
                            }
                        }
                        (void)::closedir(empty);
                    }
                }
                if (valid)
                    valid = ::unlinkat(child, label.c_str(), AT_REMOVEDIR) == 0 &&
                            ::fsync(child) == 0;
                if (lease >= 0) (void)::close(lease);
                if (!valid) break;
                continue;
            }
            if (name != "project.mapp" || has_file) {
                valid = false;
                break;
            }
            has_file = true;
        }
        (void)::closedir(contents);
        (void)::close(child);
        if (!valid) break;
        if (has_file) {
            std::uint64_t device = 0, inode = 0;
            if (!nested_file_identity(id, device, inode) ||
                device != found->second.device || inode != found->second.inode) {
                valid = false;
                break;
            }
            if (!has_journal) {
                try {
                    if (mapp::Project::read_existing_id(directory_path_ + "/projects/" +
                                                        std::string(id) + "/project.mapp") != id)
                        valid = false;
                } catch (...) {
                    valid = false;
                }
            }
        } else if (!legacy) {
            valid = false;
        }
        if (!valid) break;
        nested.emplace(std::string(id), has_file);
    }
    (void)::closedir(projects_stream);
    if (!valid) return false;
    for (const auto& [id, entry] : entries) {
        const bool new_file = nested.contains(id) && nested.at(id);
        std::uint64_t device = 0, inode = 0;
        const bool old_file = legacy && file_identity(entry.basename, device, inode) &&
                              device == entry.device && inode == entry.inode;
        if ((legacy && old_file == new_file) || (!legacy && !new_file))
            return false;
    }
    return true;
}

bool ProjectAcl::migrate_legacy(std::map<std::string, Entry>& entries) {
    // A moved main DB with an old root journal is not a complete migration.
    // Preflight every registered basename before moving any other file.
    for (const auto& [id, entry] : entries) {
        for (const auto suffix : {"-journal", "-wal", "-shm"}) {
            struct stat sidecar{};
            if (::fstatat(directory_, (entry.basename + suffix).c_str(), &sidecar,
                          AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT)
                return false;
        }
    }
    for (auto& [id, entry] : entries) {
        std::uint64_t device = 0, inode = 0;
        if (nested_file_identity(id, device, inode)) {
            entry.basename = "project.mapp";
            continue;
        }
        const int child = project_directory(id, true);
        if (child < 0)
            return false;
        // SQLite recovery files cannot be safely moved separately. Refuse the
        // upgrade until an operator resolves a closed database with sidecars.
        const bool safe = ::renameat(directory_, entry.basename.c_str(), child, "project.mapp") == 0 &&
                          ::fsync(child) == 0 && ::fsync(directory_) == 0;
        (void)::close(child);
        if (!safe)
            return false;
        entry.basename = "project.mapp";
    }
    if (!inventory(entries, false))
        return false;
    return save(entries) == SaveOutcome::durable;
}

ProjectAcl::SaveOutcome ProjectAcl::save(const std::map<std::string, Entry>& replacement) const {
    std::string data = "MAPP-ACL/2\n";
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
                       uid_t subject, std::string_view subject_name, ProjectGrant role,
                       const mapp::Project* pinned_writer) {
    const auto found = entries_.find(std::string(id));
    const bool authorized = pinned_writer
        ? owner_pinned(id, actor, actor_name, *pinned_writer)
        : owner(id, actor, actor_name);
    if (!ready_ || found == entries_.end() || !authorized || subject == 0 ||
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
                        uid_t subject, const mapp::Project* pinned_writer) {
    const auto found = entries_.find(std::string(id));
    const bool authorized = pinned_writer
        ? owner_pinned(id, actor, actor_name, *pinned_writer)
        : owner(id, actor, actor_name);
    if (!ready_ || found == entries_.end() || !authorized || subject == actor)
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

bool ProjectAcl::permits_pinned(std::string_view id, uid_t subject,
                                std::string_view subject_name, ProjectGrant role,
                                const mapp::Project& writer) const {
    const auto found = entries_.find(std::string(id));
    std::uint64_t device = 0, inode = 0;
    if (!ready_ || found == entries_.end() || writer.id() != id ||
        !nested_file_identity(id, device, inode) ||
        device != found->second.device || inode != found->second.inode)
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

bool ProjectAcl::owner_pinned(std::string_view id, uid_t subject,
                              std::string_view subject_name,
                              const mapp::Project& writer) const {
    const auto found = entries_.find(std::string(id));
    return found != entries_.end() && found->second.owner == subject &&
           found->second.owner_name == subject_name &&
           permits_pinned(id, subject, subject_name, ProjectGrant::operate, writer);
}

bool ProjectAcl::matching_file(std::string_view id) const {
    const auto found = entries_.find(std::string(id));
    if (found == entries_.end())
        return false;
    std::uint64_t device = 0, inode = 0;
    if (!nested_file_identity(id, device, inode) ||
        device != found->second.device || inode != found->second.inode)
        return false;
    try {
        return mapp::Project::read_existing_id(directory_path_ + "/projects/" +
                                               std::string(id) + "/project.mapp") == id;
    } catch (...) {
        return false;
    }
}

std::string ProjectAcl::path(std::string_view id) const {
    const auto found = entries_.find(std::string(id));
    return found != entries_.end() && known(id)
               ? directory_path_ + "/projects/" + std::string(id) + "/project.mapp"
               : std::string{};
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
