#include "mapp/frame.hpp"
#include "mapp/packet.hpp"
#include "mapp/project.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
using namespace mapp;
using namespace mapp::evidence;
using enum Disclosure;

void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

ReviewPacket::Preview prepare(ReviewPacket& packet, const PacketSelection& selection) {
    return std::get<ReviewPacket::Preview>(packet.prepare(selection));
}

void packet_review() {
    const Revision source{"PRIVATE_PROJECT", 7};
    har::Snapshot snapshot;
    snapshot.rows = {{1, "GET", "PRIVATE_ROUTE", 200, 1, har::MediaType::text_plain,
                      har::BodyState::present, "standard"},
                     {3, "GET", "delivery", 200, 1, har::MediaType::text_plain,
                      har::BodyState::present, "PRIVATE_UNUSED"},
                     {4, "GET", "delivery", 200, 1, har::MediaType::text_plain,
                      har::BodyState::present, "express"}};
    snapshot.rows[0].request_fields = {{1, "X-Private", har::FieldState::present, "PRIVATE_VALUE"}};
    snapshot.rows[0].evidence = har::PreservedBytes{"PRIVATE_BYTES"};
    const std::vector<ComparisonNote> notes{
        {source, 4, 1, {}, "PRIVATE_TITLE", "PRIVATE_AUTHOR", "PRIVATE_TAG", "Reviewed", true, 9},
        {source, 4, 1, {}, "Draft", "A", "", "PRIVATE_DRAFT", false, 5},
        {source, 1, 4, {}, "Reverse", "A", "", "PRIVATE_REVERSE", false, 4},
        {source, 4, 1, {SavedProfile::json_v1}, "JSON", "A", "", "PRIVATE_PROFILE", false, 3},
        {{"PRIVATE_PROJECT", 6}, 4, 1, {}, "Old", "A", "", "PRIVATE_OLD", false, 2},
        {{"other", 7}, 4, 1, {}, "Other", "A", "", "PRIVATE_OTHER", false, 9},
    };
    const auto original_rows = snapshot.rows;
    const auto original_notes = notes;
    const PacketSelection initial{"PRIVATE_SELECTION", "PRIVATE_QUESTION", source, snapshot.rows,
                                  {4, include},        {1, include},       notes,  9};
    ReviewPacket packet;
    const auto seen = prepare(packet, initial);
    const auto& list = seen->inventory;
    require(list.name == initial.name && list.question == initial.question && list.revision == 7 &&
                list.project == source.project,
            "Missing local question or identity");
    require(list.included == std::vector<std::size_t>{1, 4} &&
                list.relevant_notes == std::vector<std::int64_t>{5, 9} && list.reviewed_note == 9,
            "Wrong records or notes");
    using enum OmittedField;
    require(list.omitted == std::vector<PacketOmission>{{1, method},
                                                        {1, route},
                                                        {1, status},
                                                        {1, duration},
                                                        {1, request_fields},
                                                        {1, original_bytes},
                                                        {3, unrelated_record},
                                                        {4, method},
                                                        {4, route},
                                                        {4, status},
                                                        {4, duration}},
            "Incorrect omission inventory");
    require(!packet.approved_bytes(initial) && packet.approve(seen), "Missing initial review");
    const auto bytes = packet.approved_bytes(initial).value();
    const auto frame = std::get<ValidatedFrame>(validate_frame(bytes));
    require(bytes.find("PRIVATE_") == bytes.npos && frame.member("left.txt") == "express" &&
                frame.member("right.txt") == "standard" &&
                frame.member("commentary.txt") == "Reviewed",
            "Wrong recipient payload");
    require(snapshot.rows == original_rows && notes == original_notes,
            "Snapshot or notes modified");

    auto rows = original_rows;
    auto reordered = notes;
    std::ranges::reverse(rows);
    std::ranges::reverse(reordered);
    PacketSelection selection{initial.name, initial.question, source,    rows,
                              initial.a,    initial.b,        reordered, initial.reviewed_note};
    const auto again = prepare(packet, selection);
    require(again->inventory == list && again->comparison->bytes() == bytes &&
                !packet.approve(seen) && packet.approve(again),
            "Unstable plan or stale preview");
    selection.question = "Different question";
    require(!packet.approved_bytes(selection) && !packet.approve(again), "Question kept approval");
    require(packet.approve(prepare(packet, selection)), "Question could not be reviewed");
    selection.reviewed_note.reset();
    require(!packet.approved_bytes(selection), "Changed note kept approval");
    const auto bare = prepare(packet, selection);
    require(packet.approve(bare) &&
                packet.approved_bytes(selection)->find("Reviewed") == bytes.npos,
            "Unselected note included");
    rows.front().text = "pickup";
    require(!packet.approved_bytes(selection), "Changed field kept approval");
    require(packet.approve(prepare(packet, selection)), "Cannot approve replacement");
    selection.a.decision = omit;
    require(!packet.approved_bytes(selection), "Withheld field kept approval");
    const auto blocked = prepare(packet, selection);
    require(!packet.approve(blocked) && !blocked->comparison->bytes() &&
                blocked->inventory.included == std::vector<std::size_t>{1} &&
                std::ranges::find(blocked->inventory.omitted, PacketOmission{4, withheld_text}) !=
                    blocked->inventory.omitted.end(),
            "Incomplete packet was exported");
    selection.a.decision = include;
    require(packet.approve(prepare(packet, selection)), "Cannot approve restored selection");
    for (auto unrelated : {2, 3, 4, 99}) {
        selection.reviewed_note = unrelated;
        require(std::get<PacketError>(packet.prepare(selection)) == PacketError::invalid_note,
                "Unrelated note accepted");
    }
    selection.reviewed_note.reset();
    require(!packet.approved_bytes(selection), "Failed preparation resurrected approval");
    rows.back().ordinal = rows.front().ordinal;
    require(std::get<PacketError>(packet.prepare(selection)) == PacketError::ambiguous_source,
            "Ambiguous occurrence accepted");
    rows = original_rows;
    selection.b = {2, include};
    require(std::get<PacketError>(packet.prepare(selection)) == PacketError::invalid_pair,
            "Missing ordinal replaced by neighbor");
    selection.b = {1, include};
    rows.front().body = har::BodyState::truncated;
    const auto unavailable = prepare(packet, selection);
    require(!packet.approve(unavailable) &&
                unavailable->inventory.omitted.front() == PacketOmission{1, unavailable_text},
            "Unavailable text treated as empty");
    rows.resize(4097);
    require(std::get<PacketError>(packet.prepare(selection)) == PacketError::item_limit,
            "Unbounded selection accepted");
    selection.name = " ";
    require(std::get<PacketError>(packet.prepare(selection)) == PacketError::invalid_label,
            "Unnamed selection accepted");
}
} // namespace

int main() try {
    packet_review();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
