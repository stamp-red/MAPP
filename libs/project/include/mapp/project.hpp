#pragma once

#include "mapp/har.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>

namespace mapp {
struct Revision {
    std::string project;
    std::int64_t number;
    bool operator==(const Revision&) const = default;
};

struct ProjectError : std::runtime_error {
    ProjectError() : std::runtime_error("Project storage operation failed") {}
};

struct ProjectInUse : ProjectError {};

// One local SQLite file per project. Use a connection from one thread at a time.
class Project {
  public:
    enum class Open { initialize, existing };
    static constexpr int schema_version = 4;
    // Refuse an active ID before committing any migration, including copies of an open file.
    explicit Project(const std::filesystem::path& file, Open mode = Open::initialize,
                     std::span<const std::string> active = {});
    ~Project();
    [[nodiscard]] const std::string& id() const noexcept;
    [[nodiscard]] std::optional<Revision> latest() const;
    // Accept only approved, frozen inputs. Cancellation rolls back and returns nullopt.
    [[nodiscard]] std::optional<Revision> save(const har::Snapshot& snapshot,
                                               std::stop_token stop = {});
    [[nodiscard]] har::Snapshot load(const Revision& revision) const;

  private:
    struct Storage;
    std::unique_ptr<Storage> storage;
};
} // namespace mapp
