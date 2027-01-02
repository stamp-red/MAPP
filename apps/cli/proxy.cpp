#include "proxy.hpp"
#include "desktop_text.hpp"

#include "json.hpp"
#include "mapp/live_history.hpp"
#include "mapp/project.hpp"
#include "mapp/proxy/access.hpp"
#include "mapp/proxy/ca.hpp"
#include "mapp/proxy/credential_store.hpp"
#include "mapp/proxy/listener.hpp"
#include "mapp/proxy/replay.hpp"
#include "mapp/proxy/rewrite.hpp"
#include "mapp/proxy/upstream.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <openssl/evp.h>
#include <openssl/rand.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace mapp::cli {
namespace {
namespace fs = std::filesystem;
using proxy::ListenerState;

constexpr std::string_view proxy_usage =
    "Usage: mapp proxy serve --project FILE --bearer-file FILE --http-origin PORT "
    "[--https-origin PORT --origin-ca FILE --ca-store DIR --public-ca FILE] "
    "[--scope-file FILE] [--upstream-file FILE] [--expected-project-id ID] "
    "[--intercept-queue-limit N] [--intercept-timeout-ms N] "
    "[--ws-retain-payload yes]\n"
    "       mapp proxy reopen --project FILE --revision NUMBER\n"
    "       mapp proxy ws-reopen --project FILE\n"
    "       mapp proxy credential put-upstream --project FILE --ref ID --source-file FILE\n"
    "       mapp proxy credential put-identity --project FILE --ref ID "
    "--certificate-file FILE --key-file FILE\n"
    "       mapp proxy credential erase-upstream|erase-identity --project FILE --ref ID\n"
    "Commands while serving: STATUS, SCOPE, HISTORY, WS HISTORY, FILTER TEXT, CLEAR, "
    "INTERCEPT ON|OFF|LIST|VIEW ID REV|PREPARE ID REV|EDIT ID REV ...|"
    "FORWARD ID|DROP ID|FORWARD ALL|DROP ALL, "
    "STOP, START, FREEZE, QUIT\n"
    "Local loopback demo: keep project and CA state private; history includes route metadata.\n";

struct ServeOptions {
    fs::path project;
    std::string expected_project_id;
    fs::path bearer_file;
    std::uint16_t http_port = 0;
    std::uint16_t https_port = 0;
    fs::path origin_ca;
    fs::path ca_store;
    fs::path public_ca;
    fs::path scope_file;
    fs::path upstream_file;
    std::size_t intercept_queue_limit = 16;
    std::chrono::milliseconds intercept_timeout{30000};
    bool ws_retain_payload = false;
};

#ifdef _WIN32
std::vector<unsigned char> current_user_token() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        throw std::runtime_error("Could not inspect proxy file security");
    DWORD length = 0;
    (void)GetTokenInformation(token, TokenUser, nullptr, 0, &length);
    std::vector<unsigned char> bytes(length);
    const bool loaded = length >= sizeof(TOKEN_USER) &&
        GetTokenInformation(token, TokenUser, bytes.data(), length, &length) != 0;
    CloseHandle(token);
    if (!loaded)
        throw std::runtime_error("Could not inspect proxy file security");
    return bytes;
}

bool private_current_user_descriptor(PSECURITY_DESCRIPTOR raw, PSID owner, PACL dacl) {
    const auto token_bytes = current_user_token();
    const auto* user = reinterpret_cast<const TOKEN_USER*>(token_bytes.data());
    if (!owner || !EqualSid(owner, user->User.Sid) || !dacl || dacl->AceCount == 0)
        return false;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(raw, &control, &revision) ||
        (control & SE_DACL_PROTECTED) == 0)
        return false;
    bool user_can_read = false;
    for (DWORD index = 0; index < dacl->AceCount; ++index) {
        void* entry = nullptr;
        if (!GetAce(dacl, index, &entry))
            return false;
        const auto* header = static_cast<const ACE_HEADER*>(entry);
        if (header->AceType == ACCESS_DENIED_ACE_TYPE)
            continue;
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE)
            return false;
        const auto* allowed = static_cast<const ACCESS_ALLOWED_ACE*>(entry);
        auto* sid = static_cast<PSID>(const_cast<DWORD*>(&allowed->SidStart));
        if (!EqualSid(user->User.Sid, sid))
            return false;
        user_can_read |= (allowed->Mask & (FILE_READ_DATA | GENERIC_READ | GENERIC_ALL)) != 0;
    }
    return user_can_read;
}

bool private_current_user_acl(const fs::path& path) {
    PSID owner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR raw = nullptr;
    auto native_path = path.wstring();
    if (GetNamedSecurityInfoW(native_path.data(), SE_FILE_OBJECT,
                              OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                              &owner, nullptr, &dacl, nullptr, &raw) != ERROR_SUCCESS)
        return false;
    std::unique_ptr<void, decltype(&LocalFree)> descriptor(raw, LocalFree);
    return private_current_user_descriptor(raw, owner, dacl);
}

bool private_current_user_acl(HANDLE handle) {
    PSID owner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR raw = nullptr;
    if (GetSecurityInfo(handle, SE_FILE_OBJECT,
                        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                        &owner, nullptr, &dacl, nullptr, &raw) != ERROR_SUCCESS)
        return false;
    std::unique_ptr<void, decltype(&LocalFree)> descriptor(raw, LocalFree);
    return private_current_user_descriptor(raw, owner, dacl);
}

void restrict_current_user_acl(const fs::path& path) {
    const auto token_bytes = current_user_token();
    const auto* user = reinterpret_cast<const TOKEN_USER*>(token_bytes.data());
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = GENERIC_ALL;
    entry.grfAccessMode = SET_ACCESS;
    entry.grfInheritance = NO_INHERITANCE;
    entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    entry.Trustee.TrusteeType = TRUSTEE_IS_USER;
    entry.Trustee.ptstrName = reinterpret_cast<LPWSTR>(user->User.Sid);
    PACL acl = nullptr;
    if (SetEntriesInAclW(1, &entry, nullptr, &acl) != ERROR_SUCCESS || !acl)
        throw std::runtime_error("Could not secure proxy lock file");
    auto native_path = path.wstring();
    const auto result = SetNamedSecurityInfoW(
        native_path.data(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION |
            PROTECTED_DACL_SECURITY_INFORMATION,
        user->User.Sid, nullptr, acl, nullptr);
    LocalFree(acl);
    if (result != ERROR_SUCCESS)
        throw std::runtime_error("Could not secure proxy lock file");
}
#endif

class CaptureLease {
  public:
    explicit CaptureLease(const fs::path& project) {
        auto path = project;
        path += ".proxy.lock";
#ifdef _WIN32
        handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                              nullptr);
        if (handle_ == INVALID_HANDLE_VALUE)
            throw std::runtime_error("Project proxy is already in use");
        const bool existed = GetLastError() == ERROR_ALREADY_EXISTS;
        const auto attributes = GetFileAttributesW(path.c_str());
        BY_HANDLE_FILE_INFORMATION information{};
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
            !GetFileInformationByHandle(handle_, &information) ||
            information.nNumberOfLinks != 1) {
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
            throw std::runtime_error("Unsafe proxy lock path");
        }
        try {
            OVERLAPPED lock_region{};
            if (!LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                            0, 1, 0, &lock_region))
                throw std::runtime_error("Project proxy is already in use");
            if (existed && !private_current_user_acl(path))
                throw std::runtime_error("Unsafe proxy lock ACL");
            if (!existed)
                restrict_current_user_acl(path);
            if (!private_current_user_acl(path))
                throw std::runtime_error("Unsafe proxy lock ACL");
        } catch (...) {
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
            throw;
        }
#else
        descriptor_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (descriptor_ < 0)
            throw std::runtime_error("Could not open private proxy lock file");
        struct stat information{};
        if (::fstat(descriptor_, &information) != 0 || !S_ISREG(information.st_mode) ||
            information.st_uid != ::geteuid() || (information.st_mode & 0077) != 0 ||
            information.st_nlink != 1 || ::flock(descriptor_, LOCK_EX | LOCK_NB) != 0) {
            ::close(descriptor_);
            descriptor_ = -1;
            throw std::runtime_error("Project proxy is already in use or lock is insecure");
        }
#endif
    }

    ~CaptureLease() {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE)
            CloseHandle(handle_);
#else
        if (descriptor_ >= 0)
            ::close(descriptor_);
#endif
    }
    CaptureLease(const CaptureLease&) = delete;
    CaptureLease& operator=(const CaptureLease&) = delete;

  private:
#ifdef _WIN32
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    int descriptor_ = -1;
#endif
};

std::optional<std::uint16_t> parse_port(std::string_view value) {
    unsigned parsed = 0;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size() ||
        parsed == 0 || parsed > 65535)
        return std::nullopt;
    return static_cast<std::uint16_t>(parsed);
}

std::optional<std::int64_t> parse_revision(std::string_view value) {
    std::int64_t parsed = 0;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size() || parsed <= 0)
        return std::nullopt;
    return parsed;
}

bool parse_serve(int argc, char** argv, ServeOptions& options) {
    if (argc < 9 || argc % 2 == 0)
        return false;
    bool project = false, bearer = false, http = false;
    bool https = false, origin_ca = false, ca_store = false, public_ca = false, scope_file = false;
    bool upstream_file = false, expected_project_id = false;
    bool intercept_queue_limit = false, intercept_timeout = false;
    bool ws_retain_payload = false;
    for (int index = 3; index + 1 < argc; index += 2) {
        const std::string_view name(argv[index]);
        const std::string_view value(argv[index + 1]);
        if (value.empty() || value.starts_with("--"))
            return false;
        if (name == "--project" && !project) {
            options.project = std::string(value);
            project = true;
        } else if (name == "--expected-project-id" && !expected_project_id) {
            if (value.size() != 32 || !std::all_of(value.begin(), value.end(), [](char c) {
                    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                }))
                return false;
            options.expected_project_id = value;
            expected_project_id = true;
        } else if (name == "--bearer-file" && !bearer) {
            options.bearer_file = std::string(value);
            bearer = true;
        } else if (name == "--http-origin" && !http) {
            const auto port = parse_port(value);
            if (!port)
                return false;
            options.http_port = *port;
            http = true;
        } else if (name == "--https-origin" && !https) {
            const auto port = parse_port(value);
            if (!port)
                return false;
            options.https_port = *port;
            https = true;
        } else if (name == "--origin-ca" && !origin_ca) {
            options.origin_ca = std::string(value);
            origin_ca = true;
        } else if (name == "--ca-store" && !ca_store) {
            options.ca_store = std::string(value);
            ca_store = true;
        } else if (name == "--public-ca" && !public_ca) {
            options.public_ca = std::string(value);
            public_ca = true;
        } else if (name == "--scope-file" && !scope_file) {
            options.scope_file = std::string(value);
            scope_file = true;
        } else if (name == "--upstream-file" && !upstream_file) {
            options.upstream_file = std::string(value);
            upstream_file = true;
        } else if (name == "--intercept-queue-limit" && !intercept_queue_limit) {
            unsigned int parsed = 0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec != std::errc{} || result.ptr != value.data() + value.size() ||
                parsed < 1 || parsed > 16)
                return false;
            options.intercept_queue_limit = parsed;
            intercept_queue_limit = true;
        } else if (name == "--intercept-timeout-ms" && !intercept_timeout) {
            unsigned int parsed = 0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec != std::errc{} || result.ptr != value.data() + value.size() ||
                parsed < 100 || parsed > 30000)
                return false;
            options.intercept_timeout = std::chrono::milliseconds(parsed);
            intercept_timeout = true;
        } else if (name == "--ws-retain-payload" && !ws_retain_payload && value == "yes") {
            options.ws_retain_payload = true;
            ws_retain_payload = true;
        } else {
            return false;
        }
    }
    return project && bearer && http &&
           (https == origin_ca && https == ca_store && https == public_ca);
}

