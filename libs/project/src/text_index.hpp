#pragma once

#include "mapp/project.hpp"

#include <algorithm>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace mapp::project_detail {

// Only feed this cache from the project's validated readers. A posting identifies
// a saved row or notebook result, even if several of its fields contain a match.
class TextIndex {
    struct Document {
        TextHit hit;
        std::vector<std::string> fields;
    };

    std::vector<Document> documents;
    std::unordered_map<unsigned, std::vector<std::size_t>> postings;

    static unsigned pair_key(std::string_view text, std::size_t i) {
        return (static_cast<unsigned char>(text[i - 1]) << 8u) |
               static_cast<unsigned char>(text[i]);
    }

    void append(Document document) {
        const auto id = documents.size();
        for (const auto& text : document.fields)
            for (std::size_t i = 1; i < text.size(); ++i) {
                auto& ids = postings[pair_key(text, i)];
                if (ids.empty() || ids.back() != id)
                    ids.push_back(id);
            }
        documents.push_back(std::move(document));
    }

  public:
    std::int64_t revision = 0;
    std::int64_t result = 0;

    void add(const Revision& source, har::Snapshot snapshot) {
        for (auto& row : snapshot.rows) {
            Document document{{source, row.ordinal, 0}, {}};
            auto& fields = document.fields;
            fields.push_back(std::move(row.method));
            fields.push_back(std::move(row.route));
            if (row.representation() != har::BodyRepresentation::unavailable)
                fields.push_back(std::move(row.text));
            if (row.case_id)
                fields.push_back(std::move(row.case_id->value));
            for (auto* side : {&row.request_fields, &row.response_fields})
                for (auto& field : *side) {
                    fields.push_back(std::move(field.name));
                    if (field.state == har::FieldState::present)
                        fields.push_back(std::move(field.value));
                }
            append(std::move(document));
        }
        revision = source.number;
    }

    void add(ComparisonNote note) {
        Document document{{std::move(note.source), 0, note.result}, {}};
        document.fields.push_back(std::move(note.name));
        document.fields.push_back(std::move(note.author));
        document.fields.push_back(std::move(note.tags));
        document.fields.push_back(std::move(note.note));
        append(std::move(document));
        result = note.result;
    }

    [[nodiscard]] std::vector<TextHit> find(std::string_view literal) const {
        // Use the rarest adjacent byte pair to narrow the search. Verify the
        // full literal inside one field, including for single-byte queries.
        const std::vector<std::size_t>* candidates = nullptr;
        for (std::size_t i = 1; i < literal.size(); ++i) {
            const auto entry = postings.find(pair_key(literal, i));
            if (entry == postings.end())
                return {};
            if (!candidates || entry->second.size() < candidates->size())
                candidates = &entry->second;
        }
        std::vector<TextHit> hits;
        auto matches = [&](const std::string& field) { return field.find(literal) != field.npos; };
        const auto count = candidates ? candidates->size() : documents.size();
        for (std::size_t i = 0; i < count; ++i) {
            const auto& document = documents[candidates ? (*candidates)[i] : i];
            if (std::ranges::any_of(document.fields, matches))
                hits.push_back(document.hit);
        }
        // Incremental indexing can interleave notes and observation revisions.
        std::ranges::sort(hits, {}, [](const TextHit& hit) {
            return std::tie(hit.source.number, hit.ordinal, hit.result);
        });
        return hits;
    }
};
} // namespace mapp::project_detail
