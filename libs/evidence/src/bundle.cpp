#include "mapp/bundle.hpp"
#include "comparison.hpp"
#include "mapp/input.hpp"
#include "mapp/utf8.hpp"

#include <openssl/evp.h>

#include <array>
#include <utility>

namespace mapp::evidence {
std::optional<std::string> content_digest(std::string_view bytes) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    std::size_t length = 0;
    if (EVP_Q_digest(nullptr, "SHA256", nullptr, bytes.empty() ? "" : bytes.data(), bytes.size(),
                     digest.data(), &length) != 1 ||
        length != 32)
        return {};
    constexpr auto hex = "0123456789abcdef";
    std::string text;
    text.reserve(length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        text += hex[digest[i] >> 4];
        text += hex[digest[i] & 15];
    }
    return text;
}

namespace {
std::string manifest(bool reviewed) {
    constexpr auto pin = profile_pin(SavedProfile::lines_v1);
    std::string text = "mappbundle 1\nprofile lines-v1\noptions ";
    text += pin.options;
    text += "\nleft left.txt\nright right.txt\nresult result.txt\n";
    text += reviewed ? "commentary reviewed commentary.txt\n" : "commentary none\n";
    return text;
}

std::string result_text(std::size_t left, std::size_t right, std::size_t retained) {
    const bool agree =
        describe(lines_outcome(left, right, retained)).conclusion == Conclusion::agree;
    std::string text = "completion exact\n";
    text += agree ? "conclusion agree\n" : "conclusion different\n";
    text += "left " + std::to_string(left) + "\nright " + std::to_string(right);
    text += "\nretained " + std::to_string(retained);
    text += "\ndeletions " + std::to_string(left - retained);
    text += "\ninsertions " + std::to_string(right - retained);
    text += agree ? "\nThe ordered line values agree.\n" : "\nThe ordered line values differ.\n";
    return text;
}

Serialization encode(const ApprovedLines& selection, std::string_view result) {
    const auto rules = manifest(selection.reviewed_commentary.has_value());
    const std::array<std::pair<std::string_view, std::string_view>, max_members> files{{
        {"manifest.txt", rules},
        {"left.txt", *selection.left},
        {"right.txt", *selection.right},
        {"result.txt", result},
        {"commentary.txt", selection.reviewed_commentary.value_or("")},
    }};
    const auto count = selection.reviewed_commentary ? files.size() : files.size() - 1;
    SerializedBundle bundle;
    bundle.bytes = "mapp-frame 1\nentries " + std::to_string(count) + "\n";
    for (std::size_t i = 0; i < count; ++i) {
        const auto [name, bytes] = files[i];
        if (bytes.size() > max_member_bytes)
            return SerializeError::byte_limit;
        auto digest = content_digest(bytes);
        if (!digest)
            return SerializeError::digest_failure;
        bundle.bytes += "entry ";
        bundle.bytes += name;
        bundle.bytes += " " + std::to_string(bytes.size()) + " " + *digest + "\n";
        bundle.members.push_back({std::string(name), 0, bytes.size(), std::move(*digest)});
    }
    // The full inventory precedes the payloads. Lengths delimit arbitrary UTF-8 bytes.
    bundle.bytes += '\n';
    if (bundle.bytes.size() > max_inventory_bytes)
        return SerializeError::byte_limit;
    for (std::size_t i = 0; i < count; ++i) {
        bundle.members[i].offset = bundle.bytes.size();
        if (!files[i].second.empty())
            bundle.bytes += files[i].second;
    }
    return bundle;
}
} // namespace

Serialization serialize(const ApprovedLines& selection) {
    if (selection.version != 1)
        return SerializeError::unsupported_version;
    if (selection.profile != profile_pin(SavedProfile::lines_v1))
        return SerializeError::unsupported_profile;
    if (selection.reviewed_commentary) {
        auto text = *selection.reviewed_commentary;
        if (text.empty())
            return SerializeError::empty_commentary;
        if (text.size() > max_member_bytes)
            return SerializeError::byte_limit;
        while (!text.empty()) {
            const auto width = scalar_width(text);
            if (!width)
                return SerializeError::invalid_utf8;
            text.remove_prefix(width);
        }
    }

    const auto measured = detail::measure(selection.left, selection.right);
    if (const auto* error = std::get_if<SerializeError>(&measured))
        return *error;
    const auto [left, right, retained] = std::get<detail::Counts>(measured);
    return encode(selection, result_text(left, right, retained));
}

std::variant<detail::Counts, SerializeError>
detail::measure(std::optional<std::string_view> first, std::optional<std::string_view> second) {
    constexpr ComparisonLimits limits{max_member_bytes, max_sequence_lines,
                                      (max_sequence_lines + 1) * (max_sequence_lines + 1)};
    // Validate all included text before offering a summary for a missing side.
    // A present, empty sequence is distinct from an absent Source.
    const auto left = first ? parse_lines(Side::left, *first, limits) : ParsedInput{Source{}};
    const auto right = second ? parse_lines(Side::right, *second, limits) : ParsedInput{Source{}};
    for (const auto* input : {&left, &right}) {
        if (const auto* error = std::get_if<InputFailure>(input)) {
            switch (error->reason) {
            case InputError::invalid_utf8:
                return SerializeError::invalid_utf8;
            case InputError::byte_limit:
                return SerializeError::byte_limit;
            case InputError::line_limit:
                return SerializeError::line_limit;
            case InputError::read_failure:
                return SerializeError::incomplete_comparison;
            }
        }
    }
    const auto& a = std::get<Source>(left);
    const auto& b = std::get<Source>(right);
    if (!a || !b)
        return SerializeError::missing_input;
    const auto comparison = compare_lines(a, b, limits);
    const auto* exact = std::get_if<ExactAlignment>(&comparison);
    if (!exact)
        return SerializeError::incomplete_comparison;
    return Counts{a->size(), b->size(), exact->choices.size()};
}
} // namespace mapp::evidence
