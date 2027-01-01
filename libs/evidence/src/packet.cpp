#include "mapp/packet.hpp"
#include "mapp/project.hpp"
#include "mapp/utf8.hpp"

#include <map>
#include <utility>

namespace mapp::evidence {
namespace {
bool label(std::string_view value) {
    if (value.size() > 1024 || value.find_first_not_of(' ') == value.npos)
        return false;
    while (!value.empty()) {
        const auto width = scalar_width(value);
        if (!width || static_cast<unsigned char>(value.front()) < 32 || value.front() == 127)
            return false;
        value.remove_prefix(width);
    }
    return true;
}

struct Plan {
    PacketInventory inventory;
    FrozenSelection inputs;
};

std::variant<Plan, PacketError> plan(const PacketSelection& selection) {
    const auto& [name, question, source, rows, a, b, notes, reviewed] = selection;
    if (!label(name) || !label(question) || !label(source.project) || source.number <= 0)
        return PacketError::invalid_label;
    constexpr std::size_t limit = 4096;
    if (rows.size() > limit || notes.size() > limit - rows.size())
        return PacketError::item_limit;
    std::map<std::size_t, const har::Record*> ordered;
    for (const auto& row : rows)
        if (!row.ordinal || !ordered.emplace(row.ordinal, &row).second)
            return PacketError::ambiguous_source;
    if (a.ordinal == b.ordinal || !ordered.contains(a.ordinal) || !ordered.contains(b.ordinal))
        return PacketError::invalid_pair;

    PacketInventory list{
        std::string(name), std::string(question), source.project, source.number, a, b, {}, {}, {},
        reviewed};
    FrozenSelection input;
    for (const auto& [ordinal, row] : ordered) {
        const auto omit = [&](OmittedField field) { list.omitted.push_back({ordinal, field}); };
        if (ordinal != a.ordinal && ordinal != b.ordinal) {
            omit(OmittedField::unrelated_record);
            continue;
        }
        const bool left = ordinal == a.ordinal;
        auto& text = left ? input.left : input.right;
        text = RecipientText::saved(*row, left ? a.decision : b.decision);
        if (text.approved())
            list.included.push_back(ordinal);
        else
            omit(text.text ? OmittedField::withheld_text : OmittedField::unavailable_text);
        // Keep only field categories locally. Even their labels can be private.
        omit(OmittedField::method);
        omit(OmittedField::route);
        omit(OmittedField::status);
        omit(OmittedField::duration);
        if (!row->request_fields.empty())
            omit(OmittedField::request_fields);
        if (!row->response_fields.empty())
            omit(OmittedField::response_fields);
        if (row->timing)
            omit(OmittedField::timing);
        if (row->original_bytes())
            omit(OmittedField::original_bytes);
        if (row->case_id)
            omit(OmittedField::case_id);
    }

    // A project-scoped result number alone cannot establish relevance.
    std::map<std::int64_t, const ComparisonNote*> matches;
    for (const auto& note : notes) {
        if (note.source != source)
            continue;
        if (note.result <= 0 || !matches.emplace(note.result, &note).second)
            return PacketError::invalid_note;
    }
    for (const auto& [result, note] : matches) {
        if (note->a != a.ordinal || note->b != b.ordinal ||
            note->selection.profile != SavedProfile::lines_v1 || note->note.empty())
            continue;
        list.relevant_notes.push_back(result);
        if (result == reviewed)
            input.commentary = {note->note, Disclosure::include};
    }
    if (reviewed && !input.commentary.approved())
        return PacketError::invalid_note;
    return Plan{std::move(list), input};
}
} // namespace

std::variant<ReviewPacket::Preview, PacketError>
ReviewPacket::prepare(const PacketSelection& selection) {
    invalidate();
    auto result = plan(selection);
    if (const auto* error = std::get_if<PacketError>(&result))
        return *error;
    auto& next = std::get<Plan>(result);
    preview = std::make_shared<const PacketPreview>(PacketPreview{
        std::move(next.inventory), review.prepare(next.inputs, ExportMode::reproducible)});
    return preview;
}

void ReviewPacket::invalidate() noexcept {
    preview.reset();
    review.invalidate();
}

bool ReviewPacket::approve(const Preview& seen) noexcept {
    return preview && preview == seen && review.approve(seen->comparison);
}

std::optional<std::string> ReviewPacket::approved_bytes(const PacketSelection& current) & {
    if (!preview)
        return {};
    auto result = plan(current);
    const auto* now = std::get_if<Plan>(&result);
    if (!now || now->inventory != preview->inventory) {
        invalidate();
        return {};
    }
    return review.approved_bytes(now->inputs, ExportMode::reproducible);
}
} // namespace mapp::evidence
