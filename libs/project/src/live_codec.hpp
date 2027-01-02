#pragma once

#include "mapp/live_exchange.hpp"
#include "mapp/project.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

namespace mapp::live_detail {

inline void check(bool condition) {
    if (!condition)
        throw ProjectError{};
}

inline bool equal_ascii_ci(std::string_view a, std::string_view b) {
    if (a.size() != b.size())
        return false;
    for (std::size_t index = 0; index < a.size(); ++index) {
        const auto x = static_cast<unsigned char>(a[index]);
        const auto y = static_cast<unsigned char>(b[index]);
        const auto fold = [](unsigned char c) {
            return c >= 'A' && c <= 'Z' ? static_cast<unsigned char>(c + ('a' - 'A')) : c;
        };
        if (fold(x) != fold(y))
            return false;
    }
    return true;
}

inline bool safe_text(std::string_view value, std::size_t limit) {
    if (value.empty() || value.size() > limit)
        return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return c >= 0x21 && c <= 0x7e;
    });
}

inline void sanitize_body(LiveBody& body) {
    check(body.availability <= LiveBodyAvailability::incomplete_transfer);
    check(!body.known_total || *body.known_total >= body.observed_bytes);
    body.retained_bytes = 0;
    const auto extent = body.known_total.value_or(body.observed_bytes);
    body.omitted_ranges.clear();
    if (extent != 0) {
        body.omitted_ranges.push_back({0, extent});
        if (body.availability != LiveBodyAvailability::incomplete_transfer &&
            body.availability != LiveBodyAvailability::unavailable_passthrough)
            body.availability = LiveBodyAvailability::omitted_by_policy;
    } else if (body.availability != LiveBodyAvailability::incomplete_transfer &&
               body.availability != LiveBodyAvailability::unavailable_passthrough) {
        body.availability = LiveBodyAvailability::none;
    }
}

inline void sanitize_headers(std::vector<LiveHeader>& headers) {
    check(headers.size() <= 128);
    std::vector<LiveHeader> approved;
    approved.reserve(headers.size());
    for (const auto& header : headers) {
        check(safe_text(header.name, 128));
        check(std::all_of(header.name.begin(), header.name.end(), [](unsigned char c) {
            return std::isalnum(c) || c == '-' || c == '_';
        }));
        if (equal_ascii_ci(header.name, "Proxy-Authorization") ||
            equal_ascii_ci(header.name, "Proxy-Authenticate"))
            continue;
        const bool value_printable = header.value.size() <= 256 &&
            std::all_of(header.value.begin(), header.value.end(),
                        [](unsigned char c) { return c >= 0x20 && c <= 0x7e; });
        const bool coding = equal_ascii_ci(header.name, "Content-Encoding") &&
                            (header.value == "gzip" || header.value == "br" ||
                             header.value == "deflate" || header.value == "zstd" ||
                             header.value == "identity");
        const bool benign = coding || equal_ascii_ci(header.name, "Content-Type") ||
                            equal_ascii_ci(header.name, "Content-Length") ||
                            equal_ascii_ci(header.name, "Accept") ||
                            equal_ascii_ci(header.name, "User-Agent") ||
                            equal_ascii_ci(header.name, "X-Fixture-ID") ||
                            equal_ascii_ci(header.name, "X-Repeat");
        const bool numeric_length = !equal_ascii_ci(header.name, "Content-Length") ||
            (!header.value.empty() &&
             std::all_of(header.value.begin(), header.value.end(),
                         [](unsigned char c) { return c >= '0' && c <= '9'; }));
        approved.push_back({header.name,
                            benign && value_printable && numeric_length
                                ? header.value : "[redacted]"});
    }
    headers = std::move(approved);
}

