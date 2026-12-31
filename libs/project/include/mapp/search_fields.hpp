#pragma once

#include "mapp/project.hpp"
#include <type_traits>

namespace mapp {
// The index consumes fields from detached rows. A one-off search can borrow
// the same fields from an immutable snapshot. Never expose raw evidence.
template <class Source, class Visit> void for_each_search_field(Source& source, Visit visit) {
    if constexpr (std::is_same_v<std::remove_const_t<Source>, ComparisonNote>) {
        visit(source.name);
        visit(source.author);
        visit(source.tags);
        visit(source.note);
    } else {
        static_assert(std::is_same_v<std::remove_const_t<Source>, har::Record>);
        visit(source.method);
        visit(source.route);
        if (source.representation() != har::BodyRepresentation::unavailable)
            visit(source.text);
        if (source.case_id)
            visit(source.case_id->value);
        for (auto* side : {&source.request_fields, &source.response_fields})
            for (auto& field : *side) {
                visit(field.name);
                if (field.state == har::FieldState::present)
                    visit(field.value);
            }
    }
}
} // namespace mapp
