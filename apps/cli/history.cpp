#include "history.hpp"
#include "mapp/body.hpp"
#include "mapp/import_revision.hpp"
#include "mapp/saved_comparison.hpp"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string_view>
#include <utility>

namespace mapp::cli {
namespace {
using namespace std::string_view_literals;

template <class T> bool positive(std::string_view text, T& value) {
    auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end && value > 0;
}

bool local_name(std::string_view name) {
    return !name.empty() && !name.starts_with("--") && !name.starts_with("file:") &&
           name.find("://") == name.npos && !name.starts_with("//") && !name.starts_with("\\\\");
}

std::optional<har::Permission> permission(std::string_view value) {
    if (value == "approve")
        return har::Permission::approve;
    if (value == "omit")
        return har::Permission::omit;
    if (value == "redacted")
        return har::Permission::redacted;
    if (value == "truncated")
        return har::Permission::truncated;
    return {};
}

std::optional<int> import_file(int argc, char** argv) {
    if (argc < 7 || (argc - 7) % 5 != 0 || !local_name(argv[2]) || argv[3] != "--policy"sv ||
        argv[4] != "review-v1"sv || argv[5] != "--project"sv || !local_name(argv[6]))
        return {};
    std::map<std::size_t, har::Approval> approved;
    for (int i = 7; i < argc; i += 5) {
        std::size_t ordinal;
        std::string_view method = argv[i + 2], label = argv[i + 3];
        auto body = permission(argv[i + 4]);
        if (argv[i] != "--approve"sv || !positive(argv[i + 1], ordinal) ||
            (method != "GET" && method != "POST" && method != "HEAD") || label.empty() ||
            label.size() > 128 ||
            label.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") !=
                label.npos ||
            !body ||
            !approved.emplace(ordinal, har::Approval{argv[i + 2], argv[i + 3], *body}).second)
            return {};
    }

    std::ifstream source(argv[2], std::ios::binary);
    if (!source) {
        std::cerr << describe_import(har::ArchiveError::read_failure);
        return 4;
    }
    const std::filesystem::path file(argv[6]);
    // SQLite can create or replace companion files during a write.
    for (const auto& base : {file, std::filesystem::weakly_canonical(file)}) {
        for (const auto* suffix : {"", "-journal", "-wal", "-shm"}) {
            auto output = base;
            output += suffix;
            if (std::filesystem::exists(output) && std::filesystem::equivalent(output, argv[2]))
                return {};
        }
    }
    auto parsed =
        har::import_archive(source, [&](std::size_t ordinal) -> std::optional<har::Approval> {
            auto it = approved.find(ordinal);
            if (it == approved.end())
                return {};
            return it->second;
        });
    if (auto error = std::get_if<har::ArchiveError>(&parsed)) {
        std::cerr << describe_import(*error);
        return *error == har::ArchiveError::read_failure ? 4 : 2;
    }
    // Only open or create a project after validating the entire archive.
    auto& snapshot = std::get<har::Snapshot>(parsed);
    Project project(file);
    auto key = project.save(snapshot);
    if (!key)
        throw ProjectError{};
    std::cout << describe_import(
        ImportedRevision{std::move(*key), snapshot.rows.size(), std::move(snapshot.skipped)});
    return 0;
}

void show(std::string_view side, const SavedObservation& row) {
    std::cout << side << " revision " << row.position.revision.number << " | ordinal "
              << row.position.ordinal << " | status " << row.status << " | body "
              << body_label(row.body) << '\n';
}

std::string_view verdict(const Outcome& outcome) {
    switch (describe(outcome).conclusion) {
    case Conclusion::agree:
        return "agree";
    case Conclusion::different:
        return "different";
    default:
        return "incomplete";
    }
}

Project open_for_comparison(const std::filesystem::path& file) {
    try {
        // Retain automatic upgrades when no other session owns the writer.
        return Project(file, Project::Open::existing);
    } catch (const ProjectWriterBusy&) {
        return Project(file, Project::Open::read_only);
    }
}

std::optional<int> compare_rows(int argc, char** argv) {
    SavedPosition a{}, b{};
    if (argc != 7 || !local_name(argv[2]) || !positive(argv[3], a.revision.number) ||
        !positive(argv[4], a.ordinal) || !positive(argv[5], b.revision.number) ||
        !positive(argv[6], b.ordinal))
        return {};
    const auto project = open_for_comparison(argv[2]);
    a.revision.project = b.revision.project = project.id();
    auto comparison = compare_saved(project, a, b);
    if (!comparison) {
        std::cout << "incomplete | selected revision or ordinal unavailable\n";
        return 3;
    }
    show("left", comparison->left);
    show("right", comparison->right);
    std::cout << "status " << verdict(comparison->status) << " | body " << verdict(comparison->body)
              << " | overall " << verdict(comparison->result.overall) << '\n';
    return describe(comparison->result.overall).exit_code;
}
} // namespace

std::optional<int> history(int argc, char** argv) {
    try {
        if (argv[1] == "import"sv)
            return import_file(argc, argv);
        return compare_rows(argc, argv);
    } catch (const ProjectError&) {
        std::cerr << describe(Failure::storage).explanation << '\n';
        return 4;
    } catch (const std::filesystem::filesystem_error&) {
        std::cerr << describe(Failure::storage).explanation << '\n';
        return 4;
    }
}
} // namespace mapp::cli