std::optional<std::string> read_bearer_file(const fs::path& path) {
    std::error_code error;
    if (fs::is_symlink(fs::symlink_status(path, error)) || error ||
        !fs::is_regular_file(path, error) || error)
        return std::nullopt;
#ifdef __linux__
    const auto mode = fs::status(path, error).permissions();
    if (error || (mode & (fs::perms::group_all | fs::perms::others_all)) != fs::perms::none)
        return std::nullopt;
#elif defined(_WIN32)
    if (!private_current_user_acl(path))
        return std::nullopt;
#endif
    const auto size = fs::file_size(path, error);
    if (error || size < 64 || size > 66)
        return std::nullopt;
    std::ifstream source(path, std::ios::binary);
    if (!source)
        return std::nullopt;
    std::string token(std::istreambuf_iterator<char>{source}, std::istreambuf_iterator<char>{});
    if (token.ends_with("\r\n"))
        token.resize(token.size() - 2);
    else if (token.ends_with('\n'))
        token.pop_back();
    if (token.size() != 64 ||
        !std::all_of(token.begin(), token.end(), [](char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
        }))
        return std::nullopt;
    return token;
}

bool safe_public_export_target(const ServeOptions& options) {
    std::error_code error;
    const auto target = fs::absolute(options.public_ca, error);
    if (error)
        return false;
    const auto type = fs::symlink_status(target, error);
    const bool exists = !error && fs::exists(type);
    if (exists) {
        if (!fs::is_regular_file(type) || fs::hard_link_count(target, error) != 1 || error)
            return false;
    } else if (error && error != std::errc::no_such_file_or_directory) {
        return false;
    }
    const auto normalized_target = fs::weakly_canonical(target, error);
    if (error)
        return false;
    auto lock_path = options.project;
    lock_path += ".proxy.lock";
    const std::array<fs::path, 8> protected_files = {
        options.project,
        options.bearer_file,
        options.origin_ca,
        options.ca_store / "ca-state.bin",
        options.ca_store / "ca.lock",
        lock_path,
        options.scope_file,
        options.upstream_file,
    };
    for (const auto& protected_file : protected_files) {
        if (protected_file.empty())
            continue;
        const auto normalized_protected = fs::weakly_canonical(protected_file, error);
        if (error || normalized_target == normalized_protected)
            return false;
        if (exists && fs::exists(protected_file, error) &&
            fs::equivalent(target, protected_file, error))
            return false;
        if (error)
            return false;
    }
    return true;
}

std::optional<fs::path> private_project_path(const fs::path& supplied) {
    std::error_code error;
    const auto type = fs::symlink_status(supplied, error);
    if (!error && fs::exists(type)) {
        if (!fs::is_regular_file(type) || fs::hard_link_count(supplied, error) != 1 || error)
            return std::nullopt;
    } else if (error && error != std::errc::no_such_file_or_directory) {
        return std::nullopt;
    }
    const auto normalized = fs::weakly_canonical(supplied, error);
    if (error)
        return std::nullopt;
    return normalized;
}

std::optional<fs::path> private_existing_project_path(const fs::path& supplied) {
    const auto path = private_project_path(supplied);
    if (!path)
        return std::nullopt;
    std::error_code error;
    if (!fs::is_regular_file(*path, error) || error)
        return std::nullopt;
#ifdef __linux__
    struct stat parent{};
    struct stat file{};
    if (::stat(path->parent_path().c_str(), &parent) != 0 ||
        ::stat(path->c_str(), &file) != 0 || parent.st_uid != ::geteuid() ||
        file.st_uid != ::geteuid() || (parent.st_mode & 0077) != 0 ||
        (file.st_mode & 0077) != 0 || !S_ISDIR(parent.st_mode) ||
        !S_ISREG(file.st_mode) || file.st_nlink != 1)
        return std::nullopt;
#elif defined(_WIN32)
    if (!private_current_user_acl(path->parent_path()) || !private_current_user_acl(*path))
        return std::nullopt;
#endif
    return path;
}

