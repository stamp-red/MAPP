#include "mapp/har.hpp"
#include "mapp/observations.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
using namespace mapp;
using namespace mapp::evidence;
using enum Disclosure;
using enum ObservationFormat;

void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

har::Record read(const char* name, std::size_t ordinal) {
    std::ifstream input(name, std::ios::binary);
    require(input.good(), "Cannot read synthetic text");
    har::Record row{ordinal,
                    "OMIT_METHOD",
                    "/OMIT_PATH",
                    200,
                    1.0,
                    har::MediaType::text_plain,
                    har::BodyState::present,
                    {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()}};
    row.response_fields = {{1, "X-Local", har::FieldState::present, "OMIT_FIELD"}};
    row.case_id = har::CaseId{"OMIT_CASE", "id", "OMIT_POLICY"};
    return row;
}

void check(ObservationFormat format, FrozenSelection pair, const char* name) {
    ExportReview review;
    const auto render = [&] { return export_observations(review, pair, format); };
    const auto approve = [&](ExportMode mode) {
        const auto preview = review.prepare(pair, mode);
        require(!render(), "Unapproved export");
        require(review.approve(preview), "Expected an approvable preview");
    };
    approve(ExportMode::summary);
    require(!render(), "A summary disclosed inputs");
    approve(ExportMode::reproducible);
    const auto bytes = render();
    require(bytes && bytes == render(), "Unstable export");
    require(bytes->find("OMIT_") == std::string::npos, "Hidden field returned");

    pair.right.decision = omit;
    require(!render(), "Withheld text returned");
    pair.right.decision = include;
    require(!render(), "Restoring the selection revived approval");
    pair.commentary.decision = include;
    approve(ExportMode::reproducible);
    require(render() == bytes, "Commentary changed the exported observations");
    pair.commentary.text = "OMIT_CHANGED";
    require(!render(), "Commentary changed without fresh approval");
    approve(ExportMode::reproducible);
    pair.left.text = "OMIT_EDIT\n";
    require(!render(), "Stale input approval");

    std::ofstream out(name, std::ios::binary);
    out.write(bytes->data(), static_cast<std::streamsize>(bytes->size()));
    out.close();
    require(out.good(), "Cannot write observation export");
}
} // namespace

int main() try {
    const auto a = read("left.txt", 9001), b = read("right.txt", 9002);
    const FrozenSelection pair{
        RecipientText::saved(a, include), RecipientText::saved(b, include), {"OMIT_NOTE", omit}};
    check(json, pair, "observations.json");
    check(csv, pair, "observations.csv");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
