#include "mapp/frame.hpp"
#include "mapp/projection.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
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

std::string read(const char* name) {
    std::ifstream input(name, std::ios::binary);
    require(input.good(), "Cannot read delivery fixture");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void delivery() {
    const auto left = read("left.txt"), right = read("right.txt"), result = read("result.txt");
    FrozenSelection selection{{left, include}, {right, omit}, {"OMIT_NOTE"}};
    // A request for a reproducible bundle never silently writes a summary.
    const auto sender = std::get<SummaryOnly>(export_lines(selection, reproducible));
    require(sender.reason.find("Only a summary") != sender.reason.npos &&
                sender.reason.find("right sequence") != sender.reason.npos,
            "Sender cannot identify the missing requirement");
    const auto document = std::get<LineSummary>(export_lines(selection, summary));
    require(document.text == "MAPP summary · Lines v1\n" + std::string(sender.reason) +
                                 "\nIndependent recomputation requires both complete sequences.\n"
                                 "completion incomplete\nconclusion unknown\n",
            "Recipient must see the same warning and no local conclusion, counts or private data");
    selection.right = {std::nullopt, include};
    require(std::get<LineSummary>(export_lines(selection, summary)).text == document.text,
            "Omission and absence must not disclose different local information");

    selection.right = {right, include};
    const auto bundle = std::get<LineProjection>(export_lines(selection, reproducible));
    const auto frame = std::get<ValidatedFrame>(validate_frame(bundle.bundle.bytes));
    require(frame.member("left.txt") == left && frame.member("right.txt") == right &&
                frame.member("result.txt") == result && !frame.member("commentary.txt"),
            "Reproducible mode lost a required input or added a note");
    const auto complete = std::get<LineSummary>(export_lines(selection, summary));
    require(complete.text == "MAPP summary · Lines v1\nIndependent recomputation is unavailable. "
                             "This summary excludes both sequences.\n" +
                                 result,
            "Summary must preserve the approved result and disclose its limits");

    selection.left.decision = omit;
    selection.commentary = {"Reviewed delivery example", include};
    require(
        std::get<SummaryOnly>(export_lines(selection, reproducible)).reason.find("left sequence") !=
            std::string_view::npos,
        "Missing left side not identified");
    selection.right.decision = omit;
    const auto neither = std::get<LineSummary>(export_lines(selection, summary));
    require(neither.text.find("Both approved sequences are missing.") != std::string::npos &&
                neither.text.ends_with("\nReviewed commentary\nReviewed delivery example"),
            "Missing sides or approved commentary lost");
}

void rejects(const FrozenSelection& selection, SerializeError expected) {
    for (auto mode : {summary, reproducible})
        require(std::get<SerializeError>(export_lines(selection, mode)) == expected,
                "Invalid selection became an export");
}
} // namespace

int main() try {
    delivery();
    const FrozenSelection empty{{"", include}, {"", include}};
    require(std::holds_alternative<LineProjection>(export_lines(empty, reproducible)),
            "An approved empty input is present");
    require(std::get<LineSummary>(export_lines(empty, summary)).text.find("conclusion agree\n") !=
                std::string::npos,
            "Empty inputs should agree");
    require(std::get<SerializeError>(export_lines(empty, static_cast<ExportMode>(9))) ==
                SerializeError::unsupported_mode,
            "Unsupported mode accepted");
    rejects({{}, {}, {std::nullopt, include}}, SerializeError::missing_input);
    rejects({{}, {}, {"", include}}, SerializeError::empty_commentary);
    rejects({{}, {}, {"\xff", include}}, SerializeError::invalid_utf8);
    rejects({{"\xff", include}, {}}, SerializeError::invalid_utf8);
    rejects({{}, {std::string(max_member_bytes + 1, 'x'), include}}, SerializeError::byte_limit);
    rejects({{}, {}, {}, profile_pin(SavedProfile::json_v1)}, SerializeError::unsupported_profile);
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
