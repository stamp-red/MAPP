#include "mapp/report.hpp"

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

void check_review() {
    FrozenSelection current{{"A", include}, {"B", include}, {"PRIVATE_NOTE"}};
    ExportReview review;
    const auto first = review.prepare(current, summary);
    require(!render_report(review, current, summary), "Report released without approval");
    require(review.approve(first), "Expected an approvable summary");
    current.right = {"C", include}; // Same counts and conclusion, different reviewed bytes.
    require(!render_report(review, current, summary), "Report used stale approval");
    current.right = {"B", include};
    require(!render_report(review, current, summary), "Reverting an edit restored approval");
    require(review.approve(review.prepare(current, summary)), "Summary approval failed");
    require(!render_report(review, current, reproducible), "Mode change disclosed evidence");
    current.right.decision = omit;
    require(!review.approve(review.prepare(current, reproducible)) &&
                !render_report(review, current, reproducible),
            "Missing evidence silently switched to summary");
    current.commentary = {"\xff", include};
    require(!review.approve(review.prepare(current, summary)) &&
                !render_report(review, current, summary),
            "Invalid note made it into the report");
}

std::string sample(std::string_view name) {
    using namespace std::string_view_literals;
    FrozenSelection selected{{"Shipping\nExpress\nConfirmed", include},
                             {"Shipping\nPickup\nConfirmed", include},
                             {"Only the delivery option changed.", include}};
    auto mode = reproducible;
    if (name == "empty")
        selected = {{"", include}, {"", include}, {"PRIVATE_NOTE"}};
    else if (name == "literal")
        selected = {{"\n</code></pre><img src='https://invalid.example/x'>\r\n&\0"sv, include},
                    {"<b>café</b> &amp;", include},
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
    const auto report = render_report(review, selected, mode);
    require(report && report == render_report(review, selected, mode), "Unstable reading copy");
    require(review.approved_bytes(selected, mode) == preview->bytes(), "Approved bytes changed");
    return *report;
}
} // namespace

int main(int argc, char** argv) try {
    require(argc == 2, "Select a synthetic report sample");
    check_review();
    std::cout << sample(argv[1]);
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