std::optional<std::string> read_private_scope_text(const fs::path& path) {
    std::string content;
    std::array<char, 4096> block{};
#ifdef _WIN32
    const auto native = path.wstring();
    const HANDLE raw = CreateFileW(native.c_str(), GENERIC_READ | READ_CONTROL,
                                   FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (raw == INVALID_HANDLE_VALUE)
        return std::nullopt;
    struct HandleCloser {
        HANDLE value;
        ~HandleCloser() { CloseHandle(value); }
    } handle{raw};
    BY_HANDLE_FILE_INFORMATION information{};
    if (!GetFileInformationByHandle(raw, &information) ||
        (information.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        information.nNumberOfLinks != 1 || information.nFileSizeHigh != 0 ||
        information.nFileSizeLow == 0 || information.nFileSizeLow > 64 * 1024 ||
        !private_current_user_acl(raw))
        return std::nullopt;
    content.reserve(information.nFileSizeLow);
    for (;;) {
        DWORD received = 0;
        if (!ReadFile(raw, block.data(), static_cast<DWORD>(block.size()), &received, nullptr))
            return std::nullopt;
        if (received == 0)
            break;
        if (content.size() + received > 64 * 1024)
            return std::nullopt;
        content.append(block.data(), received);
    }
    if (content.size() != information.nFileSizeLow)
        return std::nullopt;
#else
    const int raw = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (raw < 0)
        return std::nullopt;
    struct DescriptorCloser {
        int value;
        ~DescriptorCloser() { ::close(value); }
    } descriptor{raw};
    struct stat information{};
    if (::fstat(raw, &information) != 0 || !S_ISREG(information.st_mode) ||
        information.st_nlink != 1 || information.st_uid != ::geteuid() ||
        (information.st_mode & 0077) != 0 || information.st_size <= 0 ||
        information.st_size > 64 * 1024)
        return std::nullopt;
    content.reserve(static_cast<std::size_t>(information.st_size));
    for (;;) {
        const auto received = ::read(raw, block.data(), block.size());
        if (received < 0) {
            if (errno == EINTR)
                continue;
            return std::nullopt;
        }
        if (received == 0)
            break;
        if (content.size() + static_cast<std::size_t>(received) > 64 * 1024)
            return std::nullopt;
        content.append(block.data(), static_cast<std::size_t>(received));
    }
    if (content.size() != static_cast<std::size_t>(information.st_size))
        return std::nullopt;
#endif
    return content;
}

void wipe_source(std::string& value) noexcept {
    volatile char* bytes = value.data();
    for (std::size_t index = 0; index < value.size(); ++index)
        bytes[index] = 0;
}

std::optional<proxy::UpstreamCredential> read_upstream_credential_source(const fs::path& path) {
    auto source = read_private_scope_text(path);
    if (!source)
        return std::nullopt;
    const auto line_end = source->find('\n');
    std::optional<proxy::UpstreamCredential> answer;
    if (line_end != std::string::npos) {
        auto user = source->substr(0, line_end);
        auto password = source->substr(line_end + 1);
        // Text editors on Windows commonly write CRLF. Strip only the line
        // terminator; embedded control bytes still fail printable validation.
        if (user.ends_with('\r'))
            user.pop_back();
        if (password.ends_with('\n'))
            password.pop_back();
        if (password.ends_with('\r'))
            password.pop_back();
        const auto printable = [](const std::string& value) {
            return !value.empty() && value.size() <= 255 &&
                   std::all_of(value.begin(), value.end(), [](unsigned char character) {
                       return character >= 0x21 && character <= 0x7e;
                   });
        };
        if (printable(user) && user.find(':') == std::string::npos && printable(password))
            answer.emplace(std::move(user), std::move(password));
        wipe_source(user);
        wipe_source(password);
    }
    wipe_source(*source);
    return answer;
}

std::optional<proxy::OriginClientIdentity> read_client_identity_source(
    const fs::path& certificate, const fs::path& key) {
    auto public_pem = read_private_scope_text(certificate);
    auto private_pem = read_private_scope_text(key);
    if (!public_pem || !private_pem ||
        public_pem->find("-----BEGIN CERTIFICATE-----") == std::string::npos ||
        private_pem->find("-----BEGIN ") == std::string::npos) {
        if (public_pem) wipe_source(*public_pem);
        if (private_pem) wipe_source(*private_pem);
        return std::nullopt;
    }
    proxy::OriginClientIdentity answer(std::move(*public_pem), std::move(*private_pem));
    wipe_source(*public_pem);
    wipe_source(*private_pem);
    return answer;
}

std::optional<proxy::ScopeConfig> read_scope_file(const fs::path& path,
                                                  std::string project_id,
                                                  std::uint64_t generation) {
    const auto content = read_private_scope_text(path);
    if (!content)
        return std::nullopt;
    std::istringstream source(*content);
    proxy::ScopeConfig config;
    config.project_id = std::move(project_id);
    config.generation = generation;
    std::size_t rule_count = 0;
    std::string line;
    while (std::getline(source, line)) {
        if (line.size() > 2048 || line.find('\0') != std::string::npos)
            return std::nullopt;
        std::istringstream fields(line);
        std::string id, kind, phase, action, host, port, path_prefix, method, status, media, extra;
        if (!(fields >> id))
            continue;
        if (id.starts_with('#'))
            continue;
        if (!(fields >> kind >> phase >> action >> host >> port >> path_prefix >> method >>
              status >> media) || (fields >> extra) || ++rule_count > 64)
            return std::nullopt;
        proxy::ScopeRule rule;
        rule.id = std::move(id);
        if (phase == "request")
            rule.phase = proxy::ScopePhase::request;
        else if (phase == "response")
            rule.phase = proxy::ScopePhase::response;
        else
            return std::nullopt;
        if (action == "include")
            rule.action = proxy::ScopeAction::include;
        else if (action == "exclude")
            rule.action = proxy::ScopeAction::exclude;
        else
            return std::nullopt;
        if (host != "*") rule.selector.host = std::move(host);
        if (port != "*") {
            const auto parsed = parse_port(port);
            if (!parsed) return std::nullopt;
            rule.selector.port = *parsed;
        }
        if (path_prefix != "*") rule.selector.path_prefix = std::move(path_prefix);
        if (method != "*") rule.selector.method = std::move(method);
        if (status != "*") {
            const auto parsed = parse_port(status);
            if (!parsed || *parsed < 100 || *parsed > 599) return std::nullopt;
            rule.selector.status = *parsed;
        }
        if (media != "*") rule.selector.media_type = std::move(media);
        if (kind == "route") config.route.rules.push_back(std::move(rule));
        else if (kind == "capture") config.capture.rules.push_back(std::move(rule));
        else if (kind == "intercept") config.intercept.rules.push_back(std::move(rule));
        else return std::nullopt;
    }
    if (!source.eof())
        return std::nullopt;
    const proxy::ScopePolicy policy(config);
    if (!policy.configured())
        return std::nullopt;
    return config;
}

struct ParsedUpstreamFile {
    proxy::UpstreamConfig config;
    std::vector<proxy::HttpHostRule> http_hosts;
};

bool valid_credential_reference(std::string_view value) {
    if (value.empty() || value.size() > 64 ||
        !((value.front() >= 'a' && value.front() <= 'z') ||
          (value.front() >= '0' && value.front() <= '9')))
        return false;
    return std::all_of(value.begin(), value.end(), [](char character) {
        return (character >= 'a' && character <= 'z') ||
               (character >= '0' && character <= '9') || character == '.' ||
               character == '_' || character == '-';
    });
}

std::optional<ParsedUpstreamFile> read_upstream_file(const fs::path& path,
                                                     std::string project_id,
                                                     std::uint64_t generation) {
    const auto content = read_private_scope_text(path);
    if (!content)
        return std::nullopt;
    ParsedUpstreamFile parsed;
    parsed.config.project_id = std::move(project_id);
    parsed.config.generation = generation;
    std::istringstream source(*content);
    std::string line;
    bool timeout_seen = false;
    std::size_t entries = 0;
    while (std::getline(source, line)) {
        if (line.size() > 2048 || line.find('\0') != std::string::npos)
            return std::nullopt;
        std::istringstream fields(line);
        std::string kind;
        if (!(fields >> kind) || kind.starts_with('#'))
            continue;
        std::string extra;
        if (++entries > 128)
            return std::nullopt;
        if (kind == "route") {
            std::string origin_address, origin_port, logical_host, mode;
            std::string proxy_address, proxy_port, credential_id, identity_id;
            if (!(fields >> origin_address >> origin_port >> logical_host >> mode >>
                  proxy_address >> proxy_port >> credential_id >> identity_id) ||
                (fields >> extra))
                return std::nullopt;
            const auto selected_port = parse_port(origin_port);
            if (!selected_port ||
                (origin_address != "127.0.0.1" && origin_address != "::1"))
                return std::nullopt;
            proxy::UpstreamRoute route;
            route.origin = {origin_address, *selected_port};
            if (logical_host != "*")
                route.logical_host = std::move(logical_host);
            if (mode == "direct") {
                if (proxy_address != "*" || proxy_port != "*" || credential_id != "*")
                    return std::nullopt;
            } else {
                if (mode == "http-connect")
                    route.mode = proxy::UpstreamMode::http_connect;
                else if (mode == "socks5")
                    route.mode = proxy::UpstreamMode::socks5;
                else
                    return std::nullopt;
                const auto selected_proxy_port = parse_port(proxy_port);
                if (!selected_proxy_port ||
                    (proxy_address != "127.0.0.1" && proxy_address != "::1"))
                    return std::nullopt;
                route.proxy = {std::move(proxy_address), *selected_proxy_port};
                if (credential_id != "*") {
                    if (!valid_credential_reference(credential_id))
                        return std::nullopt;
                    route.credential_id = std::move(credential_id);
                }
            }
            if (identity_id != "*") {
                if (!valid_credential_reference(identity_id))
                    return std::nullopt;
                route.client_identity_id = std::move(identity_id);
            }
            parsed.config.routes.push_back(std::move(route));
            if (parsed.config.routes.size() > 64)
                return std::nullopt;
        } else if (kind == "http-host") {
            std::string host, port, pin;
            if (!(fields >> host >> port >> pin) || (fields >> extra))
                return std::nullopt;
            const auto selected_port = parse_port(port);
            if (!selected_port || (pin != "127.0.0.1" && pin != "::1"))
                return std::nullopt;
            parsed.http_hosts.push_back({std::move(host), *selected_port,
                                         {std::move(pin), *selected_port}});
            if (parsed.http_hosts.size() > 64)
                return std::nullopt;
        } else if (kind == "timeout") {
            std::string connect_ms, handshake_ms;
            if (timeout_seen || !(fields >> connect_ms >> handshake_ms) || (fields >> extra))
                return std::nullopt;
            const auto connect = parse_port(connect_ms);
            const auto handshake = parse_port(handshake_ms);
            if (!connect || !handshake || *connect < 100 || *connect > 30000 ||
                *handshake < 100 || *handshake > 30000)
                return std::nullopt;
            parsed.config.connect_timeout = std::chrono::milliseconds(*connect);
            parsed.config.handshake_timeout = std::chrono::milliseconds(*handshake);
            timeout_seen = true;
        } else {
            return std::nullopt;
        }
    }
    if (!source.eof() || entries == 0)
        return std::nullopt;
    return parsed;
}

std::string_view scope_source_name(proxy::ScopeDecisionSource source) {
    using proxy::ScopeDecisionSource;
    switch (source) {
    case ScopeDecisionSource::invalid_policy: return "invalid_policy";
    case ScopeDecisionSource::wrong_session: return "wrong_session";
    case ScopeDecisionSource::exclude_rule: return "exclude_rule";
    case ScopeDecisionSource::unavailable_exclusion: return "unavailable_exclusion";
    case ScopeDecisionSource::include_rule: return "include_rule";
    case ScopeDecisionSource::include_no_match: return "include_no_match";
    case ScopeDecisionSource::default_action: return "default_action";
    case ScopeDecisionSource::deferred_inner: return "deferred_inner";
    }
    return "invalid_policy";
}

void write_scope_decision(const proxy::ScopeDecision& decision) {
    std::cout << "{\"include\":" << (decision.include ? "true" : "false")
              << ",\"source\":";
    quote(std::cout, scope_source_name(decision.source));
    std::cout << ",\"rule_id\":";
    quote(std::cout, decision.rule_id);
    std::cout << ",\"unavailable_fields\":" << decision.unavailable_fields
              << ",\"pending_response_rules\":"
              << (decision.pending_response_rules ? "true" : "false")
              << ",\"pending_inner_rules\":"
              << (decision.pending_inner_rules ? "true" : "false") << '}';
}

bool ascii_ci_equal(std::string_view left, std::string_view right) {
    return left.size() == right.size() &&
           std::equal(left.begin(), left.end(), right.begin(), [](unsigned char a, unsigned char b) {
               return std::tolower(a) == std::tolower(b);
           });
}

bool write_scope_preview(std::string_view command, const proxy::ScopeConfig& config,
                         const ServeOptions& options) {
    if (command.size() > 2048)
        return false;
    std::istringstream fields(std::string{command});
    std::string keyword, phase, method, host, port, path, status, media, extra;
    if (!(fields >> keyword >> phase >> method >> host >> port >> path >> status >> media) ||
        (fields >> extra) || keyword != "SCOPE")
        return false;
    proxy::ScopePhase selected_phase;
    if (phase == "request") selected_phase = proxy::ScopePhase::request;
    else if (phase == "response") selected_phase = proxy::ScopePhase::response;
    else return false;
    const auto selected_port = parse_port(port);
    if (!selected_port)
        return false;
    std::optional<std::uint16_t> selected_status;
    if (status != "*") {
        selected_status = parse_port(status);
        if (!selected_status || *selected_status < 100 || *selected_status > 599)
            return false;
    }
    const proxy::ScopeInput input{host, *selected_port,
        path == "*" ? std::nullopt : std::optional<std::string_view>{path},
        method == "*" ? std::nullopt : std::optional<std::string_view>{method},
        selected_status,
        media == "*" ? std::nullopt : std::optional<std::string_view>{media}};
    const proxy::ScopePolicy policy(config);
    auto decision = policy.preview(selected_phase, config.project_id,
                                   config.generation, input);
    if (selected_phase == proxy::ScopePhase::request && method == "CONNECT" && path == "*" &&
        options.https_port == *selected_port && ascii_ci_equal(host, "localhost")) {
        decision.route = policy.evaluate_connect_outer(
            config.project_id, config.generation, host, *selected_port, true);
    }
    std::cout << "{\"event\":\"scope\",\"route\":";
    if (selected_phase == proxy::ScopePhase::request)
        write_scope_decision(decision.route);
    else
        std::cout << "null";
    std::cout << ",\"capture\":";
    write_scope_decision(decision.capture);
    std::cout << ",\"intercept\":";
    write_scope_decision(decision.intercept);
    std::cout << "}\n" << std::flush;
    return true;
}

std::string_view state_name(ListenerState state) {
    switch (state) {
    case ListenerState::stopped: return "stopped";
    case ListenerState::running: return "running";
    case ListenerState::draining: return "draining";
    case ListenerState::faulted: return "faulted";
    }
    return "unknown";
}

std::string_view tls_diagnostic_name(proxy::TlsDiagnostic diagnostic) {
    using proxy::TlsDiagnostic;
    switch (diagnostic) {
    case TlsDiagnostic::none: return "none";
    case TlsDiagnostic::origin_untrusted: return "origin_untrusted";
    case TlsDiagnostic::origin_expired: return "origin_expired";
    case TlsDiagnostic::origin_name_mismatch: return "origin_name_mismatch";
    case TlsDiagnostic::origin_handshake_failed: return "origin_handshake_failed";
    case TlsDiagnostic::client_handshake_failed: return "client_handshake_failed";
    case TlsDiagnostic::local_certificate_unavailable: return "local_certificate_unavailable";
    }
    return "unknown";
}

std::string_view upstream_error_name(proxy::UpstreamError error) {
    using proxy::UpstreamError;
    switch (error) {
    case UpstreamError::none: return "none";
    case UpstreamError::connect_failed: return "connect_failed";
    case UpstreamError::handshake_failed: return "handshake_failed";
    case UpstreamError::authentication_failed: return "authentication_failed";
    case UpstreamError::credential_unavailable: return "credential_unavailable";
    case UpstreamError::identity_unavailable: return "identity_unavailable";
    case UpstreamError::identity_invalid: return "identity_invalid";
    case UpstreamError::timeout: return "timeout";
    case UpstreamError::loop_detected: return "loop_detected";
    }
    return "unknown";
}

std::string_view outcome_name(LiveOutcome outcome) {
    switch (outcome) {
    case LiveOutcome::in_flight: return "in_flight";
    case LiveOutcome::complete: return "complete";
    case LiveOutcome::dropped: return "dropped";
    case LiveOutcome::cancelled: return "cancelled";
    case LiveOutcome::incomplete: return "incomplete";
    case LiveOutcome::failed: return "failed";
    }
    return "unknown";
}

std::string_view availability_name(LiveBodyAvailability availability) {
    switch (availability) {
    case LiveBodyAvailability::none: return "none";
    case LiveBodyAvailability::omitted_by_policy: return "omitted_by_policy";
    case LiveBodyAvailability::truncated_by_limit: return "truncated_by_limit";
    case LiveBodyAvailability::unavailable_passthrough: return "unavailable_passthrough";
    case LiveBodyAvailability::incomplete_transfer: return "incomplete_transfer";
    }
    return "unknown";
}

void write_body(const LiveBody& body) {
    std::cout << "{\"availability\":";
    quote(std::cout, availability_name(body.availability));
    std::cout << ",\"observed_bytes\":" << body.observed_bytes
              << ",\"retained_bytes\":" << body.retained_bytes
              << ",\"known_total\":";
    if (body.known_total)
        std::cout << *body.known_total;
    else
        std::cout << "null";
    std::cout << ",\"omitted_ranges\":[";
    const char* separator = "";
    for (const auto& range : body.omitted_ranges) {
        std::cout << separator << "{\"offset\":" << range.offset
                  << ",\"length\":" << range.length << '}';
        separator = ",";
    }
    std::cout << "]}";
}

void write_headers(const std::vector<LiveHeader>& headers) {
    std::cout << '[';
    const char* separator = "";
    for (const auto& header : headers) {
        std::string name;
        name.reserve(header.name.size());
        for (unsigned char character : header.name)
            name.push_back(static_cast<char>(std::tolower(character)));
        // Defense in depth for a capture writer that accidentally hands us a
        // proxy credential; preserve other duplicate field order.
        if (name == "proxy-authorization")
            continue;
        const bool sensitive = name == "authorization" || name == "cookie" ||
                               name == "set-cookie";
        std::cout << separator << "{\"name\":";
        quote(std::cout, header.name);
        std::cout << ",\"value\":";
        quote(std::cout, sensitive ? std::string_view("[redacted]")
                                   : std::string_view(header.value));
        std::cout << '}';
        separator = ",";
    }
    std::cout << ']';
}

void write_request(const std::optional<LiveRequest>& request) {
    if (!request) {
        std::cout << "null";
        return;
    }
    std::cout << "{\"method\":";
    quote(std::cout, request->method);
    std::cout << ",\"target\":";
    quote(std::cout, request->target);
    std::cout << ",\"headers\":";
    write_headers(request->headers);
    std::cout << ",\"body\":";
    write_body(request->body);
    std::cout << '}';
}

void write_response(const std::optional<LiveResponse>& response) {
    if (!response) {
        std::cout << "null";
        return;
    }
    std::cout << "{\"status\":" << response->status << ",\"headers\":";
    write_headers(response->headers);
    std::cout << ",\"body\":";
    write_body(response->body);
    std::cout << '}';
}

void write_exchange(const LiveExchange& row) {
    std::cout << "{\"id\":" << row.id << ",\"generation\":" << row.start.generation
              << ",\"connection_id\":" << row.start.connection_id << ",\"scheme\":";
    quote(std::cout, row.start.scheme == LiveScheme::https ? "https" : "http");
    std::cout << ",\"protocol\":";
    quote(std::cout, row.start.protocol);
    std::cout << ",\"client_stream_id\":" << row.start.client_stream_id
              << ",\"origin_protocol\":";
    quote(std::cout, live_hop_protocol_name(row.start.origin_protocol));
    std::cout << ",\"origin_stream_id\":" << row.start.origin_stream_id
              << ",\"normalization\":";
    quote(std::cout, live_normalization_name(row.start.normalization));
    std::cout << ",\"destination\":";
    quote(std::cout, row.start.destination);
    std::cout << ",\"source\":";
    quote(std::cout, row.start.source_label);
    std::cout << ",\"replay_of\":" << row.start.replay_of;
    std::cout << ",\"started_ms\":" << row.start.started_at.time_since_epoch().count()
              << ",\"original_request\":";
    write_request(row.start.original_request);
    std::cout << ",\"transmitted_request\":";
    write_request(row.transmitted_request);
    std::cout << ",\"received_response\":";
    write_response(row.received_response);
    std::cout << ",\"delivered_response\":";
    write_response(row.delivered_response);
    std::cout << ",\"response_capture_excluded\":"
              << (row.response_capture_excluded ? "true" : "false");
    std::cout << ",\"outcome\":";
    quote(std::cout, outcome_name(row.outcome));
    std::cout << ",\"duration_ms\":";
    if (row.duration_ms)
        std::cout << *row.duration_ms;
    else
        std::cout << "null";
    std::cout << '}';
}

void write_snapshot(const LiveSnapshot& all, const LiveSnapshot& selected,
                    std::string_view event) {
    std::cout << "{\"event\":";
    quote(std::cout, event);
    std::cout << ",\"admitted\":" << all.rows.size() + all.evicted
              << ",\"evicted\":" << all.evicted
              << ",\"retained\":" << all.rows.size()
              << ",\"hidden\":" << all.rows.size() - selected.rows.size()
              << ",\"visible\":" << selected.rows.size() << ",\"rows\":[";
    const char* separator = "";
    for (const auto& row : selected.rows) {
        std::cout << separator;
        write_exchange(row);
        separator = ",";
    }
    std::cout << "]}\n" << std::flush;
}

// The desktop polls a bounded, redacted presentation of recent history. The
// complete capture and the ordinary HISTORY command remain unchanged. Limit
// row count and every user-controlled string before JSON escaping so display
// pressure cannot terminate an otherwise healthy forwarding session.
void write_desktop_headers(const std::vector<LiveHeader>& headers, bool& limited) {
    std::cout << '[';
    const char* separator = "";
    std::size_t visible = 0;
    for (const auto& header : headers) {
        std::string lower;
        for (unsigned char character : header.name)
            lower.push_back(static_cast<char>(std::tolower(character)));
        if (lower == "proxy-authorization")
            continue;
        if (++visible > 12) {
            limited = true;
            break;
        }
        const bool sensitive = lower == "authorization" || lower == "cookie" ||
                               lower == "set-cookie";
        std::cout << separator << "{\"name\":";
        quote(std::cout, desktop_text(header.name, 128, limited));
        std::cout << ",\"value\":";
        quote(std::cout, sensitive ? std::string("[redacted]")
                                   : desktop_text(header.value, 128, limited));
        std::cout << '}';
        separator = ",";
    }
    std::cout << ']';
}

void write_desktop_body(const LiveBody& body) {
    std::cout << "{\"availability\":";
    quote(std::cout, availability_name(body.availability));
    std::cout << ",\"observed_bytes\":" << body.observed_bytes
              << ",\"retained_bytes\":" << body.retained_bytes
              << ",\"known_total\":";
    if (body.known_total)
        std::cout << *body.known_total;
    else
        std::cout << "null";
    std::cout << '}';
}

void write_desktop_request(const std::optional<LiveRequest>& request, bool& limited) {
    if (!request) {
        std::cout << "null";
        return;
    }
    std::cout << "{\"method\":";
    quote(std::cout, desktop_text(request->method, 32, limited));
    std::cout << ",\"target\":";
    quote(std::cout, desktop_text(request->target, 512, limited));
    std::cout << ",\"headers\":";
    write_desktop_headers(request->headers, limited);
    std::cout << ",\"body\":";
    write_desktop_body(request->body);
    std::cout << '}';
}

void write_desktop_response(const std::optional<LiveResponse>& response, bool& limited) {
    if (!response) {
        std::cout << "null";
        return;
    }
    std::cout << "{\"status\":" << response->status << ",\"headers\":";
    write_desktop_headers(response->headers, limited);
    std::cout << ",\"body\":";
    write_desktop_body(response->body);
    std::cout << '}';
}

void write_desktop_snapshot(const LiveSnapshot& all) {
    constexpr std::size_t max_rows = 16;
    const auto first = all.rows.size() > max_rows ? all.rows.size() - max_rows : 0;
    bool limited = first != 0;
    std::cout << "{\"event\":\"history\",\"admitted\":" << all.rows.size() + all.evicted
              << ",\"evicted\":" << all.evicted
              << ",\"retained\":" << all.rows.size()
              << ",\"hidden\":" << first
              << ",\"visible\":" << all.rows.size() - first
              << ",\"rows\":[";
    const char* separator = "";
    for (auto index = first; index < all.rows.size(); ++index) {
        const auto& row = all.rows[index];
        std::cout << separator << "{\"id\":" << row.id
                  << ",\"connection_id\":" << row.start.connection_id
                  << ",\"replay_of\":" << row.start.replay_of
                  << ",\"scheme\":";
        quote(std::cout, row.start.scheme == LiveScheme::https ? "https" : "http");
        std::cout << ",\"protocol\":";
        quote(std::cout, desktop_text(row.start.protocol, 32, limited));
        std::cout << ",\"client_stream_id\":" << row.start.client_stream_id
                  << ",\"origin_protocol\":";
        quote(std::cout, live_hop_protocol_name(row.start.origin_protocol));
        std::cout << ",\"origin_stream_id\":" << row.start.origin_stream_id
                  << ",\"normalization\":";
        quote(std::cout, live_normalization_name(row.start.normalization));
        std::cout << ",\"destination\":";
        quote(std::cout, desktop_text(row.start.destination, 128, limited));
        std::cout << ",\"started_ms\":"
                  << std::chrono::duration_cast<std::chrono::milliseconds>(
                         row.start.started_at.time_since_epoch()).count()
                  << ",\"duration_ms\":";
        if (row.duration_ms)
            std::cout << *row.duration_ms;
        else
            std::cout << "null";
        std::cout << ",\"original_request\":";
        write_desktop_request(row.start.original_request, limited);
        std::cout << ",\"transmitted_request\":";
        write_desktop_request(row.transmitted_request, limited);
        std::cout << ",\"received_response\":";
        write_desktop_response(row.received_response, limited);
        std::cout << ",\"delivered_response\":";
        write_desktop_response(row.delivered_response, limited);
        std::cout << ",\"outcome\":";
        quote(std::cout, outcome_name(row.outcome));
        std::cout << '}';
        separator = ",";
    }
    std::cout << "],\"display_limited\":" << (limited ? "true" : "false")
              << "}\n" << std::flush;
}

void write_status(const proxy::ListenerStatus& status, const ServeOptions& options,
                  std::string_view project_id, std::string_view event, const proxy::LocalCa* ca) {
    std::cout << "{\"event\":";
    quote(std::cout, event);
    std::cout << ",\"state\":";
    quote(std::cout, state_name(status.state));
    std::cout << ",\"project_id\":";
    quote(std::cout, project_id);
    std::cout << ",\"port\":" << status.port
              << ",\"active\":" << status.active_connections
              << ",\"connection_limit\":" << status.connection_limit
              << ",\"idle_timeout_ms\":" << status.idle_timeout.count()
              << ",\"generation\":" << status.generation << ",\"bind\":";
    quote(std::cout, status.bind_address);
    std::cout << ",\"http_origin\":";
    quote(std::cout, "127.0.0.1:" + std::to_string(options.http_port));
    std::cout << ",\"https_inspection_origin\":";
    if (options.https_port)
        quote(std::cout, "127.0.0.1:" + std::to_string(options.https_port));
    else
        std::cout << "null";
    std::cout << ",\"inspection_ca_sha256\":";
    if (ca)
        quote(std::cout, ca->public_fingerprint_sha256());
    else
        std::cout << "null";
    std::cout << ",\"tls_inspection_enabled\":"
              << (status.tls_inspection_enabled ? "true" : "false")
              << ",\"active_inspections\":" << status.active_inspections
              << ",\"origin_tls_verification_failures\":"
              << status.origin_tls_verification_failures
              << ",\"origin_tls_handshake_failures\":"
              << status.origin_tls_handshake_failures
              << ",\"client_tls_handshake_failures\":"
              << status.client_tls_handshake_failures
              << ",\"last_tls_diagnostic\":";
    quote(std::cout, tls_diagnostic_name(status.last_tls_diagnostic));
    std::cout
              << ",\"upstream_configured\":"
              << (!options.upstream_file.empty() ? "true" : "false")
              << ",\"last_upstream_error\":";
    quote(std::cout, upstream_error_name(status.last_upstream_error));
    std::cout
              << ",\"capture_enabled\":" << (status.capture_enabled ? "true" : "false")
              << ",\"scope_enabled\":" << (status.scope_enabled ? "true" : "false")
              << ",\"interception_enabled\":"
              << (status.interception_enabled ? "true" : "false")
              << ",\"pending_intercepts\":" << status.pending_intercepts
              << ",\"intercept_queue_limit\":" << status.intercept_queue_limit
              << ",\"intercept_timeout_ms\":" << status.intercept_timeout.count()
              << ",\"route_excluded\":" << status.route_excluded
              << ",\"capture_excluded\":" << status.capture_excluded
              << ",\"response_capture_excluded\":" << status.response_capture_excluded
              << ",\"response_header_writes_started\":" << status.response_header_writes_started
              << ",\"response_header_writes_completed\":" << status.response_header_writes_completed
              << ",\"response_header_writes_failed\":" << status.response_header_writes_failed
              << ",\"opaque_passthrough\":" << status.opaque_passthrough
              << ",\"capture_failures\":" << status.capture_failures
              << ",\"capture_admission_failures\":" << status.capture_admission_failures
              << "}\n" << std::flush;
}

void write_error(std::string_view reason) {
    std::cout << "{\"event\":\"error\",\"reason\":";
    quote(std::cout, reason);
    std::cout << "}\n" << std::flush;
}

std::string base64_encode(std::string_view bytes);

void write_rule_state(const ProxyRuleState& state,
                      const std::vector<proxy::RewriteRule>& rules, bool active) {
    std::cout << "{\"event\":\"rules\",\"revision\":" << state.revision
              << ",\"can_undo\":" << (state.can_undo ? "true" : "false")
              << ",\"can_redo\":" << (state.can_redo ? "true" : "false")
              << ",\"active\":" << (active ? "true" : "false")
              << ",\"encoded_base64\":";
    quote(std::cout, base64_encode(state.encoded));
    std::cout << ",\"rules\":[";
    const char* separator = "";
    for (const auto& rule : rules) {
        std::cout << separator << "{\"id\":";
        quote(std::cout, rule.id);
        std::cout << ",\"enabled\":" << (rule.enabled ? "true" : "false")
                  << ",\"target\":" << static_cast<unsigned>(rule.target)
                  << ",\"header\":";
        quote(std::cout, rule.header);
        std::cout << ",\"find_base64\":";
        quote(std::cout, base64_encode(rule.needle));
        std::cout << ",\"replace_base64\":";
        quote(std::cout, base64_encode(rule.replacement));
        const auto optional_text = [](const std::optional<std::string>& value) {
            if (value) quote(std::cout, *value);
            else std::cout << "null";
        };
        std::cout << ",\"host\":"; optional_text(rule.selector.host);
        std::cout << ",\"port\":";
        if (rule.selector.port) std::cout << *rule.selector.port;
        else std::cout << "null";
        std::cout << ",\"path\":"; optional_text(rule.selector.path_prefix);
        std::cout << ",\"method\":"; optional_text(rule.selector.method);
        std::cout << ",\"status\":";
        if (rule.selector.status) std::cout << *rule.selector.status;
        else std::cout << "null";
        std::cout << ",\"media\":"; optional_text(rule.selector.media_type);
        std::cout << '}';
        separator = ",";
    }
    std::cout << "]}\n" << std::flush;
}

void write_rule_preview(const proxy::RewriteResult& result, std::uint64_t revision) {
    std::cout << "{\"event\":\"rule-preview\",\"revision\":" << revision
              << ",\"replacements\":" << result.replacements
              << ",\"changed_rules\":[";
    const char* separator = "";
    for (const auto& id : result.changed_rules) {
        std::cout << separator;
        quote(std::cout, id);
        separator = ",";
    }
    std::cout << "],\"result_base64\":";
    quote(std::cout, base64_encode(result.value));
    std::cout << "}\n" << std::flush;
}

std::string_view intercept_error_name(proxy::InterceptError error) {
    using proxy::InterceptError;
    switch (error) {
    case InterceptError::none: return "none";
    case InterceptError::not_running: return "intercept-not-running";
    case InterceptError::stale_generation: return "intercept-stale-generation";
    case InterceptError::not_found: return "intercept-not-found";
    case InterceptError::body_preparing: return "intercept-body-preparing";
    case InterceptError::worker_unavailable: return "intercept-worker-unavailable";
    }
    return "intercept-control-failed";
}

void write_intercept_action(std::string_view action, const proxy::InterceptResult& result) {
    if (!result) {
        write_error(intercept_error_name(result.error));
        return;
    }
    std::cout << "{\"event\":\"intercept-action\",\"action\":";
    quote(std::cout, action);
    std::cout << ",\"affected\":" << result.affected << "}\n" << std::flush;
}

void write_intercept_snapshot(const proxy::InterceptSnapshot& snapshot) {
    std::cout << "{\"event\":\"intercept\",\"available\":"
              << (snapshot.available ? "true" : "false")
              << ",\"enabled\":"
              << (snapshot.enabled ? "true" : "false")
              << ",\"queue_limit\":" << snapshot.queue_limit
              << ",\"timeout_ms\":" << snapshot.timeout.count()
              << ",\"queued\":[";
    const char* separator = "";
    for (const auto& item : snapshot.pending) {
        std::cout << separator << "{\"id\":" << item.id
                  << ",\"revision\":" << item.revision
                  << ",\"generation\":" << item.generation
                  << ",\"connection_id\":" << item.connection_id
                  << ",\"client_stream_id\":" << item.client_stream_id
                  << ",\"exchange_id\":";
        if (item.exchange_id)
            std::cout << item.exchange_id;
        else
            std::cout << "null";
        std::cout
                  << ",\"phase\":";
        quote(std::cout, item.phase == proxy::ScopePhase::request ? "request" : "response");
        std::cout << ",\"destination\":";
        quote(std::cout, item.destination);
        std::cout << ",\"target\":";
        quote(std::cout, item.target);
        std::cout << ",\"method\":";
        quote(std::cout, item.method);
        std::cout << ",\"status\":";
        if (item.status)
            std::cout << *item.status;
        else
            std::cout << "null";
        std::cout << ",\"websocket\":" << (item.websocket ? "true" : "false")
                  << ",\"ws_message_id\":";
        if (item.ws_message_id) std::cout << item.ws_message_id;
        else std::cout << "null";
        std::cout << ",\"ws_ordinal\":";
        if (item.websocket) std::cout << item.ws_ordinal;
        else std::cout << "null";
        std::cout << ",\"ws_kind\":";
        if (item.websocket) quote(std::cout, item.ws_text ? "text" : "binary");
        else std::cout << "null";
        std::cout << '}';
        separator = ",";
    }
    std::cout << "]}\n" << std::flush;
}

std::optional<std::uint64_t> intercept_id(std::string_view text) {
    std::uint64_t parsed = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || parsed == 0)
        return std::nullopt;
    return parsed;
}

std::string base64_encode(std::string_view bytes) {
    constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    output.reserve(((bytes.size() + 2) / 3) * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const auto a = static_cast<unsigned char>(bytes[i]);
        const auto b = i + 1 < bytes.size() ? static_cast<unsigned char>(bytes[i + 1]) : 0;
        const auto c = i + 2 < bytes.size() ? static_cast<unsigned char>(bytes[i + 2]) : 0;
        output.push_back(alphabet[a >> 2]);
        output.push_back(alphabet[((a & 3) << 4) | (b >> 4)]);
        output.push_back(i + 1 < bytes.size() ? alphabet[((b & 15) << 2) | (c >> 6)] : '=');
        output.push_back(i + 2 < bytes.size() ? alphabet[c & 63] : '=');
    }
    return output;
}

std::optional<std::string> base64_decode(std::string_view input) {
    if (input == "~")
        return std::string{};
    if (input.empty() || input.size() % 4 || input.size() > 1398104)
        return std::nullopt;
    auto digit = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string output;
    output.reserve(input.size() / 4 * 3);
    for (std::size_t i = 0; i < input.size(); i += 4) {
        const int a = digit(input[i]);
        const int b = digit(input[i + 1]);
        const bool pad2 = input[i + 2] == '=';
        const bool pad3 = input[i + 3] == '=';
        const int c = pad2 ? 0 : digit(input[i + 2]);
        const int d = pad3 ? 0 : digit(input[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0 ||
            (pad2 && !pad3) || ((pad2 || pad3) && i + 4 != input.size()) ||
            (pad2 && (b & 15)) || (pad3 && !pad2 && (c & 3)))
            return std::nullopt;
        output.push_back(static_cast<char>((a << 2) | (b >> 4)));
        if (!pad2)
            output.push_back(static_cast<char>(((b & 15) << 4) | (c >> 2)));
        if (!pad3)
            output.push_back(static_cast<char>(((c & 3) << 6) | d));
        if (output.size() > 1024 * 1024)
            return std::nullopt;
    }
    return output;
}

bool replay_hex(std::string_view value, std::size_t length) {
    return value.size() == length &&
        std::all_of(value.begin(), value.end(), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
}

std::string hex_bytes(const unsigned char* bytes, std::size_t count) {
    constexpr char alphabet[] = "0123456789abcdef";
    std::string result;
    result.reserve(count * 2);
    for (std::size_t index = 0; index < count; ++index) {
        result.push_back(alphabet[bytes[index] >> 4]);
        result.push_back(alphabet[bytes[index] & 15]);
    }
    return result;
}

std::optional<std::string> new_replay_token() {
    std::array<unsigned char, 32> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1)
        return std::nullopt;
    return hex_bytes(bytes.data(), bytes.size());
}

std::optional<std::string> replay_sha256(std::string_view bytes) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int count = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &count,
                   EVP_sha256(), nullptr) != 1 || count != 32)
        return std::nullopt;
    return hex_bytes(digest.data(), count);
}

