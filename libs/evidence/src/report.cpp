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
.answer { font-size: 1.25em; font-weight: bold }
th, td { padding: 3px 10px; text-align: left; vertical-align: top }
:root { color-scheme: light dark; --paper: #fff; --ink: #101010; --subtle: #494949; --panel: #f3f3f3 }
@media (prefers-color-scheme: dark) {
  :root { --paper: #101010; --ink: #f5f5f5; --subtle: #b8b8b8; --panel: #1c1c1c }
}
body { background: var(--paper); color: var(--ink); font: 1.125rem/1.6 system-ui, sans-serif;
       max-width: 66ch; margin: auto; padding: 2rem 6%; overflow-wrap: anywhere }
h1, h2 { line-height: 1.2; scroll-margin-top: 1rem }
h1 { font-size: 2em; letter-spacing: -.025em }
h2 { font-size: 1.2em; margin: 2em 0 .6em }
nav, footer { border-top: 1px solid; margin-top: 2rem; padding-top: 1rem }
nav { display: flex; flex-wrap: wrap; gap: .5em 1.5em }
a { color: inherit; text-underline-offset: .2em }
:focus { outline: 3px solid currentColor; outline-offset: 4px }
pre { background: var(--panel); padding: 1em; border-left: .2em solid;
      white-space: pre-wrap; overflow-wrap: anywhere; tab-size: 4; unicode-bidi: plaintext }
code { font: 1rem/1.6 ui-monospace, monospace }
footer { color: var(--subtle); font-size: 1rem }
table { border-collapse: collapse; table-layout: fixed; width: 100%; margin-top: 1em }
caption { color: var(--subtle); text-align: left; padding-bottom: .45em }
th, td { padding: .4em .5em; border-bottom: 1px solid var(--subtle) }
thead th { background: var(--panel) }
thead th:first-child { width: 22% }
thead th:last-child { width: 16% }
tbody th { font-weight: normal; font-variant-numeric: tabular-nums }
td code { display: block; white-space: pre-wrap; overflow-wrap: anywhere; unicode-bidi: plaintext }
@page {
  margin: 18mm;
  @bottom-right { content: counter(page) " / " counter(pages) }
}
@media print {
  :root { color-scheme: light; --paper: white; --ink: black; --subtle: #222; --panel: white }
  body { max-width: none; padding: 0; font-size: 11pt; line-height: 1.35 }
  code, footer { font-size: 10pt }
  nav, footer a { display: none }
  h1, h2, caption, thead { break-after: avoid }
  section, tr { break-inside: avoid }
  thead { display: table-header-group }
  pre, p { orphans: 3; widows: 3 }
}
</style>
</head>
<body>
<main>
<section>
<h1 id="question" tabindex="-1">Do the ordered lines agree?</h1>
)HTML";

struct Report {
    std::string_view result, scope;
    std::optional<std::string_view> left, right, commentary;
};

// Keep every source row on one logical line and prevent text controls in the
// plain copy from acting as formatting. Only commentary may contain newlines.
std::string visible(std::string_view text, bool multiline = false) {
    constexpr std::string_view hex = "0123456789abcdef";
    std::string out;
    while (!text.empty()) {
        // Lines v1 treats these UTF-8 separators as content, not line endings.
        if (text.starts_with("\u0085")) {
            out += "\\u0085";
            text.remove_prefix(2);
            continue;
        }
        if (text.starts_with("\u2028") || text.starts_with("\u2029")) {
            out += text.starts_with("\u2028") ? "\\u2028" : "\\u2029";
            text.remove_prefix(3);
            continue;
        }
        const auto c = static_cast<unsigned char>(text.front());
        text.remove_prefix(1);
        if (c == '\\')
            out += "\\\\";
        else if ((c < 32 && !(multiline && c == '\n')) || c == 127) {
            out += "\\x";
            out += hex[c >> 4];
            out += hex[c & 15];
        } else
            out += static_cast<char>(c);
    }
    return out;
}

std::string evidence(Side side, std::string_view sequence, bool html) {
    if (sequence.empty())
        return html ? "<p>Empty sequence (0 bytes).</p>\n" : "Empty sequence (0 bytes).\n";
    const std::string name = side == Side::left ? "left.txt" : "right.txt";
    std::string out;
    if (html) {
        out = "<table><caption>" + name + " · Lines v1</caption>\n";
        out += "<thead><tr><th scope=\"col\">" + name + " line</th>";
        out += "<th scope=\"col\">Text</th><th scope=\"col\">Ending</th></tr></thead>\n<tbody>\n";
    }
    const auto lines = locate_lines(side, sequence);
    for (const auto& line : *lines) {
        const auto ordinal = std::to_string(line.id.ordinal);
        const auto value = visible(line.text);
        const auto ending = line.ending == Ending::none ? "None"
                            : line.ending == Ending::lf ? "LF"
                                                        : "CRLF";
        if (html)
            out += "<tr><th scope=\"row\">" + ordinal + "</th><td><code>" + html_text(value) +
                   "</code></td><td>" + ending + "</td></tr>\n";
        else
            out += name + " line " + ordinal + " [" + ending + "]  " + value + "\n";
    }
    if (html)
        out += "</tbody></table>\n";
    return out;
}

std::optional<std::string> document(const Report& report, ReportFormat format) {
    // Only the result header determines the answer. A note or observation can
    // itself contain plausible-looking result lines.
    const bool incomplete = report.result == "completion incomplete\nconclusion unknown\n";
    std::string answer;
    if (report.result.starts_with("completion exact\nconclusion agree\n"))
        answer = "Yes. The ordered line values agree.";
    else if (report.result.starts_with("completion exact\nconclusion different\n"))
        answer = "No. The ordered line values differ.";
    else if (incomplete)
        answer = "Unknown. The comparison is incomplete.";
    else
        return {};

    const bool html = format == ReportFormat::html;
    const bool bundle = report.left && report.right;
    std::string out = html ? opening : "Do the ordered lines agree?\n\n";
    const auto paragraph = [&](std::string_view text) {
        out += html ? "<p>" + html_text(text) + "</p>\n" : std::string(text) + "\n";
    };
    const auto heading = [&](std::string id, std::string title) {
        out += html ? "<h2 id=\"" + id + "\" tabindex=\"-1\">" + title + "</h2>\n"
                    : "\n" + title + "\n";
    };

    out += html ? "<p class=\"answer\">" + answer + "</p>\n" : answer + "\n";
    paragraph(report.scope);
    if (incomplete)
        paragraph("This summary excludes both sequences.");
    if (!report.commentary)
        paragraph("No commentary is included.");
    paragraph(
        bundle ? "Lines v1 uses result.txt, left.txt and right.txt from the approved bundle."
               : "The approved Lines v1 summary is the only source. It includes no source rows.");
    if (html) {
        out += "<nav aria-label=\"Report sections\">\n<a href=\"#result\">Skip to result</a>\n";
        if (bundle)
            out += "<a href=\"#left\">Left sequence</a>\n<a href=\"#right\">Right sequence</a>\n";
        if (report.commentary)
            out += "<a href=\"#commentary\">Reviewed commentary</a>\n";
        out += "</nav>\n";
    }
    heading("result", "Approved result");
    out += html ? preformatted(report.result) + "\n</section>\n" : std::string(report.result);
    if (bundle || report.commentary)
        paragraph("Text uses \\xNN for ASCII controls, \\u0085, \\u2028 and \\u2029 for Unicode "
                  "line breaks, and \\\\ for a literal backslash.");
    if (bundle) {
        heading("left", "Left sequence");
        out += evidence(Side::left, *report.left, html);
        heading("right", "Right sequence");
        out += evidence(Side::right, *report.right, html);
    }
    if (report.commentary) {
        heading("commentary", "Reviewed commentary");
        const auto note = visible(*report.commentary, true);
        if (html)
            out += preformatted(note) + "\n";
        else {
            // Distinguish each line of a free-form note from report headings.
            out += "| ";
            for (char c : note) {
                out += c;
                if (c == '\n')
                    out += "| ";
            }
            out += '\n';
        }
    }
    if (html)
        out += "</main>\n<footer>\n<a href=\"#question\">Back to question</a>\n";
    else
        out += '\n';
    paragraph("MAPP · Lines v1 · Reading copy. Authorship is unverified.");
    if (html)
        out += "</footer>\n</body>\n</html>\n";
    return out;
}

std::optional<std::string> summary_report(std::string_view text, ReportFormat format) {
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
    return document({text.substr(boundary + 1), text.substr(0, boundary), {}, {}, commentary},
                    format);
}
} // namespace

std::optional<std::string> render_report(ExportReview& review, const FrozenSelection& current,
                                         ExportMode mode, ReportFormat format) {
    if (format != ReportFormat::html && format != ReportFormat::plain_text)
        return {};
    const auto bytes = review.approved_bytes(current, mode);
    if (!bytes)
        return {};
    if (mode == ExportMode::summary)
        return summary_report(*bytes, format);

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
                     left, right, frame->member("commentary.txt")},
                    format);
}
} // namespace mapp::evidence