inline void sanitize_request(LiveRequest& request) {
    check(safe_text(request.method, 32));
    check(std::all_of(request.method.begin(), request.method.end(), [](unsigned char c) {
        return std::isalpha(c) || c == '-';
    }));
    check(safe_text(request.target, 8192));
    check(request.target.find('#') == std::string::npos &&
          request.target.find('\\') == std::string::npos);
    const auto scheme_end = request.target.find("://");
    if (scheme_end != std::string::npos) {
        const auto authority_begin = scheme_end + 3;
        const auto authority_end = request.target.find_first_of("/?", authority_begin);
        check(request.target.substr(authority_begin,
                                    authority_end - authority_begin).find('@') ==
              std::string::npos);
    }
    if (const auto query = request.target.find('?'); query != std::string::npos)
        request.target = request.target.substr(0, query + 1) + "[redacted]";
    sanitize_headers(request.headers);
    sanitize_body(request.body);
}

inline void sanitize_response(LiveResponse& response) {
    check(response.status >= 100 && response.status <= 599);
    sanitize_headers(response.headers);
    sanitize_body(response.body);
}

inline void sanitize(LiveExchange& row) {
    check(row.id > 0 && row.start.project_id.size() == 32 &&
          std::all_of(row.start.project_id.begin(), row.start.project_id.end(),
                      [](unsigned char c) { return std::isdigit(c) || (c >= 'a' && c <= 'f'); }));
    check(row.start.generation > 0 && row.start.connection_id > 0);
    // MXL1/2 permitted other safe protocol labels. Keep those rows readable;
    // only newly recorded HTTP/2 stream IDs require the exact HTTP/2 label.
    check(safe_text(row.start.source_label, 64) &&
          safe_text(row.start.protocol, 32) && safe_text(row.start.destination, 512));
    const auto lower_hex = [](std::string_view value) {
        return std::all_of(value.begin(), value.end(), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
    };
    check(row.start.replay_of == 0
              ? row.start.replay_command_id.empty() && row.start.source_label != "replay"
              : row.start.source_label == "replay" &&
                    row.start.replay_command_id.size() == 32 &&
                    lower_hex(row.start.replay_command_id) &&
                    row.start.replay_of < row.id);
    const bool client_h2 = row.start.protocol == "HTTP/2";
    check(row.start.origin_protocol <= LiveHopProtocol::http_2 &&
          row.start.normalization <= LiveNormalization::h2_to_h1);
    if (row.start.origin_protocol == LiveHopProtocol::unknown) {
        // MXL1/2 could store another safe label with no hop evidence. MXL3
        // can also durably admit an H2 client stream before its origin dial.
        const bool provisional_h2 = client_h2 && row.start.client_stream_id > 0 &&
            row.start.client_stream_id <=
                static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) &&
            row.start.client_stream_id % 2 == 1;
        check((row.start.client_stream_id == 0 || provisional_h2) &&
              row.start.origin_stream_id == 0 &&
              row.start.normalization == LiveNormalization::unknown);
    } else {
        check(row.start.protocol == "HTTP/1.1" || client_h2);
        check(client_h2 ? row.start.client_stream_id > 0 &&
                              row.start.client_stream_id <=
                                  static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) &&
                              row.start.client_stream_id % 2 == 1
                        : row.start.client_stream_id == 0);
        const bool origin_h2 = row.start.origin_protocol == LiveHopProtocol::http_2;
        check(origin_h2 ? row.start.origin_stream_id > 0 &&
                              row.start.origin_stream_id <=
                                  static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) &&
                              row.start.origin_stream_id % 2 == 1
                        : row.start.origin_stream_id == 0);
        const auto expected = client_h2 == origin_h2 ? LiveNormalization::none
                              : client_h2 ? LiveNormalization::h2_to_h1
                                          : LiveNormalization::h1_to_h2;
        check(row.start.normalization == expected);
    }
    check(row.start.destination.find('?') == std::string::npos &&
          row.start.destination.find('#') == std::string::npos &&
          row.start.destination.find('@') == std::string::npos &&
          row.start.destination.find(':') != std::string::npos);
    check(row.start.scheme <= LiveScheme::https);
    check(row.outcome <= LiveOutcome::failed);
    check(!row.duration_ms || (std::isfinite(*row.duration_ms) && *row.duration_ms >= 0));
    check(row.outcome != LiveOutcome::in_flight || !row.duration_ms);
    sanitize_request(row.start.original_request);
    if (row.transmitted_request)
        sanitize_request(*row.transmitted_request);
    if (row.received_response)
        sanitize_response(*row.received_response);
    if (row.delivered_response)
        sanitize_response(*row.delivered_response);
    if (row.response_capture_excluded)
        check((!row.received_response || row.received_response->headers.empty()) &&
              (!row.delivered_response || row.delivered_response->headers.empty()));
    if (row.outcome == LiveOutcome::complete)
        check(row.transmitted_request && row.received_response && row.delivered_response);
}

