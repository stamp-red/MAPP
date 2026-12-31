#include "mapp/import_revision.hpp"

#include <utility>

namespace mapp {
ImportReport import_revision(Project& project, std::istream& source, const har::Review& review,
                             har::Limits limits, const har::DetailReview& details) {
    auto parsed = har::import_archive(source, review, limits, details);
    if (auto error = std::get_if<har::ArchiveError>(&parsed))
        return *error;
    auto& snapshot = std::get<har::Snapshot>(parsed);
    // No transaction until the entire container, including trailing input, has been checked.
    auto key = project.save(snapshot);
    if (!key)
        throw ProjectError{};
    return ImportedRevision{std::move(*key), snapshot.rows.size(), std::move(snapshot.skipped)};
}

std::string_view reason_code(har::ArchiveError error) noexcept {
    switch (error) {
    case har::ArchiveError::malformed:
        return "archive.malformed";
    case har::ArchiveError::unsupported_version:
        return "archive.unsupported_version";
    case har::ArchiveError::limit:
        return "archive.limit";
    case har::ArchiveError::read_failure:
        return "archive.read_failure";
    case har::ArchiveError::cancelled:
        return "archive.cancelled";
    }
    return "archive.unknown";
}

std::string_view reason_code(har::Reason reason) noexcept {
    switch (reason) {
    case har::Reason::invalid:
        return "entry.invalid";
    case har::Reason::oversize:
        return "entry.oversize";
    case har::Reason::excluded:
        return "entry.excluded";
    }
    return "entry.unknown";
}

std::string describe_import(const ImportReport& report) {
    if (auto error = std::get_if<har::ArchiveError>(&report))
        return std::string(reason_code(*error)) + " | no revision saved\n";
    const auto& saved = std::get<ImportedRevision>(report);
    std::string text = "revision " + std::to_string(saved.revision.number) + " | admitted " +
                       std::to_string(saved.admitted) + " | skipped " +
                       std::to_string(saved.skipped.size()) + "\n";
    for (auto skip : saved.skipped) {
        text += "ordinal " + std::to_string(skip.ordinal) + " | ";
        text += reason_code(skip.reason);
        text += '\n';
    }
    return text;
}
} // namespace mapp
