#include "mapp/verify.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
using namespace mapp;
using namespace mapp::evidence;

void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

std::string read(const char* name) {
    std::ifstream input(name, std::ios::binary);
    require(input.good(), "Cannot read public fixture");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

// Rebuild the inventory after an intentional edit, independently of the
// serializer. A missing sequence has neither a row nor a payload.
struct Delivery {
    std::string manifest = read("manifest.txt"), result = read("result.txt");
    std::optional<std::string> left = read("left.txt"), right = read("right.txt");
    std::optional<std::string> commentary = read("commentary.txt");

    std::string bytes() const {
        std::string entries, payload;
        auto append = [&](const char* name, const std::string& value) {
            entries += "entry " + std::string(name) + " " + std::to_string(value.size()) + " " +
                       content_digest(value).value() + "\n";
            payload += value;
        };
        append("manifest.txt", manifest);
        if (left)
            append("left.txt", *left);
        if (right)
            append("right.txt", *right);
        append("result.txt", result);
        if (commentary)
            append("commentary.txt", *commentary);
        const auto count = 2 + left.has_value() + right.has_value() + commentary.has_value();
        return "mapp-frame 1\nentries " + std::to_string(count) + "\n" + entries + "\n" + payload;
    }
};

FrameVerification check(std::string_view bytes, std::optional<FrameError> error,
                        Integrity integrity, Reproduction reproduction) {
    const auto report = verify_frame(bytes);
    require(report.frame_error == error, "Wrong structural diagnosis");
    require(report.integrity == integrity, "Wrong integrity finding");
    require(report.reproduction == reproduction, "Wrong reproduction finding");
    const bool calculated =
        reproduction == Reproduction::matched || reproduction == Reproduction::disagreement;
    require(report.recomputed.has_value() == calculated, "Unexpected comparison outcome");
    require(report.explanation().ends_with("Author identity was not verified."),
            "Missing authorship limitation");
    return report;
}

void inventory() {
    for (bool commentary : {false, true}) {
        Delivery missing;
        if (!commentary) {
            missing.commentary.reset();
            missing.manifest.replace(missing.manifest.find("reviewed commentary.txt"),
                                     std::string::npos, "none\n");
        }
        for (int mask : {1, 2, 3}) {
            auto copy = missing;
            if (mask & 1)
                copy.left.reset();
            if (mask & 2)
                copy.right.reset();
            const auto incomplete = check(copy.bytes(), FrameError::missing_input,
                                          Integrity::unchecked, Reproduction::unchecked);
            require(incomplete.explanation().find("missing") != std::string::npos,
                    "Missing input not explained");
            require(std::get<FrameError>(inspect_frame(copy.bytes())) == FrameError::missing_input,
                    "Inspection accepted incomplete inventory");
        }
    }
    Delivery newer;
    newer.manifest.replace(0, 12, "mappbundle 2");
    check(newer.bytes(), FrameError::unsupported_version, Integrity::unchecked,
          Reproduction::unchecked);
    auto short_frame = Delivery{}.bytes();
    short_frame.pop_back();
    check(short_frame, FrameError::size_mismatch, Integrity::unchecked, Reproduction::unchecked);
}

void reproduction() {
    const Delivery original;
    const auto bytes = original.bytes();
    const auto valid = check(bytes, {}, Integrity::matched, Reproduction::matched);
    require(valid.recomputed == Outcome{Decision::different}, "Lost the delivery difference");
    const auto empty = std::get<SerializedBundle>(serialize({"", ""}));
    const auto agreement = check(empty.bytes, {}, Integrity::matched, Reproduction::matched);
    require(agreement.recomputed == Outcome{Decision::agree}, "Empty sequences are present");

    for (std::string_view field : {"lines-v1", "values=exact"}) {
        auto unknown = original;
        unknown.manifest.at(unknown.manifest.find(field)) = 'X';
        check(unknown.bytes(), {}, Integrity::matched, Reproduction::unsupported_profile);
    }
    // Keep stale digests. Even commentary and changes with identical counts matter.
    const auto payload = bytes.find("\n\n") + 2;
    for (const auto& member : {"lines-v1", "standard", "retained"}) {
        auto changed = bytes;
        changed.at(bytes.find(member, payload)) = 'X';
        check(changed, {}, Integrity::mismatch, Reproduction::unchecked);
    }
    auto changed = bytes;
    changed.back() = 'X';
    check(changed, {}, Integrity::mismatch, Reproduction::unchecked);

    // A valid but unrelated result with a fresh digest must still disagree.
    auto other = original;
    const auto unrelated = std::get<ValidatedFrame>(validate_frame(empty.bytes));
    other.result = *unrelated.member("result.txt");
    const auto disputed = check(other.bytes(), {}, Integrity::matched, Reproduction::disagreement);
    require(disputed.recomputed == valid.recomputed, "Stored result influenced recomputation");
    for (std::string_view field : {"retained 2", "values differ."}) {
        auto wrong = original;
        wrong.result.at(wrong.result.find(field) + field.size() - 1) = '1';
        check(wrong.bytes(), {}, Integrity::matched, Reproduction::disagreement);
    }
}
} // namespace

int main() try {
    inventory();
    reproduction();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