class Encoder {
  public:
    std::vector<unsigned char> bytes;
    void u8(std::uint8_t value) { bytes.push_back(value); }
    void u64(std::uint64_t value) {
        for (int index = 0; index < 8; ++index)
            bytes.push_back(static_cast<unsigned char>(value >> (index * 8)));
    }
    void text(const std::string& value) {
        check(value.size() <= 8192);
        u64(value.size());
        bytes.insert(bytes.end(), value.begin(), value.end());
    }
    void body(const LiveBody& value) {
        u8(static_cast<std::uint8_t>(value.availability));
        u64(value.observed_bytes);
        u64(value.retained_bytes);
        u8(value.known_total ? 1 : 0);
        if (value.known_total)
            u64(*value.known_total);
        check(value.omitted_ranges.size() <= 64);
        u64(value.omitted_ranges.size());
        for (const auto& range : value.omitted_ranges) {
            u64(range.offset);
            u64(range.length);
        }
    }
    void headers(const std::vector<LiveHeader>& values) {
        u64(values.size());
        for (const auto& value : values) {
            text(value.name);
            text(value.value);
        }
    }
    void request(const LiveRequest& value) {
        text(value.method);
        text(value.target);
        headers(value.headers);
        body(value.body);
    }
    void response(const LiveResponse& value) {
        u64(static_cast<std::uint64_t>(value.status));
        headers(value.headers);
        body(value.body);
    }
};

class Decoder {
  public:
    std::span<const unsigned char> bytes;
    std::size_t offset = 0;
    explicit Decoder(std::span<const unsigned char> source) : bytes(source) {}
    std::uint8_t u8() {
        check(offset < bytes.size());
        return bytes[offset++];
    }
    std::uint64_t u64() {
        check(bytes.size() - offset >= 8);
        std::uint64_t value = 0;
        for (int index = 0; index < 8; ++index)
            value |= static_cast<std::uint64_t>(bytes[offset++]) << (index * 8);
        return value;
    }
    std::string text() {
        const auto count = u64();
        check(count <= 8192 && count <= bytes.size() - offset);
        std::string value(reinterpret_cast<const char*>(bytes.data() + offset),
                          static_cast<std::size_t>(count));
        offset += static_cast<std::size_t>(count);
        return value;
    }
    LiveBody body() {
        LiveBody value;
        value.availability = static_cast<LiveBodyAvailability>(u8());
        value.observed_bytes = u64();
        value.retained_bytes = u64();
        if (u8())
            value.known_total = u64();
        const auto count = u64();
        check(count <= 64);
        for (std::uint64_t index = 0; index < count; ++index)
            value.omitted_ranges.push_back({u64(), u64()});
        return value;
    }
    std::vector<LiveHeader> headers() {
        const auto count = u64();
        check(count <= 128);
        std::vector<LiveHeader> values;
        for (std::uint64_t index = 0; index < count; ++index)
            values.push_back({text(), text()});
        return values;
    }
    LiveRequest request() {
        LiveRequest value;
        value.method = text();
        value.target = text();
        value.headers = headers();
        value.body = body();
        return value;
    }
    LiveResponse response() {
        LiveResponse value;
        const auto status = u64();
        check(status <= 599);
        value.status = static_cast<int>(status);
        value.headers = headers();
        value.body = body();
        return value;
    }
};

