#include "mapp/pinned.hpp"

#include <iostream>
#include <string>
#include <string_view>

namespace {
using namespace mapp;
using namespace std::string_view_literals;
using enum ValueProfile;

bool agrees(ValueProfile profile, std::string_view a, std::string_view b, bool expected) {
    auto check = [&](auto left, auto right) {
        auto result = compare_values(profile, left, right);
        auto* view = std::get_if<ValueView>(&result);
        return view && view->agree == expected;
    };
    return check(a, b) && check(b, a);
}

bool atPath(std::string_view a, std::string_view b, std::string_view path) {
    auto check = [&](auto left, auto right) {
        const auto result = compare_values(json, left, right);
        const auto* view = std::get_if<ValueView>(&result);
        return view && view->agree == path.empty() && view->first_difference == path;
    };
    return check(a, b) && check(b, a);
}

bool rejects(ValueProfile profile, std::string_view bad, ProfileError reason) {
    auto check = [&](auto a, auto b, Side side) {
        auto result = compare_values(profile, a, b);
        auto* error = std::get_if<ProfileFailure>(&result);
        return error && error->reason == reason && error->side == side;
    };
    return check(bad, "null"sv, Side::left) && check("null"sv, bad, Side::right) &&
           check(bad, bad, Side::left);
}
} // namespace

