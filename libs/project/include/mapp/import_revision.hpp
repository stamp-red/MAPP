#pragma once

#include "mapp/project.hpp"

#include <string_view>
#include <variant>
#include <vector>

namespace mapp {
struct ImportedRevision {
    Revision revision;
    std::size_t admitted;
    std::vector<har::Rejection> skipped;
};

using ImportReport = std::variant<har::ArchiveError, ImportedRevision>;

// Each retry needs a fresh input and its own review. Storage failures throw ProjectError.
[[nodiscard]] ImportReport import_revision(Project& project, std::istream& source,
                                           const har::Review& review = {}, har::Limits limits = {},
                                           const har::DetailReview& details = {});
[[nodiscard]] std::string_view reason_code(har::ArchiveError error) noexcept;
[[nodiscard]] std::string_view reason_code(har::Reason reason) noexcept;
[[nodiscard]] std::string describe_import(const ImportReport& report);
} // namespace mapp