inline std::vector<unsigned char> encode(const LiveExchange& source) {
    auto row = source;
    sanitize(row);
    Encoder output;
    for (unsigned char byte : std::string_view{"MXL4"})
        output.u8(byte);
    output.u64(row.id);
    output.text(row.start.project_id);
    output.u64(row.start.generation);
    output.u64(row.start.connection_id);
    output.text(row.start.source_label);
    output.text(row.start.protocol);
    output.u8(static_cast<std::uint8_t>(row.start.scheme));
    output.text(row.start.destination);
    const auto started = row.start.started_at.time_since_epoch().count();
    output.u64(std::bit_cast<std::uint64_t>(static_cast<std::int64_t>(started)));
    output.request(row.start.original_request);
    output.u8(row.transmitted_request ? 1 : 0);
    if (row.transmitted_request)
        output.request(*row.transmitted_request);
    output.u8(row.received_response ? 1 : 0);
    if (row.received_response)
        output.response(*row.received_response);
    output.u8(row.delivered_response ? 1 : 0);
    if (row.delivered_response)
        output.response(*row.delivered_response);
    output.u8(static_cast<std::uint8_t>(row.outcome));
    output.u8(row.duration_ms ? 1 : 0);
    if (row.duration_ms)
        output.u64(std::bit_cast<std::uint64_t>(*row.duration_ms));
    output.u8(row.response_capture_excluded ? 1 : 0);
    output.u64(row.start.client_stream_id);
    output.u64(row.start.origin_stream_id);
    output.u8(static_cast<std::uint8_t>(row.start.origin_protocol));
    output.u8(static_cast<std::uint8_t>(row.start.normalization));
    output.u64(row.start.replay_of);
    output.text(row.start.replay_command_id);
    check(output.bytes.size() <= 256 * 1024);
    return output.bytes;
}

inline LiveExchange decode(std::span<const unsigned char> bytes) {
    Decoder input(bytes);
    check(input.u8() == 'M' && input.u8() == 'X' && input.u8() == 'L');
    const auto version = input.u8();
    check(version == '1' || version == '2' || version == '3' || version == '4');
    LiveExchange row;
    row.id = input.u64();
    row.start.project_id = input.text();
    row.start.generation = input.u64();
    row.start.connection_id = input.u64();
    row.start.source_label = input.text();
    row.start.protocol = input.text();
    if (version == '1' || version == '2') {
        if (row.start.protocol != "HTTP/1.1") {
        row.start.origin_protocol = LiveHopProtocol::unknown;
        row.start.normalization = LiveNormalization::unknown;
        }
    }
    row.start.scheme = static_cast<LiveScheme>(input.u8());
    row.start.destination = input.text();
    const auto started = std::bit_cast<std::int64_t>(input.u64());
    row.start.started_at = std::chrono::sys_time<std::chrono::milliseconds>{
        std::chrono::milliseconds{started}};
    row.start.original_request = input.request();
    if (input.u8())
        row.transmitted_request = input.request();
    if (input.u8())
        row.received_response = input.response();
    if (input.u8())
        row.delivered_response = input.response();
    row.outcome = static_cast<LiveOutcome>(input.u8());
    if (input.u8())
        row.duration_ms = std::bit_cast<double>(input.u64());
    if (version == '2' || version == '3' || version == '4') {
        const auto excluded = input.u8();
        check(excluded <= 1);
        row.response_capture_excluded = excluded == 1;
    }
    if (version == '3' || version == '4') {
        const auto client_stream = input.u64();
        const auto origin_stream = input.u64();
        check(client_stream <= std::numeric_limits<std::uint32_t>::max() &&
              origin_stream <= std::numeric_limits<std::uint32_t>::max());
        row.start.client_stream_id = static_cast<std::uint32_t>(client_stream);
        row.start.origin_stream_id = static_cast<std::uint32_t>(origin_stream);
        row.start.origin_protocol = static_cast<LiveHopProtocol>(input.u8());
        row.start.normalization = static_cast<LiveNormalization>(input.u8());
    }
    if (version == '4') {
        row.start.replay_of = input.u64();
        row.start.replay_command_id = input.text();
    }
    check(input.offset == bytes.size());
    const auto original = row;
    sanitize(row);
    check(row == original); // Reject unapproved or malformed saved metadata.
    return row;
}

} // namespace mapp::live_detail
