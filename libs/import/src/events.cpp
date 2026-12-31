#include "mapp/events.hpp"
#include "body_policy.hpp"
#include "json.hpp"

#include <sstream>
#include <utility>

namespace mapp::events {
namespace {
using har::ArchiveError;
using har::BodyState;
using har::Reason;
using har::Rejection;

Record parse(std::string line, std::size_t ordinal, const Approval* choice, std::stop_token stop) {
    const auto size = line.size();
    std::istringstream input(std::move(line));
    har::detail::Json json(input, size, stop);
    std::string format, protocol, stream, direction;
    std::optional<std::string> data;
    std::optional<har::StartTime> at, end;
    bool encoded = false;

    json.next();
    json.object([&](std::string_view key) {
        if (key == "format")
            format = json.string();
        else if (key == "protocol")
            protocol = json.string();
        else if (key == "stream")
            stream = json.string();
        else if (key == "direction")
            direction = json.string();
        else if (key == "data")
            data = json.string();
        else if (key == "encoding") {
            (void)json.string();
            encoded = true;
        } else if (choice && choice->timing && (key == "at" || key == "end")) {
            auto& time = key == "at" ? at : end;
            time = har::parse_start_time(json.string());
            if (!time)
                throw ArchiveError::malformed;
        } else {
            json.skip();
        }
    });
    if (json.next() != std::char_traits<char>::eof() || format != "events-v1" ||
        (protocol != "websocket" && protocol != "sse") || !har::valid_label(stream) ||
        (direction != "received" && direction != "sent") ||
        (protocol == "sse" && direction != "received") || (at && end && end->utc < at->utc))
        return Rejection{ordinal, Reason::invalid};

    const auto type = protocol == "websocket" ? Protocol::websocket : Protocol::sse;
    if (!choice || choice->stream.protocol != type || choice->stream.label != stream)
        return Rejection{ordinal, Reason::excluded};

    Event event{ordinal,
                choice->stream,
                direction == "sent" ? Direction::sent : Direction::received,
                std::move(at),
                std::move(end),
                har::detail::reviewed_body(choice->data, data.has_value(), !encoded),
                {}};
    if (event.data == BodyState::present)
        event.text = std::move(*data);
    return event;
}
} // namespace

std::map<Stream, std::vector<std::size_t>> Transcript::groups() const {
    std::map<Stream, std::vector<std::size_t>> index;
    for (const auto& record : records)
        if (const auto* event = std::get_if<Event>(&record))
            index[event->stream].push_back(event->ordinal);
    return index;
}

Result import_transcript(std::istream& source, const Review& review, har::Limits limits,
                         std::stop_token stop) {
    Transcript result;
    std::string line;
    bool oversized = false;
    auto finish = [&] {
        const auto ordinal = result.records.size() + 1;
        if (oversized) {
            result.records.emplace_back(Rejection{ordinal, Reason::oversize});
        } else {
            const auto found = review.find(ordinal);
            const auto* choice = found == review.end() ? nullptr : &found->second;
            try {
                result.records.push_back(parse(std::move(line), ordinal, choice, stop));
            } catch (ArchiveError error) {
                if (error != ArchiveError::malformed)
                    throw;
                result.records.emplace_back(Rejection{ordinal, Reason::invalid});
            }
        }
        line.clear();
        oversized = false;
    };

    // Never let an unterminated or rejected record grow past the per-line ceiling.
    try {
        for (;;) {
            if (stop.stop_requested())
                return ArchiveError::cancelled;
            int c;
            try {
                c = source.get();
            } catch (const std::ios_base::failure&) {
                if (source.eof() && !source.bad())
                    break;
                return ArchiveError::read_failure;
            }
            if (c == std::char_traits<char>::eof()) {
                if (!source.eof() || source.bad())
                    return ArchiveError::read_failure;
                break;
            }
            if (!limits.archive_bytes || result.records.size() == limits.entries)
                return ArchiveError::limit;
            --limits.archive_bytes;
            if (c == '\n')
                finish();
            else if (line.size() == limits.entry_bytes)
                oversized = true;
            else
                line.push_back(static_cast<char>(c));
        }
        if (!line.empty() || oversized)
            finish();
    } catch (ArchiveError error) {
        return error;
    }
    if (stop.stop_requested())
        return ArchiveError::cancelled;
    return result;
}
} // namespace mapp::events
