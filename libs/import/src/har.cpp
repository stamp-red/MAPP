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
constexpr auto detail_policy = "review-details-v1";
constexpr auto case_field = "entry._mappCaseId";

// Transient fields from one source entry. This type never reaches the snapshot.
struct Entry {
    bool valid = true;
    std::string method;
    std::optional<std::string> media;
    int status = 0;
    double duration = -1;
    std::optional<std::string> text;
    bool encoded = false;
    std::vector<Field> request_fields, response_fields;
    std::optional<Timing> timing;
    std::optional<CaseId> case_id;

    void headers(Json& reader, const FieldChoices& choices, std::vector<Field>& fields) {
        if (fields.empty())
            return reader.skip();
        if (reader.next() != '[')
            return reject_value(reader);
        std::size_t position = 0, selected = 0;
        reader.array([&] {
            ++position;
            if (selected == fields.size() || fields[selected].position != position)
                return reader.skip();
            auto& field = fields[selected++];
            if (reader.next() != '{')
                return reject_value(reader);
            const bool keep = choices.at(position).permission == FieldPermission::keep &&
                              may_save_field_value(field.name);
            std::string name;
            std::optional<std::string> value;
            reader.object([&](std::string_view key) {
                if (key == "name" && reader.next() == '"')
                    name = reader.string();
                else if (key == "value" && keep && reader.next() == '"')
                    value = reader.string();
                else
                    reader.skip();
            });
            if (name.empty()) {
                valid = false;
                return;
            }
            if (name != field.name)
                return;
            if (!keep)
                field.state = FieldState::removed;
            else if (value) {
                field.state = FieldState::present;
                field.value = std::move(*value);
            } else
                valid = false;
        });
    }

    void select(const FieldChoices& choices, std::vector<Field>& fields) {
        for (const auto& [position, choice] : choices) {
            if (!position || choice.name.empty()) {
                valid = false;
                continue;
            }
            fields.push_back({position, choice.name, FieldState::missing, {}});
        }
    }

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

