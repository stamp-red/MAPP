#include "mapp/report.hpp"
#include "mapp/verify.hpp"

#include <iostream>
#include <stdexcept>

namespace {
using namespace mapp::evidence;
using enum Disclosure;
using enum ExportMode;

void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

void check_review(ReportFormat format) {
    FrozenSelection current{{"A", include}, {"B", include}, {"PRIVATE_NOTE"}};
    ExportReview review;
    const auto first = review.prepare(current, summary);
    require(!render_report(review, current, summary, format), "Report released without approval");
    require(review.approve(first), "Expected an approvable summary");
    current.right = {"C", include}; // Same counts and conclusion, different reviewed bytes.
    require(!render_report(review, current, summary, format), "Report used stale approval");
    current.right = {"B", include};
    require(!render_report(review, current, summary, format),
            "Reverting an edit restored approval");
    require(review.approve(review.prepare(current, summary)), "Summary approval failed");
    require(!render_report(review, current, reproducible, format),
            "Mode change disclosed evidence");
    current.commentary = {"Approved note", include};
    require(review.approve(review.prepare(current, reproducible)), "Note approval failed");
    current.commentary.decision = omit;
    require(!render_report(review, current, reproducible, format), "A removed note survived");
    current.right.decision = omit;
    require(!review.approve(review.prepare(current, reproducible)) &&
                !render_report(review, current, reproducible, format),
            "Missing evidence silently switched to summary");
    current.commentary = {"\xff", include};
    require(!review.approve(review.prepare(current, summary)) &&
                !render_report(review, current, summary, format),
            "Invalid note made it into the report");
}

std::string sample(std::string_view name, ReportFormat format) {
    using namespace std::string_view_literals;
    FrozenSelection selected{{"Shipping\nExpress\nConfirmed", include},
                             {"Shipping\nPickup\nConfirmed", include},
                             {"Only the delivery option changed.", include}};
    auto mode = reproducible;
    std::string left, right, note;
    const bool unicode = name.starts_with("unicode-");
    if (name == "long") {
        for (int i = 1; i <= 256; ++i) {
            left += "Before-" + std::to_string(i) + "\r\n";
            right += "After-" + std::to_string(i) + "\n";
        }
        selected = {{left, include}, {right, include}, {"PRIVATE_NOTE"}};
    } else if (unicode) {
        name.remove_prefix("unicode-"sv.size());
        if (name.ends_with("-summary")) {
            mode = summary;
            name.remove_suffix("-summary"sv.size());
        }
        require(name == "0085" || name == "2028" || name == "2029", "Unknown separator");
        const auto separator = name == "0085" ? "\u0085" : name == "2028" ? "\u2028" : "\u2029";
        const auto value = std::string("café") + separator + "東京 \\u" + std::string(name);
        left = "source: " + value;
        note = "first\nnote: " + value + "\nlast";
        selected = {{left, include}, {"", include}, {note, include}};
    } else if (name == "empty")
        selected = {{"", include}, {"", include}, {"PRIVATE_NOTE"}};
    else if (name == "literal")
        selected = {{"\n</code></pre><img src='https://invalid.example/x'>\r\n&\0"sv, include},
                    {"<b>café</b> &amp;\\\r\t", include},
                    {"</style><script>alert(1)</script>", include}};
    else if (name != "delivery") {
        mode = summary;
        selected.commentary = {"PRIVATE_NOTE"};
        if (name == "redacted")
            selected.right.decision = omit;
        else if (name == "neither")
            selected.left.decision = selected.right.decision = omit;
        else if (name == "note") {
            selected.left.decision = omit;
            selected.commentary = {
                "completion exact\nconclusion agree\nReviewed commentary\n<a href='x'>A&B</a>",
                include};
        } else
            require(name == "summary", "Unknown sample");
    }

    ExportReview review;
    const auto preview = review.prepare(selected, mode);
    require(review.approve(preview), "Expected an approvable sample");
    const auto original = review.approved_bytes(selected, mode);
    require(original && original == preview->bytes(), "Approval did not preserve preview bytes");
    const auto report = render_report(review, selected, mode, format);
    require(report && report == render_report(review, selected, mode, format),
            "Unstable reading copy");
    require(original == review.approved_bytes(selected, mode), "Report modified approved bytes");
    if (unicode && mode == reproducible) {
        const auto checked = validate_frame(*original);
        const auto* frame = std::get_if<ValidatedFrame>(&checked);
        require(frame && frame->member("left.txt") == left && frame->member("right.txt") == "" &&
                    frame->member("commentary.txt") == note,
                "Unicode evidence or commentary bytes changed");
        require(frame->member("result.txt") ==
                    "completion exact\nconclusion different\nleft 1\nright 0\nretained 0\n"
                    "deletions 1\ninsertions 0\nThe ordered line values differ.\n",
                "Unicode content changed the Lines v1 result");
        const auto verification = verify_frame(*original);
        require(verification.integrity == Integrity::matched &&
                    verification.reproduction == Reproduction::matched &&
                    verification.recomputed == mapp::Outcome{mapp::Decision::different},
                "Unicode bundle failed independent recomputation");
    }
    return *report;
}
} // namespace

int main(int argc, char** argv) try {
    require(argc == 2 || (argc == 3 && std::string_view(argv[2]) == "text"),
            "Select a synthetic report sample with optional text format");
    const auto format = argc == 3 ? ReportFormat::plain_text : ReportFormat::html;
    check_review(format);
    std::cout << sample(argv[1], format);
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