std::optional<std::vector<LiveHeader>> replay_user_headers(std::string_view lines) {
    if (lines.size() > 16 * 1024) return std::nullopt;
    std::vector<LiveHeader> headers;
    while (!lines.empty()) {
        const auto end = lines.find('\n');
        const auto line = lines.substr(0, end);
        if (line.empty() || line.find('\r') != std::string_view::npos ||
            line.find("[redacted]") != std::string_view::npos)
            return std::nullopt;
        const auto colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0 || colon > 128)
            return std::nullopt;
        std::string name(line.substr(0, colon));
        std::string value(line.substr(colon + 1));
        if (!value.empty() && value.front() == ' ') value.erase(0, 1);
        if (!std::all_of(name.begin(), name.end(), [](unsigned char c) {
                return std::isalnum(c) || c == '-';
            }) || value.size() > 8192 ||
            !std::all_of(value.begin(), value.end(), [](unsigned char c) {
                return c >= 0x20 && c <= 0x7e;
            })) return std::nullopt;
        std::string lower;
        for (unsigned char c : name)
            lower.push_back(static_cast<char>(std::tolower(c)));
        if (lower == "host" || lower == "content-length" ||
            lower == "transfer-encoding" || lower == "connection" ||
            lower == "proxy-authorization" || lower == "proxy-connection" ||
            lower == "proxy-authenticate" || lower == "keep-alive" ||
            lower == "upgrade" || lower == "expect" || lower == "trailer" ||
            lower == "te" || lower == "forwarded" || lower == "via" ||
            lower == "x-real-ip" || lower == "client-ip" ||
            lower.starts_with("x-client-ip") || lower.starts_with("x-forwarded-") ||
            lower == "true-client-ip" || lower == "cf-connecting-ip" ||
            lower.starts_with("sec-websocket-"))
            return std::nullopt;
        headers.push_back({std::move(name), std::move(value)});
        if (headers.size() > 60) return std::nullopt;
        if (end == std::string_view::npos) break;
        lines.remove_prefix(end + 1);
    }
    return headers;
}

