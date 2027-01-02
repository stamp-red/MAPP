#pragma once

#include "mapp/project.hpp"
#include "mapp/proxy/resources.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace mapp::proxy { struct ListenerStatus; }

namespace mapp::service {

enum class ProjectGrant : unsigned { read = 1, edit = 2, operate = 4, replay = 8 };

// The service account is the only process with access to this directory. The
// registry binds a project ID to one ordinary private file and persists the
// owner and grants before returning success. A registry-wide flock prevents
// two service processes from replacing each other's ACL snapshots. A separate
// ID-keyed flock is held while the service opens a project for writing;
// detached readers need no lock.
class ProjectAcl {
  public:
    struct CreatedProject {
        std::string id;
        std::unique_ptr<mapp::Project> writer;
        int lease = -1;
        CreatedProject() = default;
        CreatedProject(std::string value, std::unique_ptr<mapp::Project> held, int descriptor);
        CreatedProject(CreatedProject&& other) noexcept;
        CreatedProject& operator=(CreatedProject&& other) noexcept;
        ~CreatedProject();
        [[nodiscard]] int release_lease() noexcept;
    };
    ProjectAcl(int state_directory_fd, std::string state_directory_path,
               int runtime_directory_fd = -1,
               std::shared_ptr<proxy::ServiceBudget> budget = {});
    ~ProjectAcl();
    ProjectAcl(const ProjectAcl&) = delete;
    ProjectAcl& operator=(const ProjectAcl&) = delete;

    [[nodiscard]] bool ready() const noexcept { return ready_; }
    [[nodiscard]] CreatedProject create(uid_t owner, std::string_view owner_name);
    [[nodiscard]] bool grant(std::string_view id, uid_t actor, std::string_view actor_name,
                             uid_t subject, std::string_view subject_name, ProjectGrant role,
                             const mapp::Project* pinned_writer = nullptr);
    [[nodiscard]] bool revoke(std::string_view id, uid_t actor, std::string_view actor_name,
                              uid_t subject, const mapp::Project* pinned_writer = nullptr);
    [[nodiscard]] bool permits(std::string_view id, uid_t subject, std::string_view subject_name,
                               ProjectGrant role) const;
    // While the service's own validated writer is active, opening a second
    // SQLite connection just to inspect its ID may report BUSY. Keep the
    // same ACL and private file identity checks against that pinned writer.
    [[nodiscard]] bool permits_pinned(std::string_view id, uid_t subject,
                                      std::string_view subject_name, ProjectGrant role,
                                      const mapp::Project& writer) const;
    [[nodiscard]] bool known(std::string_view id) const;
    [[nodiscard]] std::vector<std::string> ids() const;
    [[nodiscard]] bool owner(std::string_view id, uid_t subject,
                             std::string_view subject_name) const;
    [[nodiscard]] bool owner_pinned(std::string_view id, uid_t subject,
                                    std::string_view subject_name,
                                    const mapp::Project& writer) const;
    [[nodiscard]] bool matching_file(std::string_view id) const;
    [[nodiscard]] std::string path(std::string_view id) const;
    [[nodiscard]] int acquire_writer(std::string_view id) const;
    // A spool is one complete, approved directional range. Never expose a
    // writable descriptor that can grow after the quota check.
    enum class SpoolResult { saved, body_limit, spool_limit, unavailable };
    [[nodiscard]] SpoolResult create_spool(std::string_view id, std::string_view bytes,
                                           std::string& name);
    [[nodiscard]] std::string resource_status(std::string_view id,
                                              const proxy::ListenerStatus& status) const;
    [[nodiscard]] bool cleanup_runtime_spools() const;
    struct Artifact {
        std::string category;
        std::string name;
        std::uint64_t device = 0;
        std::uint64_t inode = 0;
        std::uint64_t bytes = 0;
        std::int64_t modified_ns = 0;
        bool operator==(const Artifact&) const = default;
    };
    struct ArtifactPlan {
        std::string project_id;
        std::vector<Artifact> expired;
        std::uint64_t bytes = 0;
        bool operator==(const ArtifactPlan&) const = default;
    };
    [[nodiscard]] std::optional<ArtifactPlan> preview_artifacts(
        std::string_view id, const mapp::Project::ServiceRetentionPolicy& policy,
        std::int64_t now_ms) const;
    [[nodiscard]] bool purge_artifacts(const ArtifactPlan& plan) const;
    [[nodiscard]] std::string create_diagnostic(std::string_view id,
                                                std::uint64_t policy_revision,
                                                const proxy::ListenerStatus& status);
    [[nodiscard]] std::string create_backup(std::string_view id,
                                            const mapp::Project& project);
    [[nodiscard]] static bool valid_id(std::string_view id) noexcept;
    [[nodiscard]] static bool valid_basename(std::string_view name) noexcept;
    [[nodiscard]] static bool valid_username(std::string_view name) noexcept;

