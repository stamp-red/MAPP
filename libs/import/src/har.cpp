#include "mapp/har.hpp"
#include "json.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <string_view>
#include <utility>

namespace mapp::har {
namespace {
using detail::Json;

// Transient fields from one source entry. This type never reaches the snapshot.
struct Entry {
    bool valid = true;
    std::string method;
    std::optional<std::string> media;
    int status = 0;
    double duration = -1;
    std::optional<std::string> text;
    bool encoded = false;

    void reject_value(Json& reader) {
        valid = false;
        reader.skip();
    }

    template <class T> void numeric(Json& reader, T& target) {
        const auto first = reader.next();
        if (first != '-' && (first < '0' || first > '9')) {
            return reject_value(reader);
        }
        auto value = reader.number();
        const auto end = value.data() + value.size();
        auto parsed = std::from_chars(value.data(), end, target);
        if (parsed.ec != std::errc{} || parsed.ptr != end) {
            valid = false;
        }
    }

    void content(Json& reader, std::string_view key) {
        if (key != "text" && key != "mimeType" && key != "encoding") {
            return reader.skip();
        }
        if (reader.next() != '"') {
            return reject_value(reader);
        }
        if (key == "text") {
            text = reader.string();
        } else if (key == "mimeType") {
            media = reader.string();
        } else {
            encoded = true;
            reader.skip();
        }
    }

    void read(Json& reader) {
        if (reader.next() != '{') {
            return reject_value(reader);
        }
        reader.object([&](std::string_view key) {
            if (key == "time") {
                numeric(reader, duration);
            } else if (key == "request" && reader.next() == '{') {
                reader.object([&](std::string_view field) {
                    if (field == "method" && reader.next() == '"') {
                        method = reader.string();
                    } else {
                        reader.skip();
                    }
                });
            } else if (key == "response" && reader.next() == '{') {
                reader.object([&](std::string_view field) {
                    if (field == "status") {
                        numeric(reader, status);
                    } else if (field == "content") {
                        if (reader.next() != '{') {
                            return reject_value(reader);
                        }
                        reader.object([&](std::string_view name) { content(reader, name); });
                    } else {
                        reader.skip();
                    }
                });
            } else {
                reader.skip();
            }
        });
        constexpr std::string_view token =
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'*+-.^_\x60|~";
        valid = valid && !method.empty() && method.find_first_not_of(token) == method.npos &&
                status >= 100 && status <= 599 && std::isfinite(duration) && duration >= 0;
    }
};

MediaType media_type(std::string_view raw) {
    auto type = raw.substr(0, raw.find(';'));
    const auto first = type.find_first_not_of(" \t");
    if (first == type.npos) {
        return MediaType::unsupported;
    }
    std::string normalized(type.substr(first, type.find_last_not_of(" \t") - first + 1));
    for (char& c : normalized) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    if (normalized == "text/plain") {
        return MediaType::text_plain;
    }
    return normalized == "application/json" ? MediaType::application_json : MediaType::unsupported;
}

void admit(Snapshot& snapshot, Entry& entry, std::size_t ordinal, const Review& review) {
    const auto approved = review ? review(ordinal) : std::nullopt;
    const auto& method = entry.method;
    if (!approved || approved->method != method || approved->route.empty() ||
        approved->route.size() > 128 || (method != "GET" && method != "HEAD" && method != "POST")) {
        snapshot.skipped.push_back({ordinal, Reason::excluded});
        return;
    }
    Record row{ordinal,
               method,
               approved->route,
               entry.status,
               entry.duration,
               entry.media ? media_type(*entry.media) : MediaType::unavailable,
               BodyState::unavailable,
               {}};
    if (approved->body == Permission::redacted) {
        row.body = BodyState::removed;
    } else if (entry.text) {
        if (approved->body == Permission::omit) {
            row.body = BodyState::removed;
        } else if (entry.encoded || row.media_type == MediaType::unavailable ||
                   row.media_type == MediaType::unsupported) {
            row.body = BodyState::unsupported;
        } else if (approved->body == Permission::truncated) {
            row.body = BodyState::truncated;
        } else if (approved->body == Permission::approve) {
            row.body = BodyState::present;
            row.text = std::move(*entry.text);
        }
    }
    snapshot.route_ordinals[row.route].push_back(ordinal);
    snapshot.rows.push_back(std::move(row));
}

void entries(Json& reader, Snapshot& snapshot, const Review& review, Limits limits) {
    std::size_t ordinal = 0;
    reader.array([&] {
        if (ordinal == limits.entries) {
            throw ArchiveError::limit;
        }
        ++ordinal;
        const auto start = reader.position();
        Entry entry;
        entry.read(reader);
        if (reader.position() - start > limits.entry_bytes) {
            snapshot.skipped.push_back({ordinal, Reason::oversize});
        } else if (!entry.valid) {
            snapshot.skipped.push_back({ordinal, Reason::invalid});
        } else {
            admit(snapshot, entry, ordinal, review);
        }
    });
}
} // namespace

Result import_archive(std::istream& source, const Review& review, Limits limits) {
    Json reader(source, limits.archive_bytes);
    Snapshot snapshot;
    bool version = false, found = false;
    try {
        reader.next();
        reader.object([&](std::string_view key) {
            if (key != "log") {
                return reader.skip();
            }
            reader.object([&](std::string_view field) {
                if (field == "version") {
                    if (reader.string() != "1.2") {
                        throw ArchiveError::unsupported_version;
                    }
                    version = true;
                } else if (field == "entries") {
                    entries(reader, snapshot, review, limits);
                    found = true;
                } else {
                    reader.skip();
                }
            });
        });
        if (!found || !version || reader.next() != std::char_traits<char>::eof()) {
            return ArchiveError::malformed;
        }
    } catch (ArchiveError error) {
        return error;
    } catch (const std::ios_base::failure&) {
        return ArchiveError::read_failure;
    }
    return snapshot;
}
} // namespace mapp::har