int main() {
    const auto bytes = profile_pin(SavedProfile::preserved_bytes_v1);
    const auto fields = profile_pin(SavedProfile::http_fields_v1);
    const auto lines = profile_pin(SavedProfile::lines_v1);
    const auto json_pin = profile_pin(SavedProfile::json_v1);
    const PreservedInput octets{"abc"};
    const har::Field selected{1, "X-Option", har::FieldState::present, "saved"};
    const FieldSelection headers{{&selected, 1}, {}};
    auto blocked = [](ProfilePin pin, ProfileInput a, ProfileInput b, InvalidRequest reason) {
        auto result = compare_pinned(pin, a, b);
        auto* problem = std::get_if<ProfileProblem>(&result);
        return problem && problem->reason == reason && !problem->explanation.empty();
    };
    auto newer = json_pin, changed = json_pin;
    ++newer.version;
    changed.options = "arrays=unordered";
    if (!blocked(newer, "{}", "{}", InvalidRequest::unsupported_profile) ||
        !blocked(changed, "{}", "{}", InvalidRequest::unsupported_profile) ||
        !blocked(bytes, octets, "abc", InvalidRequest::conflicting_assumptions) ||
        !blocked(fields, "abc", headers, InvalidRequest::conflicting_assumptions) ||
        !blocked(lines, headers, headers, InvalidRequest::conflicting_assumptions) ||
        !blocked(json_pin, octets, octets, InvalidRequest::conflicting_assumptions)) {
        std::cerr
            << "A profile must reject unknown rules or incompatible inputs before comparison\n";
        return 1;
    }
    const auto same = Outcome{Decision::agree};
    const auto missing = compare_pinned(bytes, octets, PreservedInput{});
    const auto ordered = compare_pinned(lines, "a\n", "a");
    const auto arrays = compare_pinned(json_pin, "[1,2]", "[2,1]");
    if (std::get<ByteComparison>(compare_pinned(bytes, octets, octets)).outcome != same ||
        std::get<ByteComparison>(missing).outcome != Outcome{Incomplete::missing_input} ||
        std::get<FieldComparison>(compare_pinned(fields, headers, headers)).summary.overall !=
            same ||
        std::get<ExactAlignment>(std::get<AlignmentResult>(ordered)).choices.size() != 1 ||
        std::get<ValueView>(std::get<ValueResult>(arrays)).agree) {
        std::cerr << "The pinned version must select its representation's matching rules\n";
        return 1;
    }
    constexpr auto a = "standard\nstandard\nexpress\n"sv;
    constexpr auto b = "standard\nexpress\n"sv;
    const auto result = compare_values(distinct, a, b);
    const auto* view = std::get_if<ValueView>(&result);
    if (!view || !view->agree || view->before_count != 2 || view->after_count != 2 ||
        view->before != "express × 1\nstandard × 2" || view->after != "express × 1\nstandard × 1" ||
        !agrees(distinct, a, "express\r\nstandard", true) ||
        !agrees(distinct, "a\nb", "a\nc", false) || !agrees(distinct, "", "\n", false) ||
        !agrees(distinct, "a", "A", false) || !agrees(distinct, "", "", true)) {
        std::cerr << "Distinct values must retain visible counts but ignore order and repeats\n";
        return 1;
    }
    if (!agrees(preserved, a, b, false) || !agrees(preserved, "a\r\n", "a\n", false) ||
        !agrees(preserved, "a\0b"sv, "a\0c"sv, false) ||
        !agrees(preserved, "e\u0301", "\u00e9", false) || !agrees(preserved, a, a, true) ||
        !agrees(preserved, "", "", true)) {
        std::cerr << "Preserved text must compare every available UTF-8 byte\n";
        return 1;
    }
    const auto escaped = compare_values(preserved, "\ufeffa\u00a0b\u2028", "a b\n");
    const auto* shown = std::get_if<ValueView>(&escaped);
    if (!shown || shown->agree || shown->before != "\\ufeffa\\u00a0b\\u2028") {
        std::cerr << "Unicode separators and a leading BOM must stay visible\n";
        return 1;
    }
    const auto controls = compare_values(distinct, "a\xc2\x85\u202e", "a\u2066");
    const auto* counts = std::get_if<ValueView>(&controls);
    const auto bidi = compare_values(json, R"("\u061c\u200f\u202e\u2069\u009f")",
                                     "\"\u061c\u200f\u202e\u2069\xc2\x9f\"");
    const auto* decoded = std::get_if<ValueView>(&bidi);
    if (!counts || counts->agree || counts->before != "a\\u0085\\u202e × 1" ||
        counts->after != "a\\u2066 × 1" || !decoded || !decoded->agree ||
        decoded->before != R"("\u061c\u200f\u202e\u2069\u009f")" ||
        decoded->after != decoded->before) {
        std::cerr << "Show control and direction marks without changing the display order\n";
        return 1;
    }
    if (!agrees(json, "9007199254740992", "9007199254740993", false) ||
        !agrees(json, "-9223372036854775808", "9223372036854775807", false)) {
        std::cerr << "Adjacent integers and signed endpoints must compare exactly\n";
        return 1;
    }
    if (!atPath("9007199254740992", "9007199254740993", "$") || !atPath("-0", "0", "") ||
        !atPath("[]", "{}", "$") ||
        !atPath(R"({"a":[1,2],"b":0})", R"({"b":0,"\u0061":[1,2]})", "") ||
        !atPath(R"({"a":[1,2],"b":0})", R"({"b":0,"a":[2,1]})", R"($["a"][0])") ||
        !atPath(R"({"z":0,"a":[1,{"b":[0,1,2]}]})", R"({"a":[1,{"b":[0,2,1]}],"z":1})",
                R"($["a"][1]["b"][1])") ||
        !atPath(R"({"z":0,"a":null})", R"({"b":0,"z":0})", R"($["a"])") ||
        !atPath(R"({"":null})", "{}", R"($[""])") || !atPath("[1,null]", "[1]", "$[1]") ||
        !atPath(R"({"0":true})", R"({"0":"true"})", R"($["0"])") ||
        !atPath(R"({"k\"\\\n\u0000":1})", R"({"k\"\\\n\u0000":2})", R"($["k\"\\\n\u0000"])") ||
        !atPath(R"({"a/b~":1})", R"({"a/b~":2})", R"($["a/b~"])")) {
        std::cerr << "First differing JSON path must be typed, symmetric and deterministic\n";
        return 1;
    }
    using enum ProfileError;
    const auto tree = display_json(R"({"z":false,"a\n":[9007199254740993,"café"]})");
    const auto* root = std::get_if<JsonDisplay>(&tree);
    if (!root || root->step != "$" || root->value != "{}" || root->children.size() != 2 ||
        root->children[0].step != R"(["a\n"])" || root->children[0].value != "[]" ||
        root->children[0].children.size() != 2 ||
        root->children[0].children[0].value != "9007199254740993" ||
        root->children[0].children[1].step != "[1]" ||
        root->children[0].children[1].value != "\"café\"" ||
        std::get<JsonDisplay>(display_json("null")).value != "null" ||
        std::get<ProfileError>(display_json(R"({"a":1,"\u0061":2})")) != duplicate_key ||
        std::get<ProfileError>(display_json("1.5")) != unsupported_number ||
        std::get<ProfileError>(display_json("\xff")) != invalid_text) {
        std::cerr << "JSON display paths and values must follow the comparison profile\n";
        return 1;
    }
    const auto late = compare_values(json, "[0,1]", "[1,9223372036854775808]");
    const auto* unsupported = std::get_if<ProfileFailure>(&late);
    if (!unsupported || unsupported->reason != unsupported_number ||
        unsupported->side != Side::right ||
        !rejects(json, "[0,-9223372036854775809]", unsupported_number) ||
        !rejects(json, std::string(10000, '9'), unsupported_number)) {
        std::cerr << "A later precision failure must suppress any earlier difference\n";
        return 1;
    }
    for (auto profile : {preserved, distinct, json}) {
        if (!rejects(profile, "\xc0\x80"sv, invalid_text) ||
            !rejects(profile, std::string(1024 * 1024 + 1, 'a'), limit)) {
            std::cerr << "Invalid or excessive input must leave the comparison unresolved\n";
            return 1;
        }
    }
    if (!agrees(json, R"({"b":0,"a":[true,"a",null]})",
                R"( { "a":[true,"\u0061",null], "b": -0 } )", true) ||
        !agrees(json, R"({"a":[1,2]})", R"({"a":[2,1]})", false) ||
        !agrees(json, R"("42")", "42", false) || !agrees(json, "false", "null", false) ||
        !agrees(json, R"("\uD83D\uDE00")", "\"\U0001f600\"", true) ||
        !agrees(json, R"(["\n","\u0000"])", R"(["\\n","\u0000"])", false) ||
        !agrees(json, R"([{"a":1},{"a":2}])", R"([{"a":1},{"a":2}])", true) ||
        !agrees(json, "-999999999999999", "999999999999999", false)) {
        std::cerr << "JSON must compare typed values, decoded strings and ordered arrays\n";
        return 1;
    }
    for (auto bad :
         {R"({"x":1,"x":2})", R"({"obj":{"a":1,"\u0061":2}})", R"([{"x":{"a":1,"a":1}}])",
          R"({"\u0000":1,"\u0000":2})", "{\"\U0001f600\":1,\"\\ud83d\\ude00\":2}"}) {
        if (!rejects(json, bad, duplicate_key)) {
            std::cerr << "A duplicate name must never give a content verdict\n";
            return 1;
        }
    }
    for (auto bad :
         {"", "01", "+1", "1.", "1e", "1e+", "1.e3", "1.0x", "1.2.3", "[1,]", "true false",
          R"({"x":})", R"("\uD800")", R"("\uDD00")", R"("\q")", "[", "{"}) {
        if (!rejects(json, bad, invalid_json)) {
            std::cerr << "Malformed JSON must never give a content verdict\n";
            return 1;
        }
    }
    const auto nested = std::string(32, '[') + "0" + std::string(32, ']');
    std::string many = "[0";
    for (int i = 1; i < 65536; ++i)
        many += ",0";
    many += ']';
    if (!agrees(json, nested, nested, true) || !rejects(json, many, limit) ||
        !rejects(json, "null\0x"sv, invalid_json) || !rejects(json, "1.0", unsupported_number) ||
        !rejects(json, "1e5", unsupported_number) ||
        !rejects(json, "-1.00e+2", unsupported_number) ||
        !rejects(json, "-9223372036854775809", unsupported_number) ||
        !rejects(json, "9223372036854775808", unsupported_number) ||
        !rejects(json, std::string(33, '[') + "0" + std::string(33, ']'), limit) ||
        !rejects(distinct, std::string(100001, '\n'), limit)) {
        std::cerr << "Refuse unsupported precision and complexity before equality\n";
        return 1;
    }
    std::cout << "Profiles: preserved bytes, distinct counts, JSON values and refusals passed\n";
}