  private:
    enum class SaveOutcome { failed, durable, uncertain, resource };
    struct Entry {
        struct Grant {
            std::string username;
            unsigned mask = 0;
        };
        std::string basename;
        uid_t owner = 0;
        std::string owner_name;
        std::uint64_t device = 0;
        std::uint64_t inode = 0;
        std::map<uid_t, Grant> grants;
    };
    [[nodiscard]] bool load();
    [[nodiscard]] bool migrate_legacy(std::map<std::string, Entry>& entries);
    [[nodiscard]] bool recover_stale_next() const;
    [[nodiscard]] bool recover_registered_journals(
        const std::map<std::string, Entry>& entries, bool legacy) const;
    [[nodiscard]] bool inventory(const std::map<std::string, Entry>& entries,
                                 bool legacy, bool allow_hot_journal = false) const;
    [[nodiscard]] SaveOutcome save(const std::map<std::string, Entry>& replacement) const;
    [[nodiscard]] bool file_identity(std::string_view basename, std::uint64_t& device,
                                     std::uint64_t& inode) const;
    [[nodiscard]] bool nested_file_identity(std::string_view id, std::uint64_t& device,
                                            std::uint64_t& inode) const;
    [[nodiscard]] int project_directory(std::string_view id, bool create) const;
    [[nodiscard]] int runtime_project_directory(std::string_view id, bool create) const;
    [[nodiscard]] bool validate_trust() const;
    [[nodiscard]] bool clean_runtime_project(std::string_view id) const;
    [[nodiscard]] int artifact_directory(std::string_view id,
                                         std::string_view category, bool create) const;
    [[nodiscard]] bool scan_artifact_directory(std::string_view id,
                                                std::string_view category,
                                                std::vector<Artifact>* found) const;
    [[nodiscard]] bool scan_runtime_spools(std::string_view id,
                                           std::vector<Artifact>& found) const;
    [[nodiscard]] bool preflight_runtime(const std::map<std::string, Entry>& entries) const;
    [[nodiscard]] static int private_directory(int parent, std::string_view name, bool create);
    [[nodiscard]] int lock_id(std::string_view id) const;
    [[nodiscard]] int lock_registry() const;
    int directory_ = -1;
    int projects_ = -1;
    int trust_ = -1;
    int runtime_projects_ = -1;
    int registry_lease_ = -1;
    std::string directory_path_;
    std::map<std::string, Entry> entries_;
    std::shared_ptr<proxy::ServiceBudget> budget_;
    mutable std::mutex spool_mutex_;
    mutable std::map<std::string, std::shared_ptr<proxy::ServiceBudget::Partition>> spool_slots_;
    struct SpoolCounts { std::size_t body = 0, spool = 0, failures = 0; };
    std::map<std::string, SpoolCounts> spool_counts_;
    bool ready_ = false;
};

} // namespace mapp::service
