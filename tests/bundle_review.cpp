#include "mapp/export_review.hpp"
#include "mapp/frame.hpp"

#include <iostream>
#include <stdexcept>

namespace {
using namespace mapp;
using namespace mapp::evidence;
using enum Disclosure;
using enum ExportMode;

void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

void redact() {
    // The records match except for the one required field under review.
    struct Delivery {
        std::string_view name, option;
    };
    constexpr Delivery a{"Shipping", "PRIVATE_EXPRESS"}, b{"Shipping", "PRIVATE_PICKUP"};
    FrozenSelection selected{{a.option, include}, {b.option, include}};
    ExportReview review;
    const auto original = review.prepare(selected, reproducible);
    require(!original->changed() &&
                describe(original->projected).conclusion == Conclusion::different,
            "Missing initial difference");
    require(!review.approved_bytes(selected, reproducible), "Export without review");
    require(review.approve(original), "Cannot approve a complete selection");
    require(review.approved_bytes(selected, reproducible) == original->bytes(), "Wrong export");

    selected.right.decision = omit;
    const auto blocked = review.prepare(selected, reproducible);
    require(!review.approve(original) && !review.approve(blocked), "Stale or blocked approval");
    require(!review.approved_bytes(selected, reproducible) && !blocked->bytes(),
            "Silently changed export mode");
    require(std::holds_alternative<SummaryOnly>(blocked->candidate), "Missing summary guidance");
    const auto reduced = review.prepare(selected, summary);
    require(reduced->changed() && describe(reduced->local).conclusion == Conclusion::different &&
                describe(reduced->projected).completion == Completion::incomplete &&
                describe(reduced->projected).conclusion == Conclusion::unknown,
            "Missing evidence became a comparison");
    const auto visible = reduced->explanation();
    require(visible.find("observation differs") != visible.npos &&
                visible.find("input is missing") != visible.npos &&
                visible.find("conclusion changed") != visible.npos,
            "Reviewer did not see both outcomes");
    require(!review.approved_bytes(selected, summary) && review.approve(reduced),
            "Changed result must require new approval");
    const auto document = review.approved_bytes(selected, summary).value();
    require(document.find("right sequence is missing") != document.npos &&
                document.find("completion incomplete\nconclusion unknown") != document.npos,
            "Recipient limitation missing");
    for (auto private_text : {"PRIVATE_", "different", "differs", "Local comparison", "retained"})
        require(document.find(private_text) == document.npos, "Leaked local evidence");

    selected.right.text = a.option;
    require(!review.approved_bytes(selected, summary), "Changed local finding kept approval");

    selected.left.decision = omit;
    const auto neither = review.prepare(selected, summary);
    require(describe(neither->projected).conclusion == Conclusion::unknown &&
                !review.approve(reduced),
            "Two withheld fields must not agree");
}

void revisions() {
    ExportReview review;
    std::string note = "Version A";
    FrozenSelection selected{{"one", include}, {"two", include}, {note, include}};
    const auto first = review.prepare(selected, reproducible);
    require(review.approve(first), "Cannot approve reviewed note");
    note.back() = 'B';
    require(!review.approved_bytes(selected, reproducible), "Changed annotation kept approval");
    note.back() = 'A';
    require(!review.approve(first) && !review.approved_bytes(selected, reproducible),
            "Restoring text resurrected an approval");
    const auto original = std::get<ValidatedFrame>(validate_frame(first->bytes().value()));
    require(original.member("commentary.txt") == "Version A", "Preview retained a mutable view");

    const auto simple = review.prepare(selected, summary);
    require(review.approve(simple), "Summary approval failed");
    selected.left.text = "six";
    require(!review.approved_bytes(selected, summary),
            "Different input with equal counts accepted");
    const auto other = review.prepare(selected, summary);
    require(simple->bytes() == other->bytes() && !review.approve(simple),
            "Equal summaries are not interchangeable approvals");
    require(review.approve(other) && !review.approved_bytes(selected, reproducible),
            "Changed mode kept approval");

    selected.right.text = "six";
    const auto same = review.prepare(selected, reproducible);
    require(describe(same->projected).conclusion == Conclusion::agree && review.approve(same),
            "A new input did not recompute the comparison");
    review.invalidate();
    require(!review.approve(same) && !review.approved_bytes(selected, reproducible),
            "Cleared approval survived");
    selected.profile = profile_pin(SavedProfile::json_v1);
    const auto invalid = review.prepare(selected, summary);
    require(!review.approve(invalid) && !invalid->bytes() &&
                describe(invalid->projected).conclusion == Conclusion::unknown,
            "Unsupported profile produced a result");
}
} // namespace

int main() try {
    redact();
    revisions();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
