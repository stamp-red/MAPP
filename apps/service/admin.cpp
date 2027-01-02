#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "admin.hpp"
#include "client_auth.hpp"
#include "project_acl.hpp"
#include "mapp/project.hpp"
#include "mapp/live_history.hpp"
#include "mapp/proxy/listener.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <grp.h>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <poll.h>
#include <pwd.h>
#include <string>
#include <string_view>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace mapp::service {
namespace {

constexpr std::size_t max_packet = 4096;
constexpr std::size_t max_raw_response = 65536 + 512;
constexpr std::size_t max_clients = 16;
constexpr std::size_t max_receipts = 256;
constexpr std::size_t max_events = 32;
constexpr std::size_t max_pending_enrollments = 4;
constexpr std::size_t max_pending_public_bytes = 65536;
constexpr std::chrono::milliseconds subscription_wait{1000};
constexpr std::chrono::seconds idle_timeout{15};
constexpr std::string_view service_project = "00000000000000000000000000000000";
constexpr char socket_name[] = "admin.sock";

bool canonical_hex_id(std::string_view value) {
    if (value.size() != 32)
        return false;
    return std::all_of(value.begin(), value.end(),
                       [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool canonical_hex_digest(std::string_view value) {
    return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool bounded_base64(std::string_view value) {
    if (value.empty() || value.size() > 3072 || value.size() % 4 != 0)
        return false;
    const auto first_pad = value.find('=');
    if (first_pad != std::string_view::npos &&
        (first_pad < value.size() - 2 ||
         !std::all_of(value.begin() + static_cast<std::ptrdiff_t>(first_pad), value.end(),
                      [](char c) { return c == '='; })))
        return false;
    return std::all_of(value.begin(), value.begin() +
                       static_cast<std::ptrdiff_t>(first_pad == std::string_view::npos
                                                      ? value.size() : first_pad), [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
               (c >= '0' && c <= '9') || c == '+' || c == '/';
    });
}

std::optional<std::string> decode_public_chunk(std::string_view encoded) {
    if (!bounded_base64(encoded)) return std::nullopt;
    std::string decoded(encoded.size() / 4 * 3, '\0');
    const int length = EVP_DecodeBlock(
        reinterpret_cast<unsigned char*>(decoded.data()),
        reinterpret_cast<const unsigned char*>(encoded.data()),
        static_cast<int>(encoded.size()));
    if (length < 0) return std::nullopt;
    const auto padding = encoded.back() == '=' ?
        static_cast<std::size_t>(1 + (encoded[encoded.size() - 2] == '=')) : 0;
    if (static_cast<std::size_t>(length) < padding ||
        static_cast<std::size_t>(length) - padding > 2048)
        return std::nullopt;
    decoded.resize(static_cast<std::size_t>(length) - padding);
    std::string canonical(encoded.size(), '\0');
    const int reconstructed = EVP_EncodeBlock(
        reinterpret_cast<unsigned char*>(canonical.data()),
        reinterpret_cast<const unsigned char*>(decoded.data()),
        static_cast<int>(decoded.size()));
    return reconstructed == static_cast<int>(encoded.size()) && canonical == encoded
        ? std::optional<std::string>(std::move(decoded)) : std::nullopt;
}

std::string sha256_hex(std::string_view bytes) {
    unsigned char digest[SHA256_DIGEST_LENGTH]{};
    SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), digest);
    constexpr char alphabet[] = "0123456789abcdef";
    std::string text;
    text.reserve(64);
    for (unsigned char byte : digest) {
        text.push_back(alphabet[byte >> 4]);
        text.push_back(alphabet[byte & 15]);
    }
    return text;
}

bool canonical_unsigned(std::string_view value, std::uint64_t& output) {
    if (value.empty() || value.size() > 20 || (value.size() > 1 && value.front() == '0'))
        return false;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), output);
    return result.ec == std::errc{} && result.ptr == value.data() + value.size();
}

bool random_epoch(std::string& epoch) {
    std::array<unsigned char, 16> value{};
    std::size_t received = 0;
    while (received < value.size()) {
        const auto count =
            ::getrandom(value.data() + received, value.size() - received, GRND_NONBLOCK);
        if (count < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (count == 0)
            return false;
        received += static_cast<std::size_t>(count);
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string encoded;
    encoded.reserve(value.size() * 2);
    for (unsigned char byte : value) {
        encoded.push_back(hex[byte >> 4]);
        encoded.push_back(hex[byte & 0x0f]);
    }
    epoch = std::move(encoded);
    return true;
}

enum class Operation { status, start, stop, subscribe };
enum class ProjectOperation {
    create, grant, revoke, status, resources, history, subscribe, raw,
    read_retention, set_retention, preview_expiry, purge_expired,
    diagnostic, backup, client_begin, client_chunk, client_commit, client_revoke,
    client_status
};

struct ProjectRequest {
    std::string command_id;
    std::string project_id;
    ProjectOperation operation = ProjectOperation::status;
    std::uint64_t generation = 0;
    std::uint64_t cursor = 0;
    std::uint64_t subject = 0;
    std::uint64_t item = 0;
    std::uint64_t revision = 0;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    ProjectGrant role = ProjectGrant::read;
    mapp::Project::ServiceRetentionPolicy retention;
    std::string preview_token;
    std::string transaction_id;
    std::string chain_digest;
    std::string public_chunk;
    std::string client_id;
    std::uint64_t expected_bytes = 0;
    mapp::proxy::QueuedRawRepresentation representation =
        mapp::proxy::QueuedRawRepresentation::original;
    std::string epoch;
};

struct Request {
    std::string command_id;
    std::string project_id;
    std::string canonical_payload;
    std::string epoch;
    Operation operation = Operation::status;
    std::uint64_t generation = 0;
    std::uint64_t cursor = 0;
};

enum class ParseError { none, version, invalid };

ParseError parse_request(std::string_view packet, Request& request) {
    if (packet.empty() || packet.size() > max_packet)
        return ParseError::invalid;
    std::array<std::string_view, 6> fields{};
    std::size_t begin = 0;
    for (auto& field : fields) {
        const auto end = packet.find('\n', begin);
        if (end == std::string_view::npos)
            return ParseError::invalid;
        field = packet.substr(begin, end - begin);
        begin = end + 1;
    }
    if (begin != packet.size())
        return ParseError::invalid;
    for (char c : packet) {
        if (c != '\n' && (c < 0x20 || c > 0x7e))
            return ParseError::invalid;
    }
    if (fields[0] != "MAPP/1")
        return ParseError::version;
    if (!canonical_hex_id(fields[1]) || !canonical_hex_id(fields[3]))
        return ParseError::invalid;
    request.command_id = fields[1];
    request.project_id = fields[3];
    request.canonical_payload = packet;
    if (!canonical_unsigned(fields[4], request.generation))
        return ParseError::invalid;
    if (fields[2] == "Status") {
        request.operation = Operation::status;
    } else if (fields[2] == "Start") {
        request.operation = Operation::start;
    } else if (fields[2] == "Stop") {
        request.operation = Operation::stop;
    } else if (fields[2] == "SubscribeStatus") {
        request.operation = Operation::subscribe;
    } else {
        return ParseError::invalid;
    }
    const bool service_scope = request.project_id == service_project;
    if (request.operation == Operation::status) {
        return service_scope && request.generation == 0 && fields[5] == "-" ? ParseError::none
                                                                            : ParseError::invalid;
    }
    if (request.operation == Operation::subscribe) {
        const auto separator = fields[5].find(':');
        if (separator != 32 || !canonical_hex_id(fields[5].substr(0, separator)))
            return ParseError::invalid;
        request.epoch = fields[5].substr(0, separator);
        return service_scope && request.generation == 0 &&
                       canonical_unsigned(fields[5].substr(separator + 1), request.cursor)
                   ? ParseError::none
                   : ParseError::invalid;
    }
    return !service_scope && request.generation != 0 && fields[5] == "-" ? ParseError::none
                                                                         : ParseError::invalid;
}

ParseError parse_project_request(std::string_view packet, ProjectRequest& request) {
    if (packet.empty() || packet.size() > max_packet)
        return ParseError::invalid;
    std::array<std::string_view, 6> fields{};
    std::size_t begin = 0;
    for (auto& field : fields) {
        const auto end = packet.find('\n', begin);
        if (end == std::string_view::npos)
            return ParseError::invalid;
        field = packet.substr(begin, end - begin);
        begin = end + 1;
    }
    if (begin != packet.size())
        return ParseError::invalid;
    for (char c : packet)
        if (c != '\n' && (c < 0x20 || c > 0x7e))
            return ParseError::invalid;
    if (fields[0] != "MAPP/2")
        return ParseError::version;
    if (!canonical_hex_id(fields[1]) || !canonical_hex_id(fields[3]) ||
        !canonical_unsigned(fields[4], request.generation))
        return ParseError::invalid;
    request.command_id = fields[1];
    request.project_id = fields[3];
    const bool global = fields[3] == service_project;
    if (fields[2] == "CreateProject") {
        request.operation = ProjectOperation::create;
        return global && request.generation == 0 && fields[5] == "-" ? ParseError::none
                                                                        : ParseError::invalid;
    }
    if (global || !ProjectAcl::valid_id(fields[3]))
        return ParseError::invalid;
    if (fields[2] == "Grant" || fields[2] == "Revoke") {
        request.operation = fields[2] == "Grant" ? ProjectOperation::grant
                                                   : ProjectOperation::revoke;
        const auto split = fields[5].find(':');
        const auto uid_text = fields[5].substr(0, split);
        if (request.generation != 0 || !canonical_unsigned(uid_text, request.subject) ||
            request.subject == 0 || request.subject > std::numeric_limits<uid_t>::max())
            return ParseError::invalid;
        if (request.operation == ProjectOperation::revoke)
            return split == std::string_view::npos ? ParseError::none : ParseError::invalid;
        if (split == std::string_view::npos)
            return ParseError::invalid;
        const auto role = fields[5].substr(split + 1);
        if (role == "reader") request.role = ProjectGrant::read;
        else if (role == "editor") request.role = ProjectGrant::edit;
        else if (role == "operator") request.role = ProjectGrant::operate;
        else if (role == "replay") request.role = ProjectGrant::replay;
        else return ParseError::invalid;
        return ParseError::none;
    }
    if (fields[2] == "ResourceStatus") {
        request.operation = ProjectOperation::resources;
        return request.generation == 0 && fields[5] == "-" ? ParseError::none : ParseError::invalid;
    }
    if (fields[2] == "ProjectStatus" || fields[2] == "ReadHistory") {
        request.operation = fields[2] == "ProjectStatus" ? ProjectOperation::status
                                                          : ProjectOperation::history;
        return request.generation == 0 &&
                       (request.operation == ProjectOperation::status ? fields[5] == "-"
                                                                      : canonical_unsigned(fields[5], request.cursor))
                   ? ParseError::none : ParseError::invalid;
    }
    if (fields[2] == "SubscribeProject") {
        request.operation = ProjectOperation::subscribe;
        const auto split = fields[5].find(':');
        if (request.generation != 0 || split != 32 ||
            !canonical_hex_id(fields[5].substr(0, split)) ||
            !canonical_unsigned(fields[5].substr(split + 1), request.cursor))
            return ParseError::invalid;
        request.epoch = fields[5].substr(0, split);
        return ParseError::none;
    }
    if (fields[2] == "ReadQueuedRaw") {
        request.operation = ProjectOperation::raw;
        // Item, revision, representation, offset and requested length are
        // exact-match selectors. No packet is treated as a raw request unless
        // every selector is canonical and bounded.
        std::array<std::string_view, 5> parts{};
        std::size_t at = 0;
        for (std::size_t index = 0; index < 4; ++index) {
            const auto split = fields[5].find(':', at);
            if (split == std::string_view::npos) return ParseError::invalid;
            parts[index] = fields[5].substr(at, split - at);
            at = split + 1;
        }
        parts[4] = fields[5].substr(at);
        request.representation = parts[2] == "staged"
                                     ? mapp::proxy::QueuedRawRepresentation::staged
                                     : mapp::proxy::QueuedRawRepresentation::original;
        return request.generation != 0 && canonical_unsigned(parts[0], request.item) &&
                       request.item != 0 && canonical_unsigned(parts[1], request.revision) &&
                       request.revision != 0 && (parts[2] == "original" || parts[2] == "staged") &&
                       canonical_unsigned(parts[3], request.offset) &&
                       canonical_unsigned(parts[4], request.length) &&
                       request.length > 0 && request.length <= 65536
                   ? ParseError::none : ParseError::invalid;
    }
    if (fields[2] == "ReadRetention" || fields[2] == "PreviewExpiry") {
        request.operation = fields[2] == "ReadRetention"
                                ? ProjectOperation::read_retention
                                : ProjectOperation::preview_expiry;
        return request.generation == 0 && fields[5] == "-" ? ParseError::none
                                                             : ParseError::invalid;
    }
    if (fields[2] == "CreateDiagnostic" || fields[2] == "CreateBackup") {
        request.operation = fields[2] == "CreateDiagnostic"
                                ? ProjectOperation::diagnostic : ProjectOperation::backup;
        return request.generation == 0 && fields[5] == "-" ? ParseError::none
                                                             : ParseError::invalid;
    }
    if (fields[2] == "PurgeExpired") {
        request.operation = ProjectOperation::purge_expired;
        if (request.generation != 0 || !canonical_hex_id(fields[5]))
            return ParseError::invalid;
        request.preview_token = fields[5];
        return ParseError::none;
    }
    if (fields[2] == "BeginClientEnroll") {
        request.operation = ProjectOperation::client_begin;
        if (request.generation != 0 || !fields[5].starts_with("1:"))
            return ParseError::invalid;
        const auto first = fields[5].find(':', 2);
        const auto second = first == std::string_view::npos
            ? first : fields[5].find(':', first + 1);
        if (first == std::string_view::npos || second == std::string_view::npos ||
            fields[5].find(':', second + 1) != std::string_view::npos ||
            !canonical_hex_id(fields[5].substr(2, first - 2)) ||
            !canonical_unsigned(fields[5].substr(first + 1, second - first - 1),
                                request.expected_bytes) ||
            request.expected_bytes == 0 || request.expected_bytes > 32768 ||
            !canonical_hex_digest(fields[5].substr(second + 1)))
            return ParseError::invalid;
        request.transaction_id = fields[5].substr(2, first - 2);
        request.chain_digest = fields[5].substr(second + 1);
        return ParseError::none;
    }
    if (fields[2] == "ChunkClientEnroll") {
        request.operation = ProjectOperation::client_chunk;
        if (request.generation != 0) return ParseError::invalid;
        const auto first = fields[5].find(':');
        const auto second = first == std::string_view::npos
            ? first : fields[5].find(':', first + 1);
        if (first != 32 || second == std::string_view::npos ||
            fields[5].find(':', second + 1) != std::string_view::npos ||
            !canonical_hex_id(fields[5].substr(0, first)) ||
            !canonical_unsigned(fields[5].substr(first + 1, second - first - 1),
                                request.offset) ||
            !bounded_base64(fields[5].substr(second + 1)))
            return ParseError::invalid;
        request.transaction_id = fields[5].substr(0, first);
        request.public_chunk = fields[5].substr(second + 1);
        return ParseError::none;
    }
    if (fields[2] == "CommitClientEnroll") {
        request.operation = ProjectOperation::client_commit;
        if (request.generation != 0 || !canonical_hex_id(fields[5]))
            return ParseError::invalid;
        request.transaction_id = fields[5];
        return ParseError::none;
    }
    if (fields[2] == "RevokeClient") {
        request.operation = ProjectOperation::client_revoke;
        if (request.generation != 0 || !canonical_hex_digest(fields[5]))
            return ParseError::invalid;
        request.client_id = fields[5];
        return ParseError::none;
    }
    if (fields[2] == "ClientIngressStatus") {
        request.operation = ProjectOperation::client_status;
        return request.generation == 0 && fields[5] == "-"
            ? ParseError::none : ParseError::invalid;
    }
    if (fields[2] == "SetRetention") {
        request.operation = ProjectOperation::set_retention;
        if (request.generation != 0) return ParseError::invalid;
        std::array<std::uint64_t, 5> values{};
        std::size_t at = 0;
        for (std::size_t index = 0; index < values.size(); ++index) {
            const auto split = fields[5].find(':', at);
            if ((index < 4 && split == std::string_view::npos) ||
                (index == 4 && split != std::string_view::npos) ||
                !canonical_unsigned(fields[5].substr(at, split - at), values[index]))
                return ParseError::invalid;
            at = split + 1;
        }
        if (values[0] == 0 || values[0] >= INT64_MAX || values[1] < 1 ||
            values[1] > 2160 || values[2] < 1 || values[2] > 72 ||
            values[3] < 1 || values[3] > 720 || values[4] < 1 || values[4] > 2160)
            return ParseError::invalid;
        request.retention = {values[0], static_cast<std::uint32_t>(values[1]),
                             static_cast<std::uint32_t>(values[2]),
                             static_cast<std::uint32_t>(values[3]),
                             static_cast<std::uint32_t>(values[4])};
        return ParseError::none;
    }
    return ParseError::invalid;
}

constexpr std::size_t max_identity_file = 1024 * 1024;
constexpr std::size_t max_identity_line = 4096;

struct LocalFile {
    int descriptor = -1;
    ~LocalFile() {
        if (descriptor >= 0)
            (void)::close(descriptor);
    }
};

bool read_local_identity_file(const char* path, std::string& contents) {
    LocalFile file{::open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW)};
    if (file.descriptor < 0)
        return false;
    struct stat information{};
    if (::fstat(file.descriptor, &information) != 0 || !S_ISREG(information.st_mode) ||
        information.st_uid != 0 || (information.st_mode & 0022) != 0 || information.st_size <= 0 ||
        information.st_size > static_cast<off_t>(max_identity_file))
        return false;
    std::string bounded(static_cast<std::size_t>(information.st_size), '\0');
    std::size_t offset = 0;
    while (offset < bounded.size()) {
        const auto count =
            ::read(file.descriptor, bounded.data() + offset, bounded.size() - offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        offset += static_cast<std::size_t>(count);
    }
    char extra{};
    for (;;) {
        const auto count = ::read(file.descriptor, &extra, 1);
        if (count < 0 && errno == EINTR)
            continue;
        if (count != 0 || bounded.back() != '\n')
            return false;
        break;
    }
    if (bounded.find('\0') != std::string::npos || bounded.find('\r') != std::string::npos)
        return false;
    contents = std::move(bounded);
    return true;
}

template <std::size_t count>
bool split_colons(std::string_view line, std::array<std::string_view, count>& fields) {
    std::size_t begin = 0;
    for (std::size_t index = 0; index + 1 < count; ++index) {
        const auto separator = line.find(':', begin);
        if (separator == std::string_view::npos)
            return false;
        fields[index] = line.substr(begin, separator - begin);
        begin = separator + 1;
    }
    fields.back() = line.substr(begin);
    return fields.back().find(':') == std::string_view::npos;
}

bool decimal_id(std::string_view text, std::uint64_t& value) {
    if (text.empty() || text.size() > 20)
        return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

bool direct_member_list(std::string_view field, std::string_view username, bool& listed) {
    listed = false;
    std::size_t begin = 0;
    while (begin < field.size()) {
        const auto separator = field.find(',', begin);
        const auto end = separator == std::string_view::npos ? field.size() : separator;
        const auto member = field.substr(begin, end - begin);
        if (member.empty() || member.size() > 64)
            return false;
        if (member == username)
            listed = true;
        if (separator == std::string_view::npos)
            break;
        begin = separator + 1;
        if (begin == field.size())
            return false;
    }
    return true;
}

bool local_group_membership(std::string_view name, gid_t gid, std::string_view username) {
    if (name.empty() || name.size() > 64)
        return false;
    std::string file;
    if (!read_local_identity_file("/etc/group", file))
        return false;
    std::size_t matches = 0;
    bool member = false;
    std::size_t begin = 0;
    while (begin < file.size()) {
        const auto end = file.find('\n', begin);
        if (end == std::string::npos || end - begin > max_identity_line)
            return false;
        const std::string_view line(file.data() + begin, end - begin);
        begin = end + 1;
        if (line.empty() || line.front() == '#')
            continue;
        std::array<std::string_view, 4> fields{};
        std::uint64_t entry_gid = 0;
        if (!split_colons(line, fields) || fields[0].empty() || !decimal_id(fields[2], entry_gid) ||
            entry_gid > static_cast<std::uint64_t>(std::numeric_limits<gid_t>::max()))
            return false;
        bool listed = false;
        if (!direct_member_list(fields[3], username, listed))
            return false;
        if (fields[0] == name || entry_gid == gid) {
            if (fields[0] != name || entry_gid != gid || ++matches != 1)
                return false; // A duplicate name or numeric GID is ambiguous.
            member = listed;
        }
    }
    // Only direct local gr_mem entries grant access. Numeric aliases,
    // primary-GID shortcuts and NSS nested/remote group expansion do not.
    return matches == 1 && (username.empty() || member);
}

bool nss_group_matches(const std::string& name, gid_t gid) {
    std::array<char, 16384> buffer{};
    group entry{};
    group* found = nullptr;
    return ::getgrnam_r(name.c_str(), &entry, buffer.data(), buffer.size(), &found) == 0 && found &&
           entry.gr_name && name == entry.gr_name && entry.gr_gid == gid;
}

bool local_username(uid_t uid, std::string& username) {
    std::array<char, 16384> buffer{};
    passwd entry{};
    passwd* found = nullptr;
    if (::getpwuid_r(uid, &entry, buffer.data(), buffer.size(), &found) != 0 || !found ||
        !entry.pw_name || entry.pw_uid != uid)
        return false;
    const auto length = ::strnlen(entry.pw_name, 65);
    if (length == 0 || length > 64)
        return false;
    username.assign(entry.pw_name, length);
    std::string file;
    if (!read_local_identity_file("/etc/passwd", file))
        return false;
    std::size_t matches = 0;
    std::size_t begin = 0;
    while (begin < file.size()) {
        const auto end = file.find('\n', begin);
        if (end == std::string::npos || end - begin > max_identity_line)
            return false;
        const std::string_view line(file.data() + begin, end - begin);
        begin = end + 1;
        if (line.empty() || line.front() == '#')
            continue;
        std::array<std::string_view, 7> fields{};
        std::uint64_t entry_uid = 0;
        std::uint64_t entry_gid = 0;
        if (!split_colons(line, fields) || fields[0].empty() || !decimal_id(fields[2], entry_uid) ||
            !decimal_id(fields[3], entry_gid) ||
            entry_uid > static_cast<std::uint64_t>(std::numeric_limits<uid_t>::max()) ||
            entry_gid > static_cast<std::uint64_t>(std::numeric_limits<gid_t>::max()))
            return false;
        if (fields[0] == username || entry_uid == uid) {
            if (fields[0] != username || entry_uid != uid || ++matches != 1)
                return false;
        }
    }
    return matches == 1;
}

bool member_of_group(uid_t uid, gid_t admin_group, const std::string& admin_group_name) {
    if (uid == 0)
        return false; // Root does not acquire admin authority implicitly.
    std::string username;
    return local_username(uid, username) && nss_group_matches(admin_group_name, admin_group) &&
           local_group_membership(admin_group_name, admin_group, username);
}

std::string packet(std::string_view kind, std::string_view command_id, std::string_view code,
                   std::uint64_t cursor, std::uint64_t oldest, std::uint64_t start_denials,
                   std::uint64_t stop_denials, std::size_t clients, std::string_view epoch) {
    std::string result;
    result.reserve(192);
    result += "MAPP/1\n";
    result += kind;
    result += '\n';
    result += command_id;
    result += '\n';
    result += code;
    result += '\n';
    result += std::to_string(cursor);
    result += '\n';
    result += std::to_string(oldest);
    result += "\nstopped\n";
    result += std::to_string(start_denials);
    result += '\n';
    result += std::to_string(stop_denials);
    result += '\n';
    result += std::to_string(clients);
    result += '\n';
    result += epoch;
    result += '\n';
    return result;
}

} // namespace

struct AdminServer::Impl {
    struct Client {
        int descriptor = -1;
        uid_t peer_uid = 0;
        bool closing = false;
        bool pending = false;
        std::string pending_command_id;
        std::uint64_t pending_cursor = 0;
        std::string pending_project_id;
        std::chrono::steady_clock::time_point deadline{};
        std::chrono::steady_clock::time_point last_activity{};
    };

    struct Receipt {
        uid_t principal = 0;
        std::string project_id;
        std::uint64_t generation = 0;
        std::string command_id;
        std::string canonical_payload;
        std::string result;
    };
    struct ExpiryPreview {
        uid_t principal = 0;
        std::string project_id;
        std::string canonical_payload;
        std::uint64_t policy_revision = 0;
        mapp::Project::LiveExpiryPlan plan;
        ProjectAcl::ArtifactPlan artifacts;
        std::string response;
    };

    struct Event {
        std::uint64_t cursor = 0;
        std::uint64_t start_denials = 0;
        std::uint64_t stop_denials = 0;
    };

    struct Enrollment {
        uid_t principal = 0;
        std::string project_id;
        std::string transaction_id;
        std::string digest;
        std::size_t expected = 0;
        std::string public_chain;
        std::chrono::steady_clock::time_point deadline{};
    };

    Impl(int directory, std::string path, gid_t group, std::string group_name,
         int state_directory, std::string state_path, mapp::proxy::Listener* proxy_listener,
         int prior_schema, std::function<bool(std::string_view)> close_remote,
         std::function<RemoteIngressStatus()> remote_state)
        : runtime_directory(directory), runtime_path(std::move(path)), admin_group(group),
          admin_group_name(std::move(group_name)), listener(proxy_listener),
          close_remote_client(std::move(close_remote)),
          remote_status(std::move(remote_state)) {
        if (state_directory >= 0) {
            acl = std::make_unique<ProjectAcl>(state_directory, std::move(state_path),
                                               runtime_directory, listener
                                                   ? listener->service_budget() : nullptr);
            if (acl && acl->ready())
                client_auth = std::make_shared<ClientAuthRegistry>(state_directory, prior_schema);
        }
    }

    int runtime_directory;
    std::string runtime_path;
    gid_t admin_group;
    std::string admin_group_name;
    mapp::proxy::Listener* listener = nullptr;
    std::unique_ptr<ProjectAcl> acl;
    std::shared_ptr<ClientAuthRegistry> client_auth;
    std::function<bool(std::string_view)> close_remote_client;
    std::function<RemoteIngressStatus()> remote_status;
    std::map<std::string, int> writer_leases;
    std::map<std::string, std::unique_ptr<mapp::Project>> project_writers;
    std::mutex writer_map_mutex;
    std::map<std::string, std::uint64_t> project_cursors;
    struct ObservedListener {
        std::string project_id;
        std::uint64_t generation = 0;
        mapp::proxy::ListenerState state = mapp::proxy::ListenerState::stopped;
        std::size_t connections = 0;
        std::size_t queued = 0;
    };
    std::optional<ObservedListener> observed_listener;
    std::string socket_path;
    int listening = -1;
    int wake_read = -1;
    int wake_write = -1;
    dev_t socket_device = 0;
    ino_t socket_inode = 0;
    std::atomic<bool> running{false};
    std::atomic<bool> stopping{false};
    std::thread worker;
    std::mutex lifecycle;
    std::vector<Client> clients;
    std::deque<Receipt> receipts;
    std::vector<Enrollment> enrollments;
    std::map<std::string, ExpiryPreview> expiry_previews;
    std::deque<Event> events;
    std::uint64_t cursor = 0;
    std::uint64_t start_denials = 0;
    std::uint64_t stop_denials = 0;
    std::string epoch;

    std::shared_ptr<mapp::LiveHistory> capture_for_project(
        std::string_view id, std::uint64_t generation) {
        if (!running.load() || !acl || !acl->ready() || generation == 0)
            return {};
        std::lock_guard guard(writer_map_mutex);
        const auto writer = project_writers.find(std::string(id));
        if (writer == project_writers.end() || !writer->second ||
            writer->second->id() != id) return {};
        return std::make_shared<mapp::LiveHistory>(*writer->second, generation);
    }

    [[nodiscard]] std::uint64_t oldest_cursor() const {
        return events.empty() ? 0 : events.front().cursor;
    }

    void cleanup_socket() noexcept {
        if (!socket_inode)
            return;
        struct stat current{};
        if (::fstatat(runtime_directory, socket_name, &current, AT_SYMLINK_NOFOLLOW) == 0 &&
            S_ISSOCK(current.st_mode) && current.st_dev == socket_device &&
            current.st_ino == socket_inode && current.st_uid == ::geteuid())
            (void)::unlinkat(runtime_directory, socket_name, 0);
        socket_inode = 0;
    }

    void cleanup_transport() noexcept {
        if (listening >= 0) {
            (void)::close(listening);
            listening = -1;
        }
        if (wake_read >= 0) {
            (void)::close(wake_read);
            wake_read = -1;
        }
        if (wake_write >= 0) {
            (void)::close(wake_write);
            wake_write = -1;
        }
        cleanup_socket();
    }

    void cleanup_descriptors() noexcept {
        cleanup_transport();
        {
            std::lock_guard guard(writer_map_mutex);
            project_writers.clear();
        }
        for (const auto& [id, descriptor] : writer_leases)
            (void)::close(descriptor);
        writer_leases.clear();
        project_cursors.clear();
        observed_listener.reset();
    }

    [[nodiscard]] AdminStartError start() noexcept {
        std::lock_guard guard(lifecycle);
        try {
            if (running.load())
                return AdminStartError::none;
            if (worker.joinable())
                return AdminStartError::worker_failed;
            struct stat directory{};
            struct stat path{};
            if (runtime_directory < 0 || runtime_path.empty() || runtime_path.front() != '/' ||
                runtime_path.find('\0') != std::string::npos ||
                ::fstat(runtime_directory, &directory) != 0 ||
                ::lstat(runtime_path.c_str(), &path) != 0 || !S_ISDIR(directory.st_mode) ||
                !S_ISDIR(path.st_mode) || directory.st_dev != path.st_dev ||
                directory.st_ino != path.st_ino || directory.st_uid != ::geteuid() ||
                (directory.st_mode & 07777) != 0750)
                return AdminStartError::unsafe_runtime_directory;
            if (!nss_group_matches(admin_group_name, admin_group) ||
                !local_group_membership(admin_group_name, admin_group, {}))
                return AdminStartError::invalid_group;
            std::string new_epoch;
            if (!random_epoch(new_epoch))
                return AdminStartError::entropy_failed;

            socket_path = runtime_path + '/' + socket_name;
            sockaddr_un address{};
            if (socket_path.size() >= sizeof(address.sun_path))
                return AdminStartError::unsafe_runtime_directory;
            address.sun_family = AF_UNIX;
            std::memcpy(address.sun_path, socket_path.c_str(), socket_path.size() + 1);

            struct stat existing{};
            if (::fstatat(runtime_directory, socket_name, &existing, AT_SYMLINK_NOFOLLOW) == 0) {
                if (!S_ISSOCK(existing.st_mode) || existing.st_uid != ::geteuid())
                    return AdminStartError::unsafe_socket_path;
                const int probe =
                    ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
                if (probe < 0)
                    return AdminStartError::socket_failed;
                const int connected =
                    ::connect(probe, reinterpret_cast<sockaddr*>(&address), sizeof(address));
                const int connect_error = errno;
                (void)::close(probe);
                if (connected == 0 || connect_error != ECONNREFUSED)
                    return AdminStartError::unsafe_socket_path;
                struct stat rechecked{};
                if (::fstatat(runtime_directory, socket_name, &rechecked, AT_SYMLINK_NOFOLLOW) !=
                        0 ||
                    rechecked.st_dev != existing.st_dev || rechecked.st_ino != existing.st_ino ||
                    ::unlinkat(runtime_directory, socket_name, 0) != 0)
                    return AdminStartError::unsafe_socket_path;
            } else if (errno != ENOENT) {
                return AdminStartError::unsafe_socket_path;
            }

            listening = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
            if (listening < 0)
                return AdminStartError::socket_failed;
            // A client may send immediately after connect, before accept4 runs.
            // Enable credential attachment on the listening socket so the first
            // queued packet has SCM_CREDENTIALS as well as later packets.
            const int pass_credentials = 1;
            if (::setsockopt(listening, SOL_SOCKET, SO_PASSCRED, &pass_credentials,
                             sizeof(pass_credentials)) != 0) {
                cleanup_descriptors();
                return AdminStartError::socket_failed;
            }
            if (::bind(listening, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
                cleanup_descriptors();
                return AdminStartError::bind_failed;
            }
            // The directory is owner-writable only. Initially restrictive socket
            // permissions are widened to exactly 0660 only after ownership is set.
            if (::fchownat(runtime_directory, socket_name, ::geteuid(), directory.st_gid,
                           AT_SYMLINK_NOFOLLOW) != 0 ||
                ::fchmodat(runtime_directory, socket_name, 0660, 0) != 0) {
                struct stat bound{};
                if (::fstatat(runtime_directory, socket_name, &bound, AT_SYMLINK_NOFOLLOW) == 0) {
                    socket_device = bound.st_dev;
                    socket_inode = bound.st_ino;
                }
                cleanup_descriptors();
                return AdminStartError::permission_failed;
            }
            struct stat bound{};
            if (::fstatat(runtime_directory, socket_name, &bound, AT_SYMLINK_NOFOLLOW) != 0 ||
                !S_ISSOCK(bound.st_mode) || bound.st_uid != ::geteuid() ||
                bound.st_gid != directory.st_gid || (bound.st_mode & 07777) != 0660) {
                if (S_ISSOCK(bound.st_mode)) {
                    socket_device = bound.st_dev;
                    socket_inode = bound.st_ino;
                }
                cleanup_descriptors();
                return AdminStartError::permission_failed;
            }
            socket_device = bound.st_dev;
            socket_inode = bound.st_ino;
            if (::listen(listening, static_cast<int>(max_clients)) != 0) {
                cleanup_descriptors();
                return AdminStartError::listen_failed;
            }
            if (acl) {
                if (!acl->ready() || !client_auth || !client_auth->ready()) {
                    cleanup_descriptors();
                    return AdminStartError::unsafe_state_directory;
                }
                for (const auto& id : acl->ids()) {
                    const int lease = acl->acquire_writer(id);
                    if (lease < 0) {
                        cleanup_descriptors();
                        return AdminStartError::unsafe_state_directory;
                    }
                    writer_leases.emplace(id, lease);
                    project_cursors.emplace(id, 0);
                    try {
                        const auto file = acl->path(id);
                        auto writer = std::make_unique<mapp::Project>(
                            file, mapp::Project::Open::existing);
                        if (writer->id() != id) {
                            cleanup_descriptors();
                            return AdminStartError::unsafe_state_directory;
                        }
                        {
                            std::lock_guard guard(writer_map_mutex);
                            project_writers.emplace(id, std::move(writer));
                        }
                    } catch (...) {
                        cleanup_descriptors();
                        return AdminStartError::unsafe_state_directory;
                    }
                }
            }
            int wake[2]{-1, -1};
            if (::pipe2(wake, O_CLOEXEC | O_NONBLOCK) != 0) {
                cleanup_descriptors();
                return AdminStartError::worker_failed;
            }
            wake_read = wake[0];
            wake_write = wake[1];
            epoch = std::move(new_epoch);
            receipts.clear();
            enrollments.clear();
            expiry_previews.clear();
            events.clear();
            cursor = 0;
            start_denials = 0;
            stop_denials = 0;
            stopping.store(false);
            running.store(true);
            try {
                worker = std::thread([this] { run(); });
            } catch (...) {
                running.store(false);
                cleanup_descriptors();
                return AdminStartError::worker_failed;
            }
            return AdminStartError::none;
        } catch (...) {
            running.store(false);
            cleanup_descriptors();
            return AdminStartError::worker_failed;
        }
    }

    void stop_ingress() noexcept {
        std::lock_guard guard(lifecycle);
        stopping.store(true);
        if (wake_write >= 0) {
            const char signal = 'x';
            (void)::write(wake_write, &signal, 1);
        }
        if (worker.joinable())
            worker.join();
        running.store(false);
        cleanup_transport();
    }

    [[nodiscard]] bool stop() noexcept {
        stop_ingress();
        std::lock_guard guard(lifecycle);
        cleanup_descriptors();
        return !acl || acl->cleanup_runtime_spools();
    }

    bool send_packet(Client& client, const std::string& body) {
        if (client.closing || body.size() > max_raw_response) {
            client.closing = true;
            return false;
        }
        const auto sent =
            ::send(client.descriptor, body.data(), body.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
        if (sent != static_cast<ssize_t>(body.size())) {
            client.closing = true;
            return false;
        }
        client.last_activity = std::chrono::steady_clock::now();
        return true;
    }

    std::string result_packet(std::string_view command_id, std::string_view code) const {
        return packet("RESULT", command_id, code, cursor, oldest_cursor(), start_denials,
                      stop_denials, clients.size(), epoch);
    }

    std::string project_packet(std::string_view kind, std::string_view command_id,
                               std::string_view code, std::string_view project_id,
                               std::uint64_t project_cursor, std::string_view value = "-") const {
        std::string result = "MAPP/2\n";
        result += kind;
        result += '\n';
        result += command_id;
        result += '\n';
        result += code;
        result += '\n';
        result += project_id;
        result += '\n';
        result += std::to_string(project_cursor);
        result += '\n';
        result += value;
        result += '\n';
        result += epoch;
        result += '\n';
        return result;
    }

    std::string event_packet(const Event& event) const {
        return packet("EVENT", "-", "STATUS", event.cursor, oldest_cursor(), event.start_denials,
                      event.stop_denials, clients.size(), epoch);
    }

    void observe_listener() {
        if (!listener || !acl)
            return;
        const auto current = listener->status();
        const bool active = current.state != mapp::proxy::ListenerState::stopped &&
                            acl->known(current.project_id);
        const bool changed = !observed_listener || !active ||
                             observed_listener->project_id != current.project_id ||
                             observed_listener->generation != current.generation ||
                             observed_listener->state != current.state ||
                             observed_listener->connections != current.active_connections ||
                             observed_listener->queued != current.pending_intercepts;
        if (!changed)
            return;
        if (observed_listener && active &&
            observed_listener->project_id == current.project_id) {
            observed_listener = ObservedListener{current.project_id, current.generation,
                                                 current.state,
                                                 current.active_connections,
                                                 current.pending_intercepts};
            auto& revision = project_cursors[current.project_id];
            if (revision < std::numeric_limits<std::uint64_t>::max()) ++revision;
            return;
        }
        if (observed_listener) {
            auto& old_cursor = project_cursors[observed_listener->project_id];
            if (old_cursor < std::numeric_limits<std::uint64_t>::max()) ++old_cursor;
        }
        observed_listener.reset();
        if (active) {
            observed_listener = ObservedListener{current.project_id, current.generation,
                                                 current.state,
                                                 current.active_connections,
                                                 current.pending_intercepts};
            auto& current_cursor = project_cursors[current.project_id];
            if (current_cursor < std::numeric_limits<std::uint64_t>::max()) ++current_cursor;
        }
    }

    void deliver_pending() {
        observe_listener();
        const auto now = std::chrono::steady_clock::now();
        for (auto& client : clients) {
            if (client.closing || !client.pending)
                continue;
            if (!member_of_group(client.peer_uid, admin_group, admin_group_name)) {
                client.closing = true;
                continue;
            }
            if (!client.pending_project_id.empty()) {
                const auto& id = client.pending_project_id;
                std::string username;
                if (!acl || !local_username(client.peer_uid, username) ||
                    !acl->permits(id, client.peer_uid, username, ProjectGrant::read)) {
                    client.closing = true;
                    continue;
                }
                const auto current = project_cursors[id];
                if (current > max_events &&
                    client.pending_cursor < current - max_events) {
                    (void)send_packet(client, project_packet(
                        "RESULT", client.pending_command_id, "E_CURSOR_GAP", id, current,
                        std::to_string(current - max_events + 1)));
                    client.pending = false;
                    client.pending_project_id.clear();
                    continue;
                }
                if (client.pending_cursor < current) {
                    (void)send_packet(client, project_packet("EVENT", "-", "PROJECT_CHANGED",
                                                     id, client.pending_cursor + 1));
                    client.pending = false;
                    client.pending_project_id.clear();
                } else if (now >= client.deadline) {
                    (void)send_packet(client, project_packet("RESULT", client.pending_command_id,
                                                     "E_TIMEOUT", id, current));
                    client.pending = false;
                    client.pending_project_id.clear();
                }
                continue;
            }
            if (!events.empty() && client.pending_cursor < events.front().cursor - 1) {
                (void)send_packet(client, result_packet(client.pending_command_id, "E_CURSOR_GAP"));
                client.pending = false;
                continue;
            }
            if (client.pending_cursor < cursor) {
                const auto next = client.pending_cursor + 1;
                const auto event =
                    std::find_if(events.begin(), events.end(),
                                 [next](const Event& item) { return item.cursor == next; });
                if (event == events.end()) {
                    (void)send_packet(client,
                                      result_packet(client.pending_command_id, "E_CURSOR_GAP"));
                } else {
                    (void)send_packet(client, event_packet(*event));
                }
                client.pending = false;
                continue;
            }
            if (now >= client.deadline) {
                (void)send_packet(client, result_packet(client.pending_command_id, "E_TIMEOUT"));
                client.pending = false;
            }
        }
    }

    void handle_project_packet(Client& client, const ProjectRequest& request,
                               std::string_view canonical_payload) {
        const auto id = request.project_id;
        std::string username;
        if (!local_username(client.peer_uid, username)) {
            client.closing = true;
            return;
        }
        const auto cursor_for = [this, &id] {
            const auto found = project_cursors.find(id);
            return found == project_cursors.end() ? std::uint64_t{0} : found->second;
        };
        const auto preview_key = [&id, &client](std::string_view command) {
            return std::to_string(client.peer_uid) + ':' + id + ':' + std::string(command);
        };
        const auto reply = [this, &client, &request, &id, &cursor_for](
                               std::string_view code, std::string_view value = "-") {
            (void)send_packet(client, project_packet("RESULT", request.command_id, code, id,
                                                     cursor_for(), value));
        };
        if (!acl || !acl->ready()) {
            reply("E_POLICY_UNAVAILABLE");
            return;
        }
        const bool create = request.operation == ProjectOperation::create;
        const bool owner_action = request.operation == ProjectOperation::grant ||
                                  request.operation == ProjectOperation::revoke;
        const auto required = request.operation == ProjectOperation::raw ? ProjectGrant::edit
                              : request.operation == ProjectOperation::status ||
                                        request.operation == ProjectOperation::resources ||
                                        request.operation == ProjectOperation::client_status ||
                                        request.operation == ProjectOperation::history ||
                                        request.operation == ProjectOperation::subscribe
                                  ? ProjectGrant::read : ProjectGrant::operate;
        bool permitted = create;
        const mapp::Project* pinned_writer = nullptr;
        if (!create && listener) {
            const auto active = listener->status();
            if (active.project_id == id && active.state == proxy::ListenerState::running) {
                const auto writer = project_writers.find(id);
                if (writer != project_writers.end()) {
                    pinned_writer = writer->second.get();
                    permitted = owner_action
                        ? acl->owner_pinned(id, client.peer_uid, username, *writer->second)
                        : acl->permits_pinned(id, client.peer_uid, username,
                                              required, *writer->second);
                }
            }
        }
        if (!permitted && !create)
            permitted = owner_action ? acl->owner(id, client.peer_uid, username)
                                     : acl->permits(id, client.peer_uid, username, required);
        if (!permitted) {
            reply("E_ACCESS_DENIED");
            return;
        }
        if (request.operation == ProjectOperation::client_status) {
            const auto selected = listener ? listener->status() : proxy::ListenerStatus{};
            const auto current = selected.project_id == id && remote_status
                ? remote_status() : RemoteIngressStatus{};
            const auto value = std::string("pending=") +
                std::to_string(current.pending_handshakes) + ",active=" +
                std::to_string(current.active_bridges) + ",tls_denied=" +
                std::to_string(current.tls_denials) + ",identity_denied=" +
                std::to_string(current.identity_denials) + ",handoff_denied=" +
                std::to_string(current.handoff_denials) + ",capacity_denied=" +
                std::to_string(current.capacity_denials) + ",current_closed=" +
                std::to_string(current.current_closures) + ",worker_faults=" +
                std::to_string(current.worker_faults);
            reply("OK", value);
            return;
        }
        if (listener && (request.operation == ProjectOperation::read_retention ||
                         request.operation == ProjectOperation::set_retention ||
                         request.operation == ProjectOperation::preview_expiry ||
                         request.operation == ProjectOperation::purge_expired ||
                         request.operation == ProjectOperation::diagnostic ||
                         request.operation == ProjectOperation::backup)) {
            const auto active = listener->status();
            if (active.project_id == id && active.state != proxy::ListenerState::stopped) {
                reply("E_LISTENER_ACTIVE");
                return;
            }
        }
        const bool client_auth_command =
            request.operation == ProjectOperation::client_begin ||
            request.operation == ProjectOperation::client_chunk ||
            request.operation == ProjectOperation::client_commit ||
            request.operation == ProjectOperation::client_revoke;
        if (client_auth_command) {
            if (!client_auth || !client_auth->ready()) { reply("E_TRUST_UNAVAILABLE"); return; }
            // ACL and packet credentials were checked before any volatile or
            // durable receipt. A revoked operator cannot replay an old grant.
            const auto prior = std::find_if(receipts.begin(), receipts.end(),
                [&request, &client](const Receipt& item) {
                    return item.principal == client.peer_uid &&
                           item.project_id == request.project_id &&
                           item.command_id == request.command_id;
                });
            if (prior != receipts.end()) {
                if (prior->canonical_payload != canonical_payload) {
                    reply("E_COMMAND_CONFLICT");
                    return;
                }
                // An exact revoke replay must repeat both active close
                // barriers, including after a lost acknowledgement.
                if (request.operation != ProjectOperation::client_revoke) {
                    (void)send_packet(client, prior->result);
                    return;
                }
            }
            if (request.operation != ProjectOperation::client_revoke) {
                const auto durable_command = client_auth->enrollment_receipt(
                    id, request.command_id);
                const bool own_transaction_replay =
                    (request.operation == ProjectOperation::client_begin ||
                     request.operation == ProjectOperation::client_commit) &&
                    request.command_id == request.transaction_id && durable_command;
                if (durable_command.error != ClientAuthRegistry::Error::not_found &&
                    !own_transaction_replay) {
                    reply("E_COMMAND_CONFLICT");
                    return;
                }
                if (receipts.size() >= max_receipts) {
                    if (request.operation == ProjectOperation::client_commit) {
                        const auto durable = client_auth->enrollment_receipt(
                            id, request.transaction_id);
                        if (durable) { reply("OK", durable.client_id); return; }
                    }
                    reply("E_RESOURCE_LIMIT");
                    return;
                }
            }
            const auto now = std::chrono::steady_clock::now();
            std::erase_if(enrollments, [now](const Enrollment& item) {
                return item.deadline <= now;
            });
            std::string code = "OK";
            std::string value = "-";
            if (request.operation == ProjectOperation::client_begin) {
                const auto durable = client_auth->enrollment_receipt(
                    id, request.transaction_id, request.chain_digest);
                if (durable) value = durable.client_id;
                else if (durable.error != ClientAuthRegistry::Error::not_found)
                    code = client_auth_error_code(durable.error);
                else {
                    const auto existing = std::find_if(enrollments.begin(), enrollments.end(),
                        [&request](const Enrollment& item) {
                            return item.transaction_id == request.transaction_id;
                        });
                    if (existing != enrollments.end()) {
                        if (existing->principal != client.peer_uid ||
                            existing->project_id != id ||
                            existing->digest != request.chain_digest ||
                            existing->expected != request.expected_bytes)
                            code = "E_COMMAND_CONFLICT";
                        else
                            value = std::to_string(existing->public_chain.size());
                    } else {
                        std::size_t pending = 0;
                        for (const auto& item : enrollments) pending += item.expected;
                        if (enrollments.size() >= max_pending_enrollments ||
                            request.expected_bytes > max_pending_public_bytes - pending ||
                            std::count_if(enrollments.begin(), enrollments.end(),
                                [&request, &client](const Enrollment& item) {
                                    return item.principal == client.peer_uid &&
                                           item.project_id == request.project_id;
                                }) >= 2)
                            code = "E_RESOURCE_LIMIT";
                        else
                            enrollments.push_back(Enrollment{
                                client.peer_uid, id, request.transaction_id,
                                request.chain_digest,
                                static_cast<std::size_t>(request.expected_bytes), {},
                                now + idle_timeout});
                    }
                }
            } else if (request.operation == ProjectOperation::client_chunk) {
                const auto existing = std::find_if(enrollments.begin(), enrollments.end(),
                    [&request](const Enrollment& item) {
                        return item.transaction_id == request.transaction_id;
                    });
                if (existing == enrollments.end()) code = "E_TRANSACTION_UNKNOWN";
                else if (existing->principal != client.peer_uid || existing->project_id != id)
                    code = "E_ACCESS_DENIED";
                else {
                    const auto decoded = decode_public_chunk(request.public_chunk);
                    if (!decoded || decoded->empty() ||
                        request.offset > existing->public_chain.size() ||
                        decoded->size() > existing->expected -
                                           static_cast<std::size_t>(request.offset))
                        code = "E_CERT_INVALID";
                    else if (request.offset < existing->public_chain.size()) {
                        const auto offset = static_cast<std::size_t>(request.offset);
                        if (decoded->size() > existing->public_chain.size() - offset ||
                            existing->public_chain.compare(offset, decoded->size(), *decoded) != 0)
                            code = "E_COMMAND_CONFLICT";
                        else
                            value = std::to_string(existing->public_chain.size());
                    } else {
                        existing->public_chain += *decoded;
                        existing->deadline = now + idle_timeout;
                        value = std::to_string(existing->public_chain.size());
                    }
                }
            } else if (request.operation == ProjectOperation::client_commit) {
                const auto existing = std::find_if(enrollments.begin(), enrollments.end(),
                    [&request](const Enrollment& item) {
                        return item.transaction_id == request.transaction_id;
                    });
                if (existing == enrollments.end()) {
                    const auto durable = client_auth->enrollment_receipt(id, request.transaction_id);
                    if (durable) value = durable.client_id;
                    else code = durable.error == ClientAuthRegistry::Error::not_found
                        ? "E_TRANSACTION_UNKNOWN" : client_auth_error_code(durable.error);
                } else if (existing->principal != client.peer_uid || existing->project_id != id)
                    code = "E_ACCESS_DENIED";
                else if (existing->public_chain.size() != existing->expected ||
                         sha256_hex(existing->public_chain) != existing->digest)
                    code = "E_CERT_INVALID";
                else {
                    const auto durable = client_auth->enroll(id, existing->public_chain,
                        request.transaction_id, existing->digest);
                    if (durable) {
                        value = durable.client_id;
                        enrollments.erase(existing);
                        if (durable.changed) ++project_cursors[id];
                    } else code = client_auth_error_code(durable.error);
                }
            } else {
                const auto durable = client_auth->revoke(id, request.client_id,
                                                          request.command_id);
                if (!durable) code = client_auth_error_code(durable.error);
                else {
                    // The tombstone is durable before either close barrier.
                    // Replays must repeat both barriers, even if the first
                    // acknowledgement was lost.
                    const bool ingress_closed = !close_remote_client ||
                        close_remote_client(request.client_id);
                    const bool backend_closed = !listener ||
                        listener->close_authenticated(request.client_id);
                    if (!ingress_closed || !backend_closed) code = "E_CLOSE_PENDING";
                    else {
                        value = request.client_id;
                        if (durable.changed) ++project_cursors[id];
                    }
                }
            }
            const auto response = project_packet("RESULT", request.command_id, code, id,
                                                 cursor_for(), value);
            if (code == "OK" && prior == receipts.end() &&
                receipts.size() < max_receipts)
                receipts.push_back(Receipt{client.peer_uid, id, request.generation,
                                           request.command_id, std::string(canonical_payload),
                                           response});
            (void)send_packet(client, response);
            if (code == "OK") deliver_pending();
            return;
        }
        if (request.operation == ProjectOperation::resources) {
            const auto value = acl->resource_status(id, listener ? listener->status()
                                                                : proxy::ListenerStatus{});
            if (value.empty()) reply("E_POLICY_UNAVAILABLE");
            else reply("OK", value);
            return;
        }
        if (request.operation == ProjectOperation::status) {
            observe_listener();
            std::string state = "stopped";
            if (listener) {
                const auto current = listener->status();
                if (current.project_id == id) {
                    switch (current.state) {
                    case mapp::proxy::ListenerState::running: state = "running"; break;
                    case mapp::proxy::ListenerState::draining: state = "draining"; break;
                    case mapp::proxy::ListenerState::faulted: state = "faulted"; break;
                    case mapp::proxy::ListenerState::stopped: break;
                    }
                }
            }
            reply("OK", state);
            return;
        }
        if (request.operation == ProjectOperation::history) {
            try {
                const auto file = acl->path(id);
                if (file.empty()) {
                    reply("E_ACCESS_DENIED");
                    return;
                }
                mapp::Project project(file, mapp::Project::Open::read_only);
                if (project.id() != id ||
                    !acl->permits(id, client.peer_uid, username, ProjectGrant::read)) {
                    reply("E_ACCESS_DENIED");
                    return;
                }
                const auto rows = project.live_journal();
                if (!rows.rows.empty() && rows.rows.front().id > 0 &&
                    request.cursor < rows.rows.front().id - 1) {
                    reply("E_HISTORY_GAP", std::to_string(rows.rows.front().id - 1));
                    return;
                }
                const auto found = std::find_if(rows.rows.begin(), rows.rows.end(),
                                                [&request](const mapp::LiveExchange& row) {
                                                    return row.id > request.cursor;
                                                });
                if (found == rows.rows.end()) {
                    reply("OK", "END");
                    return;
                }
                const auto& row = *found;
                const auto value = std::to_string(row.id) + ':' +
                                   std::to_string(row.start.generation) + ':' +
                                   std::to_string(static_cast<int>(row.outcome));
                reply("OK", value);
            } catch (...) {
                reply("E_STORAGE");
            }
            return;
        }
        if (request.operation == ProjectOperation::subscribe) {
            const auto current = cursor_for();
            if (request.epoch != epoch || request.cursor > current) {
                reply(request.epoch != epoch ? "E_CURSOR_GAP" : "E_CURSOR_FUTURE");
                return;
            }
            if (current > max_events && request.cursor < current - max_events) {
                reply("E_CURSOR_GAP", std::to_string(current - max_events + 1));
                return;
            }
            if (request.cursor < current) {
                (void)send_packet(client, project_packet("EVENT", "-", "PROJECT_CHANGED", id,
                                                         request.cursor + 1));
                return;
            }
            client.pending = true;
            client.pending_project_id = id;
            client.pending_command_id = request.command_id;
            client.pending_cursor = request.cursor;
            client.deadline = std::chrono::steady_clock::now() + subscription_wait;
            return;
        }
        if (request.operation == ProjectOperation::raw) {
            if (!listener) {
                reply("E_NOT_PAUSED");
                return;
            }
            const auto slice = listener->read_queued_raw(
                id, request.generation, request.item, request.revision,
                request.representation, static_cast<std::size_t>(request.offset),
                static_cast<std::size_t>(request.length));
            if (!local_username(client.peer_uid, username) ||
                !member_of_group(client.peer_uid, admin_group, admin_group_name) ||
                !acl->permits(id, client.peer_uid, username, ProjectGrant::edit)) {
                client.closing = true;
                return;
            }
            if (!slice) {
                using Error = mapp::proxy::QueuedRawError;
                switch (slice.error) {
                case Error::not_running: case Error::not_found: reply("E_NOT_PAUSED"); break;
                case Error::stale_generation: reply("E_STALE_GENERATION"); break;
                case Error::stale_revision: reply("E_STALE_REVISION"); break;
                case Error::unavailable: reply("E_RAW_UNAVAILABLE"); break;
                case Error::invalid_range: reply("E_BAD_REQUEST"); break;
                case Error::worker_unavailable: reply("E_WORKER_UNAVAILABLE"); break;
                case Error::none: reply("E_INTERNAL"); break;
                }
                return;
            }
            std::string response = "MAPP/2\nRAW\n" + request.command_id + "\nOK\n" + id +
                                   '\n' + std::to_string(slice.revision) + '\n' +
                                   std::to_string(slice.display_ttl.count()) + '\n' +
                                   std::to_string(slice.bytes.size()) + '\n';
            response += slice.bytes;
            (void)send_packet(client, response);
            return;
        }
        if (request.operation == ProjectOperation::read_retention ||
            request.operation == ProjectOperation::preview_expiry) {
            const auto writer = project_writers.find(id);
            if (writer == project_writers.end()) { reply("E_STORAGE"); return; }
            try {
                const auto policy = writer->second->service_retention();
                if (request.operation == ProjectOperation::read_retention) {
                    reply("OK", std::to_string(policy.revision) + ':' +
                                std::to_string(policy.history_hours) + ':' +
                                std::to_string(policy.spool_hours) + ':' +
                                std::to_string(policy.diagnostic_hours) + ':' +
                                std::to_string(policy.backup_hours));
                    return;
                }
                const auto key = preview_key(request.command_id);
                const auto prior = expiry_previews.find(key);
                if (prior != expiry_previews.end()) {
                    if (prior->second.principal == client.peer_uid &&
                        prior->second.project_id == id &&
                        prior->second.canonical_payload == canonical_payload)
                        (void)send_packet(client, prior->second.response);
                    else reply("E_COMMAND_CONFLICT");
                    return;
                }
                // At most four pending previews belong to one project. A
                // project cannot exhaust another project's preview budget.
                const auto in_project = std::count_if(expiry_previews.begin(),
                    expiry_previews.end(), [&id](const auto& item) {
                        return item.second.project_id == id;
                    });
                if (in_project >= 4) {
                    const auto oldest = std::find_if(expiry_previews.begin(),
                        expiry_previews.end(), [&id](const auto& item) {
                            return item.second.project_id == id;
                        });
                    expiry_previews.erase(oldest);
                }
                const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                const auto cutoff = now - static_cast<std::int64_t>(policy.history_hours) *
                                          60 * 60 * 1000;
                const auto plan = writer->second->preview_live_expiry(cutoff);
                const auto artifacts = acl->preview_artifacts(id, policy, now);
                if (!artifacts) { reply("E_STORAGE"); return; }
                const auto value = request.command_id + ':' +
                    std::to_string(plan.journal_ids.size()) + ':' +
                    std::to_string(plan.frozen_revisions.size()) + ':' +
                    std::to_string(plan.frozen_rows) + ':' +
                    std::to_string(plan.collateral_rows) + ':' +
                    std::to_string(plan.held_expired_rows) + ':' +
                    std::to_string(plan.previously_expired) + ':' +
                    std::to_string(artifacts->expired.size()) + ':' +
                    std::to_string(artifacts->bytes);
                const auto response = project_packet("RESULT", request.command_id, "OK", id,
                                                     cursor_for(), value);
                expiry_previews.emplace(key,
                    ExpiryPreview{client.peer_uid, id, std::string(canonical_payload),
                                  policy.revision, plan, *artifacts, response});
                (void)send_packet(client, response);
            } catch (...) { reply("E_STORAGE"); }
            return;
        }
        const auto existing = std::find_if(receipts.begin(), receipts.end(),
                                           [&request, &client](const Receipt& receipt) {
                                               return receipt.principal == client.peer_uid &&
                                                      receipt.project_id == request.project_id &&
                                                      receipt.generation == request.generation &&
                                                      receipt.command_id == request.command_id;
                                           });
        if (existing != receipts.end()) {
            (void)send_packet(client, existing->canonical_payload == canonical_payload
                                          ? existing->result
                                          : project_packet("RESULT", request.command_id,
                                                           "E_COMMAND_CONFLICT", id,
                                                           cursor_for()));
            return;
        }
        if (receipts.size() >= max_receipts || cursor_for() ==
                std::numeric_limits<std::uint64_t>::max()) {
            reply("E_RESOURCE_LIMIT");
            return;
        }
        std::string result_id = id;
        std::string result_value = "-";
        if (create) {
            auto created = acl->create(client.peer_uid, username);
            result_id = created.id;
            if (result_id.empty() || !created.writer) {
                reply("E_STORAGE");
                return;
            }
            const int lease = created.release_lease();
            if (lease < 0) {
                reply("E_WRITER_BUSY");
                return;
            }
            writer_leases.emplace(result_id, lease);
            {
                std::lock_guard guard(writer_map_mutex);
                project_writers.emplace(result_id, std::move(created.writer));
            }
            project_cursors.emplace(result_id, 0);
            result_value = result_id;
        } else if (request.operation == ProjectOperation::grant) {
            std::string subject_name;
            if (!member_of_group(static_cast<uid_t>(request.subject), admin_group,
                                 admin_group_name) ||
                !local_username(static_cast<uid_t>(request.subject), subject_name)) {
                reply("E_ACCESS_DENIED");
                return;
            }
            if (!acl->grant(id, client.peer_uid, username, static_cast<uid_t>(request.subject),
                            subject_name, request.role, pinned_writer)) {
                reply("E_STORAGE");
                return;
            }
            ++project_cursors[id];
        } else if (request.operation == ProjectOperation::revoke) {
            if (!acl->revoke(id, client.peer_uid, username,
                             static_cast<uid_t>(request.subject), pinned_writer)) {
                reply("E_STORAGE");
                return;
            }
            ++project_cursors[id];
            // A connected controller may already display a one-shot raw
            // slice. Closing every socket for the revoked principal signals
            // immediate invalidation, including ordinary non-subscription
            // connections, without putting raw bytes on an event channel.
            for (auto& connected : clients) {
                if (connected.peer_uid == static_cast<uid_t>(request.subject))
                    connected.closing = true;
            }
        } else if (request.operation == ProjectOperation::set_retention) {
            const auto writer = project_writers.find(id);
            if (writer == project_writers.end()) { reply("E_STORAGE"); return; }
            auto policy = request.retention;
            try {
                if (!writer->second->set_service_retention(policy)) {
                    reply("E_STALE_POLICY"); return;
                }
            } catch (...) { reply("E_STORAGE"); return; }
            ++project_cursors[id];
            result_value = std::to_string(policy.revision);
            for (auto item = expiry_previews.begin(); item != expiry_previews.end(); )
                item = item->second.project_id == id ? expiry_previews.erase(item) : ++item;
        } else if (request.operation == ProjectOperation::purge_expired) {
            const auto reviewed = expiry_previews.find(preview_key(request.preview_token));
            if (reviewed == expiry_previews.end()) { reply("E_PREVIEW_REQUIRED"); return; }
            if (reviewed->second.principal != client.peer_uid ||
                reviewed->second.project_id != id) { reply("E_ACCESS_DENIED"); return; }
            const auto writer = project_writers.find(id);
            if (writer == project_writers.end()) { reply("E_STORAGE"); return; }
            if (listener) {
                const auto current = listener->status();
                if (current.project_id == id &&
                    current.state != mapp::proxy::ListenerState::stopped) {
                    reply("E_LISTENER_ACTIVE"); return;
                }
            }
            try {
                if (writer->second->service_retention().revision !=
                        reviewed->second.policy_revision ||
                    writer->second->preview_live_expiry(reviewed->second.plan.cutoff_ms) !=
                        reviewed->second.plan) {
                    reply("E_PREVIEW_STALE"); return;
                }
                if (!acl->purge_artifacts(reviewed->second.artifacts) ||
                    !writer->second->purge_live_expiry(reviewed->second.plan)) {
                    reply("E_PURGE_PARTIAL"); return;
                }
            } catch (...) { reply("E_PURGE_PARTIAL"); return; }
            result_value = std::to_string(reviewed->second.plan.journal_ids.size()) + ':' +
                           std::to_string(reviewed->second.plan.frozen_revisions.size()) + ':' +
                           std::to_string(reviewed->second.artifacts.expired.size());
            ++project_cursors[id];
            for (auto item = expiry_previews.begin(); item != expiry_previews.end(); )
                item = item->second.project_id == id ? expiry_previews.erase(item) : ++item;
        } else if (request.operation == ProjectOperation::diagnostic ||
                   request.operation == ProjectOperation::backup) {
            const auto writer = project_writers.find(id);
            if (writer == project_writers.end()) { reply("E_STORAGE"); return; }
            if (request.operation == ProjectOperation::backup && listener) {
                const auto current = listener->status();
                if (current.project_id == id &&
                    current.state != mapp::proxy::ListenerState::stopped) {
                    reply("E_LISTENER_ACTIVE"); return;
                }
            }
            try {
                result_value = request.operation == ProjectOperation::diagnostic
                    ? acl->create_diagnostic(id, writer->second->service_retention().revision,
                                             listener ? listener->status() : proxy::ListenerStatus{})
                    : acl->create_backup(id, *writer->second);
            } catch (...) { result_value.clear(); }
            if (result_value.empty()) { reply("E_STORAGE"); return; }
            ++project_cursors[id];
        }
        const auto response = project_packet("RESULT", request.command_id, "OK", id,
                                             cursor_for(), result_value);
        receipts.push_back(Receipt{client.peer_uid, id, request.generation, request.command_id,
                                   std::string(canonical_payload), response});
        (void)send_packet(client, response);
        deliver_pending();
    }

    void handle_packet(Client& client) {
        std::array<char, max_packet + 1> data{};
        alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(ucred))> ancillary{};
        iovec payload{data.data(), data.size()};
        msghdr message{};
        message.msg_iov = &payload;
        message.msg_iovlen = 1;
        message.msg_control = ancillary.data();
        message.msg_controllen = ancillary.size();
        const auto received =
            ::recvmsg(client.descriptor, &message, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (received < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
                client.closing = true;
            return;
        }
        ucred sender{};
        bool credential_found = false;
        bool invalid_control = false;
        for (auto* control = CMSG_FIRSTHDR(&message); control != nullptr;
             control = CMSG_NXTHDR(&message, control)) {
            if (control->cmsg_level == SOL_SOCKET && control->cmsg_type == SCM_RIGHTS) {
                // Even a rejected/truncated packet may transfer descriptors.
                // Close every one the kernel delivered before closing the peer.
                if (control->cmsg_len < CMSG_LEN(0)) {
                    invalid_control = true;
                    continue;
                }
                const auto bytes = control->cmsg_len - CMSG_LEN(0);
                for (std::size_t offset = 0; offset + sizeof(int) <= bytes; offset += sizeof(int)) {
                    int transferred = -1;
                    std::memcpy(&transferred, CMSG_DATA(control) + offset, sizeof(transferred));
                    if (transferred >= 0)
                        (void)::close(transferred);
                }
                invalid_control = true;
            } else if (control->cmsg_level == SOL_SOCKET && control->cmsg_type == SCM_CREDENTIALS &&
                       control->cmsg_len == CMSG_LEN(sizeof(sender)) && !credential_found) {
                std::memcpy(&sender, CMSG_DATA(control), sizeof(sender));
                credential_found = true;
            } else {
                invalid_control = true;
            }
        }
        // A truncated control buffer cannot establish which process sent the
        // packet. No result may precede per-packet authentication.
        if (received == 0 || (message.msg_flags & MSG_CTRUNC) != 0 || invalid_control) {
            client.closing = true;
            return;
        }
        // The packet sender must still be the authenticated connecting UID.
        // This blocks an unprivileged recipient of a delegated connected FD.
        if (!credential_found || sender.uid != client.peer_uid ||
            !member_of_group(sender.uid, admin_group, admin_group_name)) {
            client.closing = true;
            return;
        }
        if ((message.msg_flags & MSG_TRUNC) != 0 || received > static_cast<ssize_t>(max_packet)) {
            (void)send_packet(client, result_packet("-", "E_BAD_REQUEST"));
            client.closing = true;
            return;
        }
        const std::string_view bytes(data.data(), static_cast<std::size_t>(received));
        if (bytes.starts_with("MAPP/2\n")) {
            ProjectRequest project_request;
            if (parse_project_request(bytes, project_request) != ParseError::none) {
                (void)send_packet(client, project_packet("RESULT", "-", "E_BAD_REQUEST",
                                                         service_project, 0));
                client.closing = true;
                return;
            }
            handle_project_packet(client, project_request, bytes);
            return;
        }
        Request request;
        const auto parsed = parse_request(
            bytes, request);
        if (parsed != ParseError::none) {
            (void)send_packet(client, result_packet("-", parsed == ParseError::version
                                                             ? "E_UNSUPPORTED_VERSION"
                                                             : "E_BAD_REQUEST"));
            client.closing = true;
            return;
        }
        if (request.operation == Operation::status) {
            (void)send_packet(client, result_packet(request.command_id, "OK"));
            return;
        }
        if (request.operation == Operation::subscribe) {
            if (request.epoch != epoch) {
                (void)send_packet(client, result_packet(request.command_id, "E_CURSOR_GAP"));
                return;
            }
            if (request.cursor > cursor) {
                (void)send_packet(client, result_packet(request.command_id, "E_CURSOR_FUTURE"));
                return;
            }
            if (!events.empty() && request.cursor < events.front().cursor - 1) {
                (void)send_packet(client, result_packet(request.command_id, "E_CURSOR_GAP"));
                return;
            }
            if (request.cursor < cursor) {
                const auto next = request.cursor + 1;
                const auto event =
                    std::find_if(events.begin(), events.end(),
                                 [next](const Event& item) { return item.cursor == next; });
                if (event == events.end())
                    (void)send_packet(client, result_packet(request.command_id, "E_CURSOR_GAP"));
                else
                    (void)send_packet(client, event_packet(*event));
                return;
            }
            client.pending = true;
            client.pending_command_id = request.command_id;
            client.pending_cursor = request.cursor;
            client.deadline = std::chrono::steady_clock::now() + subscription_wait;
            return;
        }

        // The v1 Start/Stop controls remain unavailable, but an installed
        // service must still check its current project grant before looking up
        // any old receipt or returning a project-scoped result.
        std::string username;
        if (acl && (!local_username(client.peer_uid, username) ||
                    !acl->permits(request.project_id, client.peer_uid, username,
                                  ProjectGrant::operate))) {
            (void)send_packet(client, result_packet(request.command_id, "E_ACCESS_DENIED"));
            return;
        }

        const auto existing = std::find_if(receipts.begin(), receipts.end(),
                                           [&request, &client](const Receipt& receipt) {
                                               return receipt.principal == client.peer_uid &&
                                                      receipt.project_id == request.project_id &&
                                                      receipt.generation == request.generation &&
                                                      receipt.command_id == request.command_id;
                                           });
        if (existing != receipts.end()) {
            (void)send_packet(client,
                              existing->canonical_payload == request.canonical_payload
                                  ? existing->result
                                  : result_packet(request.command_id, "E_COMMAND_CONFLICT"));
            return;
        }
        if (receipts.size() >= max_receipts ||
            cursor == std::numeric_limits<std::uint64_t>::max() ||
            start_denials == std::numeric_limits<std::uint64_t>::max() ||
            stop_denials == std::numeric_limits<std::uint64_t>::max()) {
            (void)send_packet(client, result_packet(request.command_id, "E_RESOURCE_LIMIT"));
            return;
        }
        // MAP-209/210 have not supplied remote client identity and destination
        // policy. No command reaches Listener::start.
        if (request.operation == Operation::start)
            ++start_denials;
        else
            ++stop_denials;
        events.push_back(Event{++cursor, start_denials, stop_denials});
        if (events.size() > max_events)
            events.pop_front();
        auto outcome = result_packet(request.command_id, "E_POLICY_UNAVAILABLE");
        receipts.push_back(Receipt{client.peer_uid, request.project_id, request.generation,
                                   request.command_id, request.canonical_payload, outcome});
        (void)send_packet(client, outcome);
        deliver_pending();
    }

    void accept_ready() {
        // Bound work per poll turn so a connecting local peer cannot keep the
        // worker in accept while a stop request or existing client waits.
        for (std::size_t accepted = 0; accepted < max_clients * 2; ++accepted) {
            const int descriptor =
                ::accept4(listening, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (descriptor < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                    return;
                if (errno == EINTR || errno == ECONNABORTED)
                    continue;
                if (errno == EMFILE || errno == ENFILE) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    return;
                }
                std::cerr << "MAPP_SERVICE_ERROR E_ADMIN_ACCEPT\n";
                std::abort();
            }
            ucred peer{};
            socklen_t size = sizeof(peer);
            if (clients.size() >= max_clients ||
                ::getsockopt(descriptor, SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 ||
                size != sizeof(peer) || !member_of_group(peer.uid, admin_group, admin_group_name)) {
                (void)::close(descriptor);
                continue;
            }
            const int enabled = 1;
            if (::setsockopt(descriptor, SOL_SOCKET, SO_PASSCRED, &enabled, sizeof(enabled)) != 0) {
                (void)::close(descriptor);
                continue;
            }
            Client client;
            client.descriptor = descriptor;
            client.peer_uid = peer.uid;
            client.last_activity = std::chrono::steady_clock::now();
            clients.push_back(std::move(client));
        }
    }

    void remove_closed() {
        for (auto& client : clients) {
            if (client.closing && client.descriptor >= 0) {
                (void)::close(client.descriptor);
                client.descriptor = -1;
            }
        }
        clients.erase(std::remove_if(clients.begin(), clients.end(),
                                     [](const Client& client) { return client.closing; }),
                      clients.end());
    }

    void run() {
        try {
            while (!stopping.load()) {
                std::vector<pollfd> descriptors;
                descriptors.reserve(2 + max_clients);
                descriptors.push_back(pollfd{listening, POLLIN, 0});
                descriptors.push_back(pollfd{wake_read, POLLIN, 0});
                for (const auto& client : clients)
                    descriptors.push_back(pollfd{
                        client.descriptor, static_cast<short>(client.pending ? 0 : POLLIN), 0});
                const auto observed = ::poll(descriptors.data(), descriptors.size(), 100);
                if (observed < 0 && errno != EINTR) {
                    std::cerr << "MAPP_SERVICE_ERROR E_ADMIN_POLL\n";
                    std::abort();
                }
                if (stopping.load())
                    break;
                if ((descriptors[1].revents & POLLIN) != 0) {
                    std::array<char, 32> discarded{};
                    (void)::read(wake_read, discarded.data(), discarded.size());
                    if (stopping.load())
                        break;
                }
                const auto old_clients = clients.size();
                for (std::size_t index = 0; index < old_clients; ++index) {
                    const auto flags = descriptors[index + 2].revents;
                    auto& client = clients[index];
                    if ((flags & (POLLHUP | POLLERR | POLLNVAL)) != 0)
                        client.closing = true;
                    else if ((flags & POLLIN) != 0 && !client.pending)
                        handle_packet(client);
                }
                if ((descriptors[0].revents & POLLIN) != 0)
                    accept_ready();
                const auto now = std::chrono::steady_clock::now();
                for (auto& client : clients) {
                    if (!client.pending && now - client.last_activity > idle_timeout)
                        client.closing = true;
                }
                deliver_pending();
                remove_closed();
            }
        } catch (...) {
            std::cerr << "MAPP_SERVICE_ERROR E_ADMIN_INTERNAL\n";
            std::abort();
        }
        for (auto& client : clients) {
            if (client.descriptor >= 0)
                (void)::close(client.descriptor);
        }
        clients.clear();
        running.store(false);
    }
};

const char* admin_error_code(AdminStartError error) noexcept {
    switch (error) {
    case AdminStartError::none:
        return "OK";
    case AdminStartError::unsafe_runtime_directory:
        return "E_ADMIN_RUNTIME";
    case AdminStartError::unsafe_socket_path:
        return "E_ADMIN_PATH";
    case AdminStartError::invalid_group:
        return "E_ADMIN_GROUP";
    case AdminStartError::entropy_failed:
        return "E_ADMIN_ENTROPY";
    case AdminStartError::socket_failed:
        return "E_ADMIN_SOCKET";
    case AdminStartError::bind_failed:
        return "E_ADMIN_BIND";
    case AdminStartError::permission_failed:
        return "E_ADMIN_PERMISSIONS";
    case AdminStartError::listen_failed:
        return "E_ADMIN_LISTEN";
    case AdminStartError::worker_failed:
        return "E_ADMIN_WORKER";
    case AdminStartError::unsafe_state_directory:
        return "E_ADMIN_STATE";
    }
    return "E_ADMIN_INTERNAL";
}

AdminServer::AdminServer(int runtime_directory_fd, std::string runtime_directory_path,
                         gid_t admin_group, std::string admin_group_name,
                         int state_directory_fd, std::string state_directory_path,
                         mapp::proxy::Listener* listener, int prior_schema,
                         std::function<bool(std::string_view)> close_remote_client,
                         std::function<RemoteIngressStatus()> remote_status)
    : impl_(std::make_unique<Impl>(runtime_directory_fd, std::move(runtime_directory_path),
                                   admin_group, std::move(admin_group_name), state_directory_fd,
                                   std::move(state_directory_path), listener, prior_schema,
                                   std::move(close_remote_client), std::move(remote_status))) {}

AdminServer::~AdminServer() noexcept {
    (void)stop();
}

AdminStartError AdminServer::start() noexcept {
    return impl_->start();
}

bool AdminServer::state_ready() const noexcept {
    return impl_->acl && impl_->acl->ready() && impl_->client_auth &&
           impl_->client_auth->ready();
}

std::shared_ptr<ClientAuthRegistry> AdminServer::client_auth_registry() const noexcept {
    return impl_->client_auth;
}

std::shared_ptr<mapp::LiveHistory> AdminServer::capture_for_project(
    std::string_view project_id, std::uint64_t generation) {
    return impl_->capture_for_project(project_id, generation);
}

bool AdminServer::stop() noexcept {
    return impl_->stop();
}

void AdminServer::stop_ingress() noexcept {
    impl_->stop_ingress();
}

bool AdminServer::running() const noexcept {
    return impl_->running.load();
}

} // namespace mapp::service
