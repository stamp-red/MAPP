#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "admin.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <grp.h>
#include <iostream>
#include <limits>
#include <mutex>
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
constexpr std::size_t max_clients = 16;
constexpr std::size_t max_receipts = 256;
constexpr std::size_t max_events = 32;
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

    struct Event {
        std::uint64_t cursor = 0;
        std::uint64_t start_denials = 0;
        std::uint64_t stop_denials = 0;
    };

    Impl(int directory, std::string path, gid_t group, std::string group_name)
        : runtime_directory(directory), runtime_path(std::move(path)), admin_group(group),
          admin_group_name(std::move(group_name)) {}

    int runtime_directory;
    std::string runtime_path;
    gid_t admin_group;
    std::string admin_group_name;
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
    std::deque<Event> events;
    std::uint64_t cursor = 0;
    std::uint64_t start_denials = 0;
    std::uint64_t stop_denials = 0;
    std::string epoch;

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

    void cleanup_descriptors() noexcept {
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
            int wake[2]{-1, -1};
            if (::pipe2(wake, O_CLOEXEC | O_NONBLOCK) != 0) {
                cleanup_descriptors();
                return AdminStartError::worker_failed;
            }
            wake_read = wake[0];
            wake_write = wake[1];
            epoch = std::move(new_epoch);
            receipts.clear();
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

    void stop() noexcept {
        std::lock_guard guard(lifecycle);
        stopping.store(true);
        if (wake_write >= 0) {
            const char signal = 'x';
            (void)::write(wake_write, &signal, 1);
        }
        if (worker.joinable())
            worker.join();
        running.store(false);
        cleanup_descriptors();
    }

    bool send_packet(Client& client, const std::string& body) {
        if (client.closing || body.size() > max_packet) {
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

    std::string event_packet(const Event& event) const {
        return packet("EVENT", "-", "STATUS", event.cursor, oldest_cursor(), event.start_denials,
                      event.stop_denials, clients.size(), epoch);
    }

    void deliver_pending() {
        const auto now = std::chrono::steady_clock::now();
        for (auto& client : clients) {
            if (client.closing || !client.pending)
                continue;
            if (!member_of_group(client.peer_uid, admin_group, admin_group_name)) {
                client.closing = true;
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
        Request request;
        const auto parsed = parse_request(
            std::string_view(data.data(), static_cast<std::size_t>(received)), request);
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
        // MAP-207/209/210 have not yet supplied project ACL, authenticated
        // clients and destination policy. No command reaches Listener::start.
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
    }
    return "E_ADMIN_INTERNAL";
}

AdminServer::AdminServer(int runtime_directory_fd, std::string runtime_directory_path,
                         gid_t admin_group, std::string admin_group_name)
    : impl_(std::make_unique<Impl>(runtime_directory_fd, std::move(runtime_directory_path),
                                   admin_group, std::move(admin_group_name))) {}

AdminServer::~AdminServer() noexcept {
    stop();
}

AdminStartError AdminServer::start() noexcept {
    return impl_->start();
}

void AdminServer::stop() noexcept {
    impl_->stop();
}

bool AdminServer::running() const noexcept {
    return impl_->running.load();
}

} // namespace mapp::service