void write_replay_event(std::string_view state, std::string_view command_id,
                        std::uint64_t source_id, std::uint64_t linked_id = 0,
                        std::optional<int> original_status = {},
                        std::optional<int> replay_status = {}) {
    std::cout << "{\"event\":\"replay\",\"state\":";
    quote(std::cout, state);
    std::cout << ",\"command_id\":";
    quote(std::cout, command_id);
    std::cout << ",\"source_id\":" << source_id
              << ",\"exchange_id\":" << linked_id << ",\"original_status\":";
    if (original_status) std::cout << *original_status; else std::cout << "null";
    std::cout << ",\"replay_status\":";
    if (replay_status) std::cout << *replay_status; else std::cout << "null";
    std::cout << "}\n" << std::flush;
}

std::optional<proxy::ReplayPermit> make_replay_permit(
    const LiveExchange& source, const ServeOptions& options,
    std::string_view command_id, std::string_view protocol,
    std::string method, std::string target, std::vector<LiveHeader> user_headers,
    std::string_view body, std::string project_id, std::uint64_t generation) {
    if (source.outcome == LiveOutcome::in_flight || source.start.project_id != project_id ||
        source.start.scheme > LiveScheme::https ||
        !replay_hex(command_id, 32) || method.empty() || method.size() > 32 ||
        method == "CONNECT" || method == "TRACE" ||
        !std::all_of(method.begin(), method.end(), [](unsigned char c) {
            return c >= 'A' && c <= 'Z';
        }) || target.empty() || target.size() > 8192 ||
        !std::all_of(target.begin(), target.end(), [](unsigned char c) {
            return c >= 0x21 && c <= 0x7e && c != '\\';
        }) ||
        target.find("[redacted]") != std::string::npos ||
        target.find('#') != std::string::npos || body.size() > 64 * 1024)
        return std::nullopt;
    proxy::ReplayPermit permit;
    permit.project_id = std::move(project_id);
    permit.generation = generation;
    permit.source_exchange_id = source.id;
    permit.command_id = command_id;
    permit.protocol = protocol == "h1" ? "HTTP/1.1" :
                      protocol == "h2" ? "HTTP/2" : "";
    permit.method = std::move(method);
    permit.target = std::move(target);
    permit.body_size = body.size();
    const auto body_hash = replay_sha256(body);
    if (!body_hash || permit.protocol.empty()) return std::nullopt;
    permit.body_sha256 = *body_hash;
    if (source.start.scheme == LiveScheme::http) {
        if (permit.protocol != "HTTP/1.1" || options.http_port == 0 ||
            source.start.destination != "127.0.0.1:" + std::to_string(options.http_port))
            return std::nullopt;
        const auto& original = source.start.original_request.target;
        if (!original.starts_with("http://") || !permit.target.starts_with("http://"))
            return std::nullopt;
        const auto authority_end = original.find_first_of("/?", 7);
        const auto selected_end = permit.target.find_first_of("/?", 7);
        const auto authority = original.substr(7, authority_end == std::string::npos
                                                  ? std::string::npos : authority_end - 7);
        const auto selected = permit.target.substr(7, selected_end == std::string::npos
                                                       ? std::string::npos : selected_end - 7);
        if (authority != selected || authority.empty()) return std::nullopt;
        permit.scheme = "http";
        permit.host = authority;
    } else {
        if (options.https_port == 0 ||
            source.start.destination != "127.0.0.1:" + std::to_string(options.https_port) ||
            permit.target.front() != '/' || permit.target.starts_with("//") ||
            permit.target.find('\\') != std::string::npos ||
            (permit.protocol == "HTTP/2" && !body.empty()))
            return std::nullopt;
        permit.scheme = "https";
        permit.host = "localhost:" + std::to_string(options.https_port);
    }
    if (permit.protocol == "HTTP/1.1")
        permit.headers.push_back({"Host", permit.host});
    for (auto& header : user_headers)
        permit.headers.push_back(std::move(header));
    permit.headers.push_back({"Content-Length", std::to_string(body.size())});
    if (permit.protocol == "HTTP/2")
        permit.headers.push_back({"Host", permit.host});
    return permit;
}

