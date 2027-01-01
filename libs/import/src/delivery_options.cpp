#include "mapp/delivery_options.hpp"
#include "json.hpp"

#include <sstream>

namespace mapp::har {
DeliveryOptions delivery_options(const Record& row) {
    switch (row.body) {
    case BodyState::removed:
        return OptionsGap::removed;
    case BodyState::unavailable:
        return OptionsGap::unavailable;
    case BodyState::truncated:
        return OptionsGap::truncated;
    case BodyState::unsupported:
        return OptionsGap::unsupported;
    case BodyState::present:
        break;
    }
    if (row.media_type != MediaType::application_json)
        return OptionsGap::unsupported;
    if (row.representation() == BodyRepresentation::derived_display)
        return OptionsGap::derived;
    if (row.text.size() > Limits{}.entry_bytes)
        return OptionsGap::limit;
    std::istringstream input(row.text);
    detail::Json reader(input, row.text.size());
    DeliveryOptions result = OptionsGap::missing_member;
    try {
        reader.next();
        reader.object([&](const std::string& key) {
            if (key != "options") {
                reader.skip();
                return;
            }
            auto& options = result.emplace<OrderedOptions>();
            reader.array([&] {
                if (options.size() == 4096)
                    throw ArchiveError::limit;
                options.push_back(reader.string());
            });
        });
        if (reader.next() != std::char_traits<char>::eof())
            return OptionsGap::invalid_list;
    } catch (ArchiveError error) {
        return error == ArchiveError::limit ? OptionsGap::limit : OptionsGap::invalid_list;
    }
    return result;
}
} // namespace mapp::har
