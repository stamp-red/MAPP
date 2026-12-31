#pragma once

#include "mapp/har.hpp"

#include <compare>

namespace mapp::events {
enum class Protocol { websocket, sse };
enum class Direction { sent, received };

struct Stream {
    Protocol protocol;
    std::string label;
    auto operator<=>(const Stream&) const = default;
};

struct Approval {
    Stream stream;
    har::Permission data = har::Permission::omit;
    bool timing = false;
};
// Local decisions bound to the exact input and its one-based physical lines.
using Review = std::map<std::size_t, Approval>;

struct Event {
    std::size_t ordinal;
    Stream stream;
    Direction direction;
    std::optional<har::StartTime> at, end;
    har::BodyState data;
    std::string text;
    bool operator==(const Event&) const = default;
};

using Record = std::variant<Event, har::Rejection>;
struct Transcript {
    std::vector<Record> records;
    [[nodiscard]] std::map<Stream, std::vector<std::size_t>> groups() const;
    bool operator==(const Transcript&) const = default;
};

using Result = std::variant<har::ArchiveError, Transcript>;
[[nodiscard]] Result import_transcript(std::istream& source, const Review& review = {},
                                       har::Limits limits = {}, std::stop_token stop = {});
} // namespace mapp::events