std::string_view ws_availability_name(LiveWsAvailability state) {
    switch (state) {
    case LiveWsAvailability::none: return "none";
    case LiveWsAvailability::retained: return "retained";
    case LiveWsAvailability::omitted_by_policy: return "omitted-by-policy";
    case LiveWsAvailability::truncated_by_limit: return "truncated-by-limit";
    }
    return "none";
}

std::string_view ws_outcome_name(LiveWsOutcome state) {
    switch (state) {
    case LiveWsOutcome::in_flight: return "in-flight";
    case LiveWsOutcome::forwarded: return "forwarded";
    case LiveWsOutcome::dropped: return "dropped";
    case LiveWsOutcome::cancelled: return "cancelled";
    case LiveWsOutcome::incomplete: return "incomplete";
    }
    return "incomplete";
}

void write_ws_snapshot(const LiveWsSnapshot& snapshot, std::string_view event,
                       std::size_t max_rows = 512) {
    const auto start = snapshot.messages.size() > max_rows
        ? snapshot.messages.size() - max_rows : 0;
    std::cout << "{\"event\":";
    quote(std::cout, event);
    std::cout << ",\"evicted\":" << snapshot.evicted
              << ",\"retained\":" << snapshot.messages.size()
              << ",\"visible\":" << snapshot.messages.size() - start
              << ",\"rows\":[";
    const char* separator = "";
    for (std::size_t index = start; index < snapshot.messages.size(); ++index) {
        const auto& row = snapshot.messages[index];
        std::cout << separator << "{\"id\":" << row.id
                  << ",\"connection_id\":" << row.connection_id
                  << ",\"exchange_id\":" << row.exchange_id
                  << ",\"ordinal\":" << row.ordinal
                  << ",\"direction\":";
        quote(std::cout, row.direction == LiveWsDirection::client_to_origin
                             ? "client-to-origin" : "origin-to-client");
        std::cout << ",\"kind\":";
        quote(std::cout, row.text ? "text" : "binary");
        std::cout << ",\"original_size\":" << row.original_size
                  << ",\"transmitted_size\":" << row.transmitted_size
                  << ",\"original_availability\":";
        quote(std::cout, ws_availability_name(row.original_availability));
        std::cout << ",\"transmitted_availability\":";
        quote(std::cout, ws_availability_name(row.transmitted_availability));
        std::cout << ",\"original_base64\":";
        if (row.original_availability == LiveWsAvailability::retained ||
            row.original_availability == LiveWsAvailability::truncated_by_limit)
            quote(std::cout, base64_encode(row.original_content));
        else
            std::cout << "null";
        std::cout << ",\"transmitted_base64\":";
        if (row.transmitted_availability == LiveWsAvailability::retained ||
            row.transmitted_availability == LiveWsAvailability::truncated_by_limit)
            quote(std::cout, base64_encode(row.transmitted_content));
        else
            std::cout << "null";
        std::cout << ",\"outcome\":";
        quote(std::cout, ws_outcome_name(row.outcome));
        std::cout << ",\"started_ms\":" << row.started_at.time_since_epoch().count()
                  << ",\"duration_ms\":";
        if (row.duration_ms) std::cout << *row.duration_ms;
        else std::cout << "null";
        std::cout << '}';
        separator = ",";
    }
    std::cout << "]}\n" << std::flush;
}

std::string_view edit_error_name(proxy::InterceptEditError error) {
    using proxy::InterceptEditError;
    switch (error) {
    case InterceptEditError::none: return "none";
    case InterceptEditError::not_running: return "intercept-not-running";
    case InterceptEditError::stale_generation: return "intercept-stale-generation";
    case InterceptEditError::not_found: return "intercept-not-found";
    case InterceptEditError::stale_revision: return "intercept-stale-revision";
    case InterceptEditError::unavailable: return "intercept-body-unavailable";
    case InterceptEditError::invalid_edit: return "intercept-invalid-edit";
    case InterceptEditError::resource_limit: return "intercept-resource-limit";
    case InterceptEditError::worker_unavailable: return "intercept-worker-unavailable";
    }
    return "intercept-edit-failed";
}

void write_intercept_edit(std::string_view action, const proxy::InterceptEditResult& result) {
    if (!result) {
        write_error(edit_error_name(result.error));
        return;
    }
    std::cout << "{\"event\":\"intercept-edit\",\"action\":";
    quote(std::cout, action);
    std::cout << ",\"revision\":" << result.revision
              << ",\"body_ready\":" << (result.body_ready ? "true" : "false")
              << "}\n" << std::flush;
}

void write_intercept_view(const proxy::InterceptView& view) {
    if (!view) {
        write_error(edit_error_name(view.error));
        return;
    }
    const auto first_difference = [](std::string_view a, std::string_view b) {
        const auto n = (std::min)(a.size(), b.size());
        std::size_t i = 0;
        while (i < n && a[i] == b[i]) ++i;
        return i;
    };
    std::cout << "{\"event\":\"intercept-view\",\"revision\":" << view.revision
              << ",\"ttl_ms\":" << view.display_ttl.count()
              << ",\"source_wire_available\":false,\"source_kind\":";
    quote(std::cout, view.websocket ? "websocket-logical-message" : "parsed-normalized");
    std::cout
              << ",\"source_header_b64\":";
    quote(std::cout, base64_encode(view.source_header));
    std::cout << ",\"staged_header_b64\":";
    quote(std::cout, base64_encode(view.staged_header));
    std::cout << ",\"header_changed\":"
              << (view.source_header != view.staged_header ? "true" : "false")
              << ",\"first_header_difference\":"
              << first_difference(view.source_header, view.staged_header)
              << ",\"body_preparing\":" << (view.body_preparing ? "true" : "false")
              << ",\"body_ready\":" << (view.body_ready ? "true" : "false")
              << ",\"source_body_b64\":";
    if (view.body_ready) quote(std::cout, base64_encode(view.source_body));
    else std::cout << "null";
    std::cout << ",\"staged_body_b64\":";
    if (view.body_ready) quote(std::cout, base64_encode(view.staged_body));
    else std::cout << "null";
    std::cout << ",\"body_changed\":"
              << (view.body_ready && view.source_body != view.staged_body ? "true" : "false")
              << ",\"first_body_difference\":";
    if (view.body_ready)
        std::cout << first_difference(view.source_body, view.staged_body);
    else
        std::cout << "null";
    std::cout << "}\n" << std::flush;
}

void export_public_ca(const fs::path& file, const proxy::LocalCa& ca) {
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    output << ca.public_certificate_pem();
    output.close();
    if (!output)
        throw std::runtime_error("public CA export failed");
}

