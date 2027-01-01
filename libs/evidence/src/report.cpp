#include "mapp/report.hpp"
#include "html.hpp"
#include "mapp/frame.hpp"

namespace mapp::evidence {
namespace {
using detail::html_text;
using detail::preformatted;

constexpr auto opening = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Do the ordered lines agree? · MAPP evidence report</title>
<style>
:root { color-scheme: light dark; --paper: #fff; --ink: #101010; --subtle: #494949; --panel: #f3f3f3 }
@media (prefers-color-scheme: dark) {
  :root { --paper: #101010; --ink: #f5f5f5; --subtle: #b8b8b8; --panel: #1c1c1c }
}
body { background: var(--paper); color: var(--ink); font: 1.125rem/1.6 system-ui, sans-serif;
       max-width: 66ch; margin: auto; padding: 2rem 6%; overflow-wrap: anywhere }
h1, h2 { line-height: 1.2; scroll-margin-top: 1rem }
h1 { font-size: 2em; letter-spacing: -.025em }
h2 { font-size: 1.2em; margin: 2em 0 .6em }
.answer { font-size: 1.25em; font-weight: bold }
nav, footer { border-top: 1px solid; margin-top: 2rem; padding-top: 1rem }
nav { display: flex; flex-wrap: wrap; gap: .5em 1.5em }
a { color: inherit; text-underline-offset: .2em }
:focus { outline: 3px solid currentColor; outline-offset: 4px }
pre { background: var(--panel); padding: 1em; border-left: .2em solid;
      white-space: pre-wrap; overflow-wrap: anywhere; tab-size: 4; unicode-bidi: plaintext }
code { font: 1rem/1.6 ui-monospace, monospace }
footer { color: var(--subtle); font-size: 1rem }
</style>
</head>
<body>
<main>
<h1 id="question" tabindex="-1">Do the ordered lines agree?</h1>
)HTML";

struct Report {
    std::string_view result, scope;
    std::optional<std::string_view> left, right, commentary;
};

std::string evidence(std::string_view sequence) {
    return sequence.empty() ? "<p>Empty sequence (0 bytes).</p>" : preformatted(sequence);
}

std::optional<std::string> document(const Report& report) {
    // Only the result header determines the answer. A note or observation can
    // itself contain plausible-looking result lines.
    const bool incomplete = report.result == "completion incomplete\nconclusion unknown\n";
    std::string html = opening;
    html += "<p class=\"answer\">";
    if (report.result.starts_with("completion exact\nconclusion agree\n"))
        html += "Yes. The ordered line values agree.";
    else if (report.result.starts_with("completion exact\nconclusion different\n"))
        html += "No. The ordered line values differ.";
    else if (incomplete)
        html += "Unknown. The comparison is incomplete.";
    else
        return {};
    html += "</p>\n<p>" + html_text(report.scope) + "</p>\n";
    if (incomplete)
        html += "<p>This summary excludes both sequences.</p>\n";
    if (!report.commentary)
        html += "<p>No commentary is included.</p>\n";
    html += "<nav aria-label=\"Report sections\">\n<a href=\"#result\">Skip to result</a>\n";
    if (report.left && report.right)
        html += "<a href=\"#left\">Left sequence</a>\n<a href=\"#right\">Right sequence</a>\n";
    if (report.commentary)
        html += "<a href=\"#commentary\">Reviewed commentary</a>\n";
    html += "</nav>\n<h2 id=\"result\" tabindex=\"-1\">Approved result</h2>\n";
    html += preformatted(report.result);
    if (report.left && report.right) {
        html += "\n<h2 id=\"left\" tabindex=\"-1\">Left sequence</h2>\n";
        html += evidence(*report.left);
        html += "\n<h2 id=\"right\" tabindex=\"-1\">Right sequence</h2>\n";
        html += evidence(*report.right);
    }
    if (report.commentary) {
        html += "\n<h2 id=\"commentary\" tabindex=\"-1\">Reviewed commentary</h2>\n";
        html += preformatted(*report.commentary);
    }
    html += R"HTML(
</main>
<footer>
<a href="#question">Back to question</a>
<p>MAPP · Lines v1 · Reading copy. Authorship is unverified.</p>
</footer>
</body>
</html>
)HTML";
    return html;
}

std::optional<std::string> summary_report(std::string_view text) {
    // Separate the fixed summary fields before reading any free-form note.
    constexpr std::string_view title = "MAPP summary · Lines v1\n";
    constexpr std::string_view marker = "\nReviewed commentary\n";
    if (!text.starts_with(title))
        return {};
    text.remove_prefix(title.size());
    std::optional<std::string_view> commentary;
    if (const auto split = text.find(marker); split != text.npos) {
        commentary = text.substr(split + marker.size());
        text = text.substr(0, split);
    }
    const auto boundary = text.find("\ncompletion ");
    if (boundary == text.npos)
        return {};
    return document({text.substr(boundary + 1), text.substr(0, boundary), {}, {}, commentary});
}
} // namespace

std::optional<std::string> render_report(ExportReview& review, const FrozenSelection& current,
                                         ExportMode mode) {
    const auto bytes = review.approved_bytes(current, mode);
    if (!bytes)
        return {};
    if (mode == ExportMode::summary)
        return summary_report(*bytes);

    const auto validated = validate_frame(*bytes);
    const auto* frame = std::get_if<ValidatedFrame>(&validated);
    if (!frame)
        return {};
    const auto result = frame->member("result.txt");
    const auto left = frame->member("left.txt"), right = frame->member("right.txt");
    if (!result || !left || !right)
        return {};
    return document({*result,
                     "Both sequences are included. Use the approved bundle to "
                     "recompute this comparison.",
                     left, right, frame->member("commentary.txt")});
}
} // namespace mapp::evidence
