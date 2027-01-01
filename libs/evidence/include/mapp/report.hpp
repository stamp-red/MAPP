#pragma once

#include "mapp/export_review.hpp"

namespace mapp::evidence {
enum class ReportFormat { html, plain_text };

// Standalone UTF-8 reading copy of the current approved export. As with approved_bytes(),
// a stale selection invalidates approval. No report is available before approval.
[[nodiscard]] std::optional<std::string> render_report(ExportReview& review,
                                                       const FrozenSelection& current,
                                                       ExportMode mode,
                                                       ReportFormat format = ReportFormat::html);
} // namespace mapp::evidence