int serve(const ServeOptions& options) {
    auto token = read_bearer_file(options.bearer_file);
    if (!token) {
        std::cerr << "Proxy bearer file is invalid or insecure.\n";
        return 2;
    }
    const auto project_path = private_project_path(options.project);
    if (!project_path) {
        std::cerr << "Proxy project path is unsafe.\n";
        return 2;
    }
#ifdef __linux__
    // The demo creates its project and public trust export under the current
    // user's permissions. Reject an existing project readable by other users.
    (void)::umask(0077);
    struct stat parent_information{};
    if (::stat(project_path->parent_path().c_str(), &parent_information) != 0 ||
        !S_ISDIR(parent_information.st_mode) ||
        parent_information.st_uid != ::geteuid() ||
        (parent_information.st_mode & 0077) != 0) {
        std::cerr << "Proxy project directory is insecure.\n";
        return 2;
    }
    std::error_code mode_error;
    if (fs::exists(*project_path, mode_error)) {
        const auto mode = fs::status(*project_path, mode_error).permissions();
        if (mode_error ||
            (mode & (fs::perms::group_all | fs::perms::others_all)) != fs::perms::none) {
            std::cerr << "Proxy project file is insecure.\n";
            return 2;
        }
    } else if (mode_error) {
        std::cerr << "Proxy project path is invalid.\n";
        return 2;
    }
#endif
#ifdef _WIN32
    if (!private_current_user_acl(project_path->parent_path()) ||
        (fs::exists(*project_path) && !private_current_user_acl(*project_path))) {
        std::cerr << "Proxy project storage ACL is insecure.\n";
        return 2;
    }
#endif
    if (options.https_port && !safe_public_export_target(options)) {
        std::cerr << "Public CA export target is unsafe.\n";
        return 2;
    }
    if (!options.expected_project_id.empty() &&
        Project::read_existing_id(*project_path) != options.expected_project_id) {
        std::cerr << "Proxy project identity changed.\n";
        return 2;
    }
    CaptureLease lease(*project_path);
    Project project(*project_path);
    if (!options.expected_project_id.empty() && project.id() != options.expected_project_id) {
        std::cerr << "Proxy project identity changed.\n";
        return 2;
    }
#ifdef _WIN32
    restrict_current_user_acl(*project_path);
    if (!private_current_user_acl(*project_path))
        throw std::runtime_error("Could not secure proxy project storage");
#endif
    proxy::Listener listener;
    proxy::ListenerConfig config;
    config.project_id = project.id();
    config.generation = project.reserve_live_generation();
    auto rule_state = project.proxy_rules();
    auto saved_rules = proxy::decode_rewrite_rules(rule_state.encoded);
    if (!saved_rules) {
        std::cerr << "Proxy project rules are invalid.\n";
        return 2;
    }
    config.rewrite = proxy::RewriteConfig{config.project_id, config.generation,
                                           rule_state.revision, std::move(*saved_rules)};
    if (!proxy::RewritePolicy(*config.rewrite).configured()) {
        std::cerr << "Proxy project rules are invalid.\n";
        return 2;
    }
    if (!options.scope_file.empty()) {
        config.scope = read_scope_file(options.scope_file, config.project_id, config.generation);
        if (!config.scope) {
            std::cerr << "Proxy scope file is invalid or insecure.\n";
            return 2;
        }
    }
    config.bind_address = "127.0.0.1";
    config.port = 0;
    config.connection_limit = 16;
    config.idle_timeout = std::chrono::seconds(5);
    config.intercept_queue_limit = options.intercept_queue_limit;
    config.intercept_timeout = options.intercept_timeout;
    config.websocket_retain_payload = options.ws_retain_payload;
    proxy::AccessConfig access;
    access.project_id = config.project_id;
    access.generation = config.generation;
    access.bearer_token = std::move(*token);
    access.origins.push_back({"127.0.0.1", options.http_port});
    if (options.https_port) {
        config.inspection_ca = std::make_shared<proxy::LocalCa>(
            proxy::LocalCa::open_or_create(options.ca_store));
        config.inspection_origin_ca_pem = fs::absolute(options.origin_ca);
        access.tls_inspection.push_back({"localhost", options.https_port,
                                         {"127.0.0.1", options.https_port}});
        export_public_ca(options.public_ca, *config.inspection_ca);
    }
    if (!options.upstream_file.empty()) {
        auto selected = read_upstream_file(options.upstream_file, config.project_id,
                                           config.generation);
        if (!selected) {
            std::cerr << "Proxy upstream file is invalid or insecure.\n";
            return 2;
        }
        access.http_hosts = std::move(selected->http_hosts);
        config.upstream = std::move(selected->config);
        config.credential_provider = std::make_shared<proxy::SystemCredentialStore>();
    }
    config.forwarding_access = std::move(access);
    auto history = std::make_shared<LiveHistory>(project, config.generation);
    config.capture = history;
    auto started = listener.start(config);
    if (!started) {
        if (started.error == proxy::StartError::upstream_loop)
            std::cerr << "Proxy upstream loop is denied.\n";
        else if (started.error == proxy::StartError::invalid_upstream)
            std::cerr << "Proxy upstream configuration is invalid.\n";
        else
            std::cerr << "Proxy listener could not start.\n";
        return 3;
    }
    const auto requested_restart_port = started.status.port;
    write_status(started.status, options, project.id(), "ready", config.inspection_ca.get());
    struct ActiveReplay {
        std::string command_id;
        std::uint64_t source_id = 0;
        std::shared_ptr<LiveHistory> history;
        std::stop_source stop;
        std::future<proxy::ReplayWireResult> future;
        std::optional<proxy::ReplayWireResult> result;
        std::optional<std::chrono::steady_clock::time_point> finished_at;
    };
    std::optional<ActiveReplay> active_replay;
    const auto replay_status = [&](std::string_view command_id) {
        if (!active_replay || active_replay->command_id != command_id) {
            const auto prior = history->replay_intent(command_id);
            if (!prior) { write_error("replay-not-found"); return; }
            const auto rows = history->snapshot().rows;
            const auto status_for = [&](std::uint64_t id) -> std::optional<int> {
                const auto found = std::find_if(rows.begin(), rows.end(),
                    [id](const LiveExchange& row) { return row.id == id; });
                return found != rows.end() && found->delivered_response
                    ? std::optional{found->delivered_response->status} : std::optional<int>{};
            };
            write_replay_event(prior->exchange_id ? "known" : "outcome_unknown",
                               command_id, prior->source_id, prior->exchange_id,
                               status_for(prior->source_id), status_for(prior->exchange_id));
            return;
        }
        auto& active = *active_replay;
        if (!active.result && active.future.valid() &&
            active.future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                active.result = active.future.get();
            } catch (...) {
                active.result = proxy::ReplayWireResult{proxy::ReplayWireResult::Error::transport, 0};
            }
            active.finished_at = std::chrono::steady_clock::now();
        }
        const auto receipt = active.history->replay_intent(active.command_id);
        if (!receipt || receipt->source_id != active.source_id) {
            write_error("replay-not-found");
            return;
        }
        const auto rows = active.history->snapshot().rows;
        const auto find_row = [&](std::uint64_t id) -> const LiveExchange* {
            const auto found = std::find_if(rows.begin(), rows.end(),
                [id](const LiveExchange& row) { return row.id == id; });
            return found == rows.end() ? nullptr : &*found;
        };
        const auto* original = find_row(active.source_id);
        const auto* replay = find_row(receipt->exchange_id);
        const auto original_status = original && original->delivered_response
            ? std::optional{original->delivered_response->status} : std::optional<int>{};
        const auto replay_response_status = replay && replay->delivered_response
            ? std::optional{replay->delivered_response->status} : std::optional<int>{};
        const bool settled = active.finished_at &&
            std::chrono::steady_clock::now() - *active.finished_at > std::chrono::seconds(2);
        const auto state = receipt->exchange_id
            ? active.result && replay && replay->outcome != LiveOutcome::in_flight
                ? replay->outcome == LiveOutcome::complete ? "complete" : "incomplete"
                : active.result && (!replay || settled) ? "known" : "sending"
            : active.stop.stop_requested() && active.result ? "cancelled"
            : active.result ? "outcome_unknown" : "sending";
        write_replay_event(state, active.command_id, active.source_id,
                           receipt->exchange_id, original_status, replay_response_status);
    };
    std::string filter;
    std::string command;
    while (std::getline(std::cin, command)) {
        try {
            if (command.size() > 1398300) {
                write_error("intercept-resource-limit");
                continue;
            }
            if (command.starts_with("REPLAY SEND ")) {
                std::istringstream input(command);
                std::string replay_word, send_word, source_text, command_id, protocol,
                            method64, target64, headers64, body64, extra;
                input >> replay_word >> send_word >> source_text >> command_id >> protocol
                      >> method64 >> target64 >> headers64 >> body64;
                const auto source_id = intercept_id(source_text);
                const auto method = base64_decode(method64);
                const auto target = base64_decode(target64);
                const auto header_text = base64_decode(headers64);
                const auto body = base64_decode(body64);
                if (!source_id || !replay_hex(command_id, 32) || !method || !target ||
                    !header_text || !body || input >> extra) {
                    write_error("replay-invalid-draft");
                    continue;
                }
                if (active_replay && !active_replay->result &&
                    active_replay->future.valid() &&
                    active_replay->future.wait_for(std::chrono::seconds(0)) !=
                        std::future_status::ready) {
                    if (active_replay->command_id == command_id)
                        write_error("replay-command-already-used");
                    else write_error("replay-active");
                    continue;
                }
                const auto headers = replay_user_headers(*header_text);
                const auto rows = history->snapshot().rows;
                const auto found = std::find_if(rows.begin(), rows.end(),
                    [source_id](const LiveExchange& row) { return row.id == *source_id; });
                if (!headers) {
                    write_error("replay-invalid-draft");
                    continue;
                }
                if (found == rows.end()) {
                    write_error("replay-source-unavailable");
                    continue;
                }
                auto permit = make_replay_permit(*found, options, command_id, protocol,
                    *method, *target, *headers, *body, project.id(), config.generation);
                if (!permit) {
                    write_error("replay-invalid-draft");
                    continue;
                }
                const auto receipt = history->reserve_replay_intent(
                    command_id, *source_id);
                if (receipt.state == Project::ReplayIntentState::linked ||
                    receipt.state == Project::ReplayIntentState::outcome_unknown) {
                    write_error("replay-command-already-used");
                    continue;
                }
                if (receipt.state != Project::ReplayIntentState::reserved) {
                    write_error(receipt.state == Project::ReplayIntentState::source_unavailable
                                    ? "replay-source-unavailable" : "replay-command-conflict");
                    continue;
                }
                const auto token = new_replay_token();
                if (!token) { write_replay_event("outcome_unknown", command_id, *source_id); continue; }
                permit->token = *token;
                if (!listener.reserve_replay(*permit)) {
                    write_replay_event("outcome_unknown", command_id, *source_id);
                    continue;
                }
                active_replay.reset();
                active_replay.emplace();
                active_replay->command_id = command_id;
                active_replay->source_id = *source_id;
                active_replay->history = history;
                const auto cancellation = active_replay->stop.get_token();
                const auto endpoint = listener.status();
                try {
                    active_replay->future = std::async(std::launch::async,
                        [permit = std::move(*permit), body = *body, endpoint,
                         ca = options.public_ca, cancellation]() mutable {
                            return proxy::send_replay_wire(permit, std::move(body),
                                endpoint.bind_address, endpoint.port, ca,
                                std::chrono::seconds(10), cancellation);
                        });
                } catch (...) {
                    (void)listener.cancel_replay(command_id);
                    active_replay->result = proxy::ReplayWireResult{
                        proxy::ReplayWireResult::Error::transport, 0};
                    active_replay->finished_at = std::chrono::steady_clock::now();
                    write_replay_event("outcome_unknown", command_id, *source_id);
                    continue;
                }
                write_replay_event("sending", command_id, *source_id);
            } else if (command.starts_with("REPLAY STATUS ")) {
                replay_status(std::string_view(command).substr(14));
            } else if (command.starts_with("REPLAY CANCEL ")) {
                const auto id = std::string_view(command).substr(14);
                if (!active_replay || active_replay->command_id != id) {
                    write_error("replay-not-found");
                } else {
                    active_replay->stop.request_stop();
                    (void)listener.cancel_replay(id);
                    replay_status(id);
                }
            } else if (command == "STATUS") {
                write_status(listener.status(), options, project.id(), "status", config.inspection_ca.get());
            } else if (command == "RULE LIST") {
                write_rule_state(rule_state, config.rewrite->rules,
                                 listener.status().state == ListenerState::running);
            } else if (command.starts_with("RULE SAVE ") || command.starts_with("RULE UNDO ") ||
                       command.starts_with("RULE REDO ")) {
                std::istringstream input(command);
                std::string category, action, revision_text, encoded_text, extra;
                input >> category >> action >> revision_text;
                const auto expected = intercept_id(revision_text);
                if (!expected || *expected != rule_state.revision) {
                    write_error("rules-stale-revision");
                    continue;
                }
                bool stored = false;
                if (action == "SAVE") {
                    input >> encoded_text;
                    auto payload = base64_decode(encoded_text);
                    auto rules = payload ? proxy::decode_rewrite_rules(*payload) : std::nullopt;
                    if (!rules || input >> extra ||
                        rule_state.revision == (std::numeric_limits<std::uint64_t>::max)()) {
                        write_error("rules-invalid");
                        continue;
                    }
                    proxy::RewriteConfig candidate{config.project_id, config.generation,
                                                    rule_state.revision + 1, *rules};
                    if (!proxy::RewritePolicy(candidate).configured()) {
                        write_error("rules-invalid");
                        continue;
                    }
                    stored = history->set_proxy_rules(rule_state, std::move(*payload));
                } else if (action == "UNDO" || action == "REDO") {
                    if (input >> extra) { write_error("rules-invalid"); continue; }
                    stored = action == "UNDO" ? history->undo_proxy_rules(rule_state)
                                               : history->redo_proxy_rules(rule_state);
                } else { write_error("rules-invalid"); continue; }
                if (!stored) { write_error("rules-stale-or-unavailable"); continue; }
                auto next = proxy::decode_rewrite_rules(rule_state.encoded);
                if (!next) {
                    (void)listener.stop(std::chrono::milliseconds(1000));
                    write_error("rules-saved-but-inactive-stopped");
                    continue;
                }
                config.rewrite = proxy::RewriteConfig{config.project_id, config.generation,
                                                      rule_state.revision, std::move(*next)};
                if (listener.status().state == ListenerState::running &&
                    !listener.set_rewrite(*config.rewrite)) {
                    (void)listener.stop(std::chrono::milliseconds(1000));
                    write_error("rules-saved-but-inactive-stopped");
                    continue;
                }
                write_rule_state(rule_state, config.rewrite->rules,
                                 listener.status().state == ListenerState::running);
            } else if (command.starts_with("RULE PREVIEW ")) {
                std::istringstream input(command);
                std::string category, action, target_text, host64, port_text, path64,
                            method64, status_text, media64, header64, value64, extra;
                input >> category >> action >> target_text >> host64 >> port_text >> path64
                      >> method64 >> status_text >> media64 >> header64 >> value64;
                unsigned target_number = 99;
                const auto target_parse = std::from_chars(
                    target_text.data(), target_text.data() + target_text.size(), target_number);
                const bool valid_target = target_parse.ec == std::errc{} &&
                    target_parse.ptr == target_text.data() + target_text.size() &&
                    target_number <= 5;
                const auto port = intercept_id(port_text);
                const auto host = base64_decode(host64), path = base64_decode(path64),
                           method = base64_decode(method64), media = base64_decode(media64),
                           header = base64_decode(header64), value = base64_decode(value64);
                std::optional<std::uint64_t> status;
                if (status_text != "~") status = intercept_id(status_text);
                if (!valid_target || !port || *port > 65535 ||
                    !host || !path || !method || !media || !header || !value ||
                    (status_text != "~" && (!status || *status > 599)) ||
                    value->size() > 65536 || input >> extra) {
                    write_error("rules-preview-invalid");
                    continue;
                }
                const proxy::ScopeInput preview_input{
                    *host, static_cast<std::uint16_t>(*port),
                    path->empty() ? std::nullopt : std::optional<std::string_view>(*path),
                    method->empty() ? std::nullopt : std::optional<std::string_view>(*method),
                    status ? std::optional<std::uint16_t>(static_cast<std::uint16_t>(*status))
                           : std::nullopt,
                    media->empty() ? std::nullopt : std::optional<std::string_view>(*media)};
                const auto result = proxy::RewritePolicy(*config.rewrite).apply(
                    static_cast<proxy::RewriteTarget>(target_number), config.project_id,
                    config.generation, preview_input, *header, *value);
                if (!result) write_error("rules-preview-unavailable");
                else write_rule_preview(result, rule_state.revision);
            } else if (command == "INTERCEPT LIST") {
                write_intercept_snapshot(listener.interceptions());
            } else if (command.starts_with("INTERCEPT VIEW ") ||
                       command.starts_with("INTERCEPT PREPARE ")) {
                std::istringstream input(command);
                std::string prefix, action, id_text, revision_text, extra;
                input >> prefix >> action >> id_text >> revision_text;
                const auto id = intercept_id(id_text);
                const auto revision = intercept_id(revision_text);
                if (!id || !revision || input >> extra) {
                    write_error("invalid-intercept-selector");
                    continue;
                }
                if (action == "VIEW")
                    write_intercept_view(listener.view_interception(
                        config.project_id, config.generation, *id, *revision));
                else
                    write_intercept_edit("prepare", listener.prepare_intercept_body(
                        config.project_id, config.generation, *id, *revision));
            } else if (command.starts_with("INTERCEPT EDIT ")) {
                std::istringstream input(command);
                std::string prefix, action, id_text, revision_text, operation, extra;
                input >> prefix >> action >> id_text >> revision_text >> operation;
                const auto id = intercept_id(id_text);
                const auto revision = intercept_id(revision_text);
                proxy::InterceptEdit edit;
                bool valid = id && revision;
                if (operation == "HEADER") {
                    std::string encoded;
                    input >> edit.name >> encoded;
                    const auto decoded = base64_decode(encoded);
                    valid = valid && !edit.name.empty() && decoded.has_value();
                    if (decoded) edit.value = *decoded;
                    edit.kind = proxy::InterceptEditKind::set_header;
                } else if (operation == "REMOVE") {
                    input >> edit.name;
                    valid = valid && !edit.name.empty();
                    edit.kind = proxy::InterceptEditKind::remove_header;
                } else if (operation == "STATUS") {
                    std::string status_text;
                    input >> status_text;
                    const auto parsed = intercept_id(status_text);
                    valid = valid && parsed && *parsed <= 65535;
                    if (parsed && *parsed <= 65535)
                        edit.status = static_cast<std::uint16_t>(*parsed);
                    edit.kind = proxy::InterceptEditKind::set_status;
                } else if (operation == "BODY" || operation == "RAW") {
                    std::string encoded;
                    input >> encoded;
                    const auto decoded = base64_decode(encoded);
                    valid = valid && decoded.has_value();
                    if (decoded) edit.value = *decoded;
                    edit.kind = operation == "BODY" ? proxy::InterceptEditKind::replace_body
                                                     : proxy::InterceptEditKind::raw_header;
                } else if (operation == "REVERT") {
                    edit.kind = proxy::InterceptEditKind::revert;
                } else {
                    valid = false;
                }
                if (!valid || input >> extra) {
                    write_error("invalid-intercept-edit-command");
                    continue;
                }
                write_intercept_edit("edit", listener.edit_interception(
                    config.project_id, config.generation, *id, *revision, edit));
            } else if (command == "INTERCEPT ON" || command == "INTERCEPT OFF") {
                const bool enabled = command == "INTERCEPT ON";
                write_intercept_action(enabled ? "on" : "off",
                                       listener.set_interception(config.generation, enabled));
            } else if (command == "INTERCEPT FORWARD ALL" ||
                       command == "INTERCEPT DROP ALL") {
                const bool forward = command == "INTERCEPT FORWARD ALL";
                write_intercept_action(forward ? "forward-all" : "drop-all",
                    listener.decide_all_interceptions(config.generation,
                        forward ? proxy::InterceptDecision::forward
                                : proxy::InterceptDecision::drop));
            } else if (command.starts_with("INTERCEPT FORWARD ") ||
                       command.starts_with("INTERCEPT DROP ")) {
                const bool forward = command.starts_with("INTERCEPT FORWARD ");
                const auto prefix = forward ? std::string_view{"INTERCEPT FORWARD "}
                                            : std::string_view{"INTERCEPT DROP "};
                const auto id = intercept_id(std::string_view(command).substr(prefix.size()));
                if (!id) {
                    write_error("invalid-intercept-id");
                    continue;
                }
                write_intercept_action(forward ? "forward" : "drop",
                    listener.decide_interception(config.generation, *id,
                        forward ? proxy::InterceptDecision::forward
                                : proxy::InterceptDecision::drop));
            } else if (command.starts_with("SCOPE ")) {
                if (!config.scope ||
                    !write_scope_preview(command, *config.scope, options))
                    write_error("invalid-scope-preview");
            } else if (command == "HISTORY DESKTOP") {
                write_desktop_snapshot(history->snapshot());
            } else if (command == "WS HISTORY") {
                write_ws_snapshot(history->ws_snapshot(), "ws-history");
            } else if (command == "WS HISTORY DESKTOP") {
                write_ws_snapshot(history->ws_snapshot(), "ws-history", 16);
            } else if (command == "HISTORY" || command == "CLEAR" ||
                       command.starts_with("FILTER ")) {
                if (command == "CLEAR")
                    filter.clear();
                else if (command.starts_with("FILTER "))
                    filter = command.substr(7);
                const auto all = history->snapshot();
                auto selected = all;
                if (!filter.empty()) {
                    std::erase_if(selected.rows, [&filter](const LiveExchange& row) {
                        return row.start.original_request.target.find(filter) ==
                               std::string::npos;
                    });
                }
                write_snapshot(all, selected, command == "HISTORY" ? "history"
                                                  : command == "CLEAR" ? "clear" : "filter");
            } else if (command == "STOP") {
                if (active_replay) {
                    active_replay->stop.request_stop();
                    (void)listener.cancel_replay(active_replay->command_id);
                }
                (void)listener.stop(std::chrono::milliseconds(1000));
                write_status(listener.status(), options, project.id(), "stopped", config.inspection_ca.get());
            } else if (command == "START") {
                if (listener.status().state != ListenerState::stopped) {
                    write_error("already-running");
                    continue;
                }
                const auto next_generation = project.reserve_live_generation();
                auto next_history = std::make_shared<LiveHistory>(project, next_generation);
                config.generation = next_generation;
                config.port = requested_restart_port;
                config.forwarding_access->generation = next_generation;
                if (config.scope)
                    config.scope->generation = next_generation;
                if (config.rewrite)
                    config.rewrite->generation = next_generation;
                if (config.upstream)
                    config.upstream->generation = next_generation;
                config.capture = next_history;
                started = listener.start(config);
                if (!started) {
                    write_error(started.error == proxy::StartError::upstream_loop
                                    ? "upstream-loop"
                                    : started.error == proxy::StartError::invalid_upstream
                                          ? "invalid-upstream"
                                          : "start-failed");
                    continue;
                }
                history = std::move(next_history);
                write_status(started.status, options, project.id(), "ready", config.inspection_ca.get());
            } else if (command == "FREEZE") {
                if (listener.status().state != ListenerState::stopped) {
                    write_error("stop-before-freeze");
                    continue;
                }
                history->recover_inflight();
                const auto revision = history->freeze();
                std::cout << "{\"event\":\"frozen\",\"revision\":" << revision.number
                          << "}\n" << std::flush;
            } else if (command == "QUIT") {
                if (active_replay) {
                    active_replay->stop.request_stop();
                    (void)listener.cancel_replay(active_replay->command_id);
                }
                (void)listener.stop(std::chrono::milliseconds(1000));
                std::cout << "{\"event\":\"bye\"}\n" << std::flush;
                return 0;
            } else {
                write_error("unknown-command");
            }
        } catch (const std::exception&) {
            write_error("operation-failed");
        }
    }
    if (active_replay) {
        active_replay->stop.request_stop();
        (void)listener.cancel_replay(active_replay->command_id);
    }
    (void)listener.stop(std::chrono::milliseconds(1000));
    return 0;
}