    void read_timing(Json& reader, std::string_view key) {
        if (!timing)
            timing.emplace();
        if (key == "startedDateTime") {
            if (reader.next() != '"')
                return reject_value(reader);
            timing->start = parse_start_time(reader.string());
            if (!timing->start)
                valid = false;
            return;
        }
        if (reader.next() != '{')
            return reject_value(reader);
        reader.object([&](std::string_view name) {
            const auto it = std::ranges::find(phase_names, name);
            if (it == phase_names.end())
                return reader.skip();
            double ms = -1;
            numeric(reader, ms);
            if (ms == -1)
                return;
            if (!std::isfinite(ms) || ms < 0) {
                valid = false;
                return;
            }
            timing->phases_ms[static_cast<std::size_t>(it - phase_names.begin())] = ms;
        });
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

    void read(Json& reader, const DetailApproval& approval) {
        select(approval.request, request_fields);
        select(approval.response, response_fields);
        if (reader.next() != '{') {
            return reject_value(reader);
        }
        reader.object([&](std::string_view key) {
            if (key == "time") {
                numeric(reader, duration);
            } else if (approval.case_id && key == "_mappCaseId") {
                if (reader.next() != '"')
                    return reject_value(reader);
                case_id = CaseId{reader.string(), case_field, detail_policy};
                if (!case_id->valid())
                    valid = false;
            } else if (approval.timing && (key == "startedDateTime" || key == "timings")) {
                read_timing(reader, key);
            } else if (key == "request" && reader.next() == '{') {
                reader.object([&](std::string_view field) {
                    if (field == "method" && reader.next() == '"') {
                        method = reader.string();
                    } else if (field == "headers") {
                        headers(reader, approval.request, request_fields);
                    } else {
                        reader.skip();
                    }
                });
            } else if (key == "response" && reader.next() == '{') {
                reader.object([&](std::string_view field) {
                    if (field == "status") {
                        numeric(reader, status);
                    } else if (field == "headers") {
                        headers(reader, approval.response, response_fields);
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

void admit(Snapshot& snapshot, Entry& entry, std::size_t ordinal, const Review& review,
           const BodyEvidence& evidence, Limits& remaining) {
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
            if (const auto* bytes = std::get_if<PreservedBytes>(&evidence)) {
                if (bytes->octets.size() > remaining.entry_bytes) {
                    snapshot.skipped.push_back({ordinal, Reason::oversize});
                    return;
                }
                if (bytes->octets.size() > remaining.archive_bytes)
                    throw ArchiveError::limit;
                remaining.archive_bytes -= bytes->octets.size();
            }
            row.body = BodyState::present;
            row.text = std::move(*entry.text);
            row.evidence = evidence;
        }
    }
    row.request_fields = std::move(entry.request_fields);
    row.response_fields = std::move(entry.response_fields);
    row.timing = std::move(entry.timing);
    row.case_id = std::move(entry.case_id);
    snapshot.route_ordinals[row.route].push_back(ordinal);
    snapshot.rows.push_back(std::move(row));
}

void entries(Json& reader, Snapshot& snapshot, const Review& review, Limits limits,
             const DetailReview& details) {
    const DetailApproval none;
    std::size_t ordinal = 0;
    reader.array([&] {
        if (ordinal == limits.entries) {
            throw ArchiveError::limit;
        }
        ++ordinal;
        const auto start = reader.position();
        Entry entry;
        const auto choice = details.find(ordinal);
        const auto& detail = choice == details.end() ? none : choice->second;
        entry.read(reader, detail);
        if (reader.position() - start > limits.entry_bytes) {
            snapshot.skipped.push_back({ordinal, Reason::oversize});
        } else if (!entry.valid) {
            snapshot.skipped.push_back({ordinal, Reason::invalid});
        } else {
            admit(snapshot, entry, ordinal, review, detail.evidence, limits);
        }
    });
}
} // namespace

bool CaseId::valid_value(std::string_view value) noexcept {
    constexpr std::string_view allowed =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-";
    return !value.empty() && value.size() <= 128 && value.find_first_not_of(allowed) == value.npos;
}

bool CaseId::valid() const noexcept {
    return field == case_field && policy == detail_policy && valid_value(value);
}

BodyRepresentation Record::representation() const noexcept {
    if (body != BodyState::present || media_type == MediaType::unavailable ||
        media_type == MediaType::unsupported)
        return BodyRepresentation::unavailable;
    if (std::holds_alternative<PreservedBytes>(evidence))
        return BodyRepresentation::preserved_bytes;
    if (std::holds_alternative<DerivedDisplay>(evidence))
        return BodyRepresentation::derived_display;
    return BodyRepresentation::exported_text;
}

std::optional<std::string_view> Record::original_bytes() const noexcept {
    if (representation() != BodyRepresentation::preserved_bytes)
        return std::nullopt;
    return std::get<PreservedBytes>(evidence).octets;
}

bool may_save_field_value(std::string_view name) {
    std::string lower(name);
    for (char& c : lower)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return !lower.empty() &&
           lower.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789!#$%&'*+-.^_`|~") ==
               lower.npos &&
           lower != "authorization" && lower != "proxy-authorization" && lower != "cookie" &&
           lower != "set-cookie" && lower != "x-api-key";
}

Result import_archive(std::istream& source, const Review& review, Limits limits,
                      const DetailReview& details, std::stop_token stop) {
    Json reader(source, limits.archive_bytes, stop);
    Snapshot snapshot;
    if (!details.empty())
        snapshot.policy = detail_policy;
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
                    entries(reader, snapshot, review, limits, details);
                    found = true;
                } else {
                    reader.skip();
                }
            });
        });
        if (stop.stop_requested()) {
            return ArchiveError::cancelled;
        }
        if (!found || !version || reader.next() != std::char_traits<char>::eof()) {
            return ArchiveError::malformed;
        }
    } catch (ArchiveError error) {
        return stop.stop_requested() ? ArchiveError::cancelled : error;
    } catch (const std::ios_base::failure&) {
        return stop.stop_requested() ? ArchiveError::cancelled : ArchiveError::read_failure;
    }
    if (stop.stop_requested())
        return ArchiveError::cancelled;
    return snapshot;
}
} // namespace mapp::har
