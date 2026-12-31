#include "mapp/pinned.hpp"

namespace mapp {
namespace {
Representation representation(const ProfileInput& input) {
    if (std::holds_alternative<PreservedInput>(input))
        return Representation::bytes;
    if (std::holds_alternative<FieldSelection>(input))
        return Representation::fields;
    return Representation::text;
}
} // namespace

ProfileComparison compare_pinned(ProfilePin pin, ProfileInput left, ProfileInput right) {
    if (auto problem = check_profile(pin, representation(left), representation(right)))
        return *problem;

    using enum SavedProfile;
    if (pin.id == preserved_bytes_v1)
        return compare_bytes(std::get<PreservedInput>(left), std::get<PreservedInput>(right));
    if (pin.id == http_fields_v1)
        return compare_fields(std::get<FieldSelection>(left), std::get<FieldSelection>(right));

    const auto a = std::get<std::string_view>(left), b = std::get<std::string_view>(right);
    if (pin.id == lines_v1) {
        auto first = parse_lines(Side::left, a);
        if (auto* error = std::get_if<InputFailure>(&first))
            return *error;
        auto second = parse_lines(Side::right, b);
        if (auto* error = std::get_if<InputFailure>(&second))
            return *error;
        return compare_lines(std::get<Source>(first), std::get<Source>(second));
    }
    if (pin.id == preserved_v1)
        return compare_values(ValueProfile::preserved, a, b);
    if (pin.id == distinct_v1)
        return compare_values(ValueProfile::distinct, a, b);
    if (pin.id == json_v1)
        return compare_values(ValueProfile::json, a, b);
    return ProfileProblem{InvalidRequest::unsupported_profile, "Unsupported comparison profile."};
}
} // namespace mapp
