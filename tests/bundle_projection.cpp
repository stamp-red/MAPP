#include "mapp/har.hpp"
#include "mapp/projection.hpp"

#include <array>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {
using namespace mapp;
using namespace mapp::evidence;
using enum Disclosure;

void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

LineProjection project(const FrozenSelection& selection) {
    auto output = project_lines(selection);
    require(std::holds_alternative<LineProjection>(output), "Expected a complete projection");
    return std::get<LineProjection>(std::move(output));
}

void missing(const FrozenSelection& selection) {
    const auto output = project_lines(selection);
    const auto* error = std::get_if<SerializeError>(&output);
    require(error && *error == SerializeError::missing_input, "Expected no partial projection");
}

std::string_view member(const SerializedBundle& bundle, std::string_view name) {
    for (const auto& entry : bundle.members)
        if (entry.name == name)
            return std::string_view(bundle.bytes).substr(entry.offset, entry.size);
    throw std::runtime_error("Unresolved bundle member");
}

void references(const LineProjection& projection, Side side, std::string_view expected) {
    const auto& lines = side == Side::left ? projection.left : projection.right;
    const auto name = side == Side::left ? "left.txt" : "right.txt";
    const auto text = member(projection.bundle, name);
    require(text == expected, "Source bytes changed");
    require(restore_lines(side, lines) == expected, "Line references do not cover the member");
    for (std::size_t n = 1; n <= lines.size(); ++n) {
        const auto* line = projection.resolve({side, n});
        require(line && line->id == OccurrenceId{side, n}, "Unresolved occurrence");
        require(text.substr(line->begin, line->end - line->begin) == line->text, "Wrong range");
    }
    require(!projection.resolve({side, 0}) && !projection.resolve({side, lines.size() + 1}),
            "Out-of-range reference resolved");
}

void markers() {
    // All values are fictional. Some metadata happens to look like a local path.
    har::Record a{731,
                  "GET",
                  "/fiction/OMIT_PATH_71/example.har",
                  200,
                  1.0,
                  har::MediaType::text_plain,
                  har::BodyState::present,
                  "café\r\ncafé\nexpress"};
    a.request_fields = {{1, "X-Host", har::FieldState::present, "OMIT_WORKSTATION_72"}};
    a.response_fields = {{1, "X-Project", har::FieldState::present, "OMIT_PROJECT_73"}};
    a.case_id = har::CaseId{"OMIT_CASE_74", "id", "OMIT_POLICY_75"};
    a.evidence = har::PreservedBytes{"OMIT_ORIGINAL_76"};
    har::Record b{908,
                  "GET",
                  R"(Z:\OMIT_PATH_77\example.har)",
                  200,
                  2.0,
                  har::MediaType::text_plain,
                  har::BodyState::present,
                  "café\nexpress\n"};
    const auto choose = [&] {
        return FrozenSelection{
            RecipientText::saved(a, include), RecipientText::saved(b, include), {"OMIT_NOTE_78"}};
    };
    const auto first = project(choose());
    constexpr std::array markers{"OMIT_PATH_71", "OMIT_WORKSTATION_72", "OMIT_PROJECT_73",
                                 "OMIT_CASE_74", "OMIT_POLICY_75",      "OMIT_ORIGINAL_76",
                                 "OMIT_PATH_77", "OMIT_NOTE_78"};
    for (auto marker : markers) {
        require(first.bundle.bytes.find(marker) == std::string::npos, "Excluded value in frame");
        for (const auto& entry : first.bundle.members)
            require(entry.name.find(marker) == std::string::npos, "Excluded value in name");
    }
    const auto manifest = member(first.bundle, "manifest.txt");
    require(first.bundle.members.size() == 4 && manifest.ends_with("commentary none\n"),
            "Unreviewed commentary included");
    for (auto name : {"left.txt", "right.txt", "result.txt"})
        require(manifest.find(name) != manifest.npos && !member(first.bundle, name).empty(),
                "Unresolved manifest reference");
    require(!first.resolve({Side::left, a.ordinal}), "Project ordinal resolved as a line");
    require(first.left.size() == 3 && first.right.size() == 2, "Repeated occurrence lost");

    a.ordinal = 44;
    a.route = "new-route";
    a.request_fields.clear();
    a.response_fields.clear();
    a.case_id.reset();
    a.evidence = {};
    auto other = choose();
    other.commentary = {"A different local note"};
    require(project(other).bundle.bytes == first.bundle.bytes, "Metadata influenced output");

    other.commentary = {"Recipient approved example", include};
    const auto reviewed = project(other);
    require(
        member(reviewed.bundle, "manifest.txt").ends_with("commentary reviewed commentary.txt\n") &&
            member(reviewed.bundle, "commentary.txt") == "Recipient approved example",
        "Reviewed commentary reference missing");
    require(member(reviewed.bundle, "result.txt") == member(first.bundle, "result.txt"),
            "Commentary changed the comparison");
    a.text.clear();
    b.text.clear();
    references(first, Side::left, "café\r\ncafé\nexpress");
    references(first, Side::right, "café\nexpress\n");
    references(reviewed, Side::left, "café\r\ncafé\nexpress");
    references(reviewed, Side::right, "café\nexpress\n");
}
} // namespace

int main() try {
    markers();
    missing({{"not approved"}, {"right", include}});
    missing({{"left", include}, {"not approved"}});
    missing({{"left", include}, {"right", include}, {std::nullopt, include}});
    har::Record row{1,
                    "GET",
                    "delivery",
                    200,
                    1.0,
                    har::MediaType::text_plain,
                    har::BodyState::removed,
                    "OMIT_REMOVED_79"};
    for (const auto state : {har::BodyState::removed, har::BodyState::truncated,
                             har::BodyState::unavailable, har::BodyState::unsupported}) {
        row.body = state;
        missing({RecipientText::saved(row, include), {"right", include}});
        missing({{"left", include}, {"right", include}, RecipientText::saved(row, include)});
        const auto omitted =
            project({{"left", include}, {"right", include}, RecipientText::saved(row, omit)});
        require(omitted.bundle.members.size() == 4, "Omitted unavailable commentary included");
    }
    const auto empty = project({{"", include}, {"", include}});
    references(empty, Side::left, "");
    references(empty, Side::right, "");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