int reopen(const fs::path& project_file, std::int64_t revision_number) {
    Project project(project_file, Project::Open::existing);
    const auto snapshot = project.load_live({project.id(), revision_number});
    write_snapshot(snapshot, snapshot, "reopened");
    return 0;
}

int ws_reopen(const fs::path& project_file) {
    const auto safe = private_existing_project_path(project_file);
    if (!safe)
        return 2;
    Project project(*safe, Project::Open::existing);
    write_ws_snapshot(project.live_ws_journal(), "ws-reopened");
    return 0;
}

int credential_command(int argc, char** argv) {
    if (argc < 8 || std::string_view(argv[4]) != "--project" ||
        std::string_view(argv[6]) != "--ref" ||
        !valid_credential_reference(argv[7])) {
        std::cerr << proxy_usage;
        return 2;
    }
    const auto project_path = private_existing_project_path(argv[5]);
    if (!project_path) {
        std::cerr << "Proxy project path is unsafe.\n";
        return 2;
    }
    // Credential changes may happen while the listener owns the project
    // writer lease. Resolve its ID without taking a second SQLite write lock.
    const auto project_id = Project::read_existing_id(*project_path);
    const std::string_view action(argv[3]);
    const std::string_view reference(argv[7]);
    proxy::SystemCredentialStore store;
    proxy::CredentialStoreError result = proxy::CredentialStoreError::invalid_reference;
    if (action == "put-upstream" && argc == 10 &&
        std::string_view(argv[8]) == "--source-file") {
        auto credential = read_upstream_credential_source(argv[9]);
        if (!credential) {
            std::cerr << "Proxy credential source is invalid or insecure.\n";
            return 2;
        }
        result = store.put_upstream(project_id, reference, std::move(*credential));
    } else if (action == "put-identity" && argc == 12 &&
               std::string_view(argv[8]) == "--certificate-file" &&
               std::string_view(argv[10]) == "--key-file") {
        auto identity = read_client_identity_source(argv[9], argv[11]);
        if (!identity) {
            std::cerr << "Proxy client identity source is invalid or insecure.\n";
            return 2;
        }
        result = store.put_identity(project_id, reference, std::move(*identity));
    } else if (action == "erase-upstream" && argc == 8) {
        result = store.erase_upstream(project_id, reference);
    } else if (action == "erase-identity" && argc == 8) {
        result = store.erase_identity(project_id, reference);
    } else {
        std::cerr << proxy_usage;
        return 2;
    }
    if (result != proxy::CredentialStoreError::none) {
        std::cerr << "Proxy credential store operation failed ("
                  << static_cast<int>(result) << ").\n";
        return 3;
    }
    std::cout << "{\"event\":\"credential\",\"action\":";
    quote(std::cout, action);
    std::cout << ",\"stored\":" << (action.starts_with("put-") ? "true" : "false")
              << "}\n" << std::flush;
    return 0;
}
} // namespace

int proxy_main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << proxy_usage;
        return 2;
    }
    try {
        if (std::string_view(argv[2]) == "serve") {
            ServeOptions options;
            if (!parse_serve(argc, argv, options)) {
                std::cerr << proxy_usage;
                return 2;
            }
            return serve(options);
        }
        if (std::string_view(argv[2]) == "credential" && argc >= 4)
            return credential_command(argc, argv);
        if (std::string_view(argv[2]) == "ws-reopen" && argc == 5 &&
            std::string_view(argv[3]) == "--project")
            return ws_reopen(argv[4]);
        if (std::string_view(argv[2]) == "reopen" && argc == 7 &&
            std::string_view(argv[3]) == "--project" &&
            std::string_view(argv[5]) == "--revision") {
            const auto revision = parse_revision(argv[6]);
            if (revision)
                return reopen(argv[4], *revision);
        }
        std::cerr << proxy_usage;
        return 2;
    } catch (const std::exception&) {
        std::cerr << "Proxy operation failed.\n";
        return 3;
    }
}
} // namespace mapp::cli
