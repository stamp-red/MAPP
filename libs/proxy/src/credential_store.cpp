#include "mapp/proxy/credential_store.hpp"

#include <openssl/crypto.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef __linux__
#include <cerrno>
#include <linux/keyctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#include <dpapi.h>
#endif

namespace mapp::proxy {
namespace {

constexpr std::size_t max_payload = 64 * 1024;
constexpr std::array<unsigned char, 4> magic{'M', 'C', 'P', '1'};
constexpr unsigned char upstream_kind = 1;
constexpr unsigned char identity_kind = 2;
constexpr std::size_t header_size = magic.size() + 1 + 4 + 4;

struct SecretBytes {
    std::vector<unsigned char> value;

    SecretBytes() = default;
    explicit SecretBytes(std::size_t size) : value(size) {}
    SecretBytes(const SecretBytes&) = delete;
    SecretBytes& operator=(const SecretBytes&) = delete;
    SecretBytes(SecretBytes&& other) noexcept : value(std::move(other.value)) {}
    SecretBytes& operator=(SecretBytes&& other) noexcept {
        if (this != &other) {
            wipe();
            value = std::move(other.value);
        }
        return *this;
    }
    ~SecretBytes() { wipe(); }

    void wipe() noexcept {
        if (!value.empty())
            OPENSSL_cleanse(value.data(), value.size());
    }
};

bool ascii_alnum(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool valid_project_id(std::string_view value) noexcept {
    if (value.size() != 32)
        return false;
    for (char c : value) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return true;
}

bool valid_reference(std::string_view value) noexcept {
    if (value.empty() || value.size() > 64 || !ascii_alnum(value.front()))
        return false;
    for (char c : value) {
        if (!ascii_alnum(c) && c != '.' && c != '_' && c != '-')
            return false;
    }
    return true;
}

bool contains_nul(std::string_view value) noexcept {
    return value.find('\0') != std::string_view::npos;
}

std::string storage_name(std::string_view project_id, std::string_view reference,
                         unsigned char kind) {
    std::string name = "mapp.proxy.credential.v1:";
    name.append(project_id);
    name.push_back(':');
    name.push_back(kind == upstream_kind ? 'u' : 'i');
    name.push_back(':');
    name.append(reference);
    return name;
}

void append_u32(std::vector<unsigned char>& output, std::uint32_t number) {
    for (int shift = 0; shift != 32; shift += 8)
        output.push_back(static_cast<unsigned char>(number >> shift));
}

std::uint32_t read_u32(const std::vector<unsigned char>& input, std::size_t offset) noexcept {
    std::uint32_t number = 0;
    for (int shift = 0; shift != 32; shift += 8)
        number |= static_cast<std::uint32_t>(input[offset++]) << shift;
    return number;
}

SecretBytes serialize(unsigned char kind, std::string_view first, std::string_view second) {
    SecretBytes result;
    result.value.reserve(header_size + first.size() + second.size());
    result.value.insert(result.value.end(), magic.begin(), magic.end());
    result.value.push_back(kind);
    append_u32(result.value, static_cast<std::uint32_t>(first.size()));
    append_u32(result.value, static_cast<std::uint32_t>(second.size()));
    result.value.insert(result.value.end(), first.begin(), first.end());
    result.value.insert(result.value.end(), second.begin(), second.end());
    return result;
}

struct FieldOffsets {
    std::size_t second;
    std::size_t end;
};

std::optional<FieldOffsets> parse(const SecretBytes& payload, unsigned char kind) noexcept {
    const auto& input = payload.value;
    if (input.size() < header_size || input.size() > max_payload ||
        input[0] != magic[0] || input[1] != magic[1] ||
        input[2] != magic[2] || input[3] != magic[3] || input[4] != kind)
        return std::nullopt;
    const auto first_size = read_u32(input, 5);
    const auto second_size = read_u32(input, 9);
    if (first_size > input.size() - header_size ||
        second_size != input.size() - header_size - first_size)
        return std::nullopt;
    return FieldOffsets{header_size + first_size, input.size()};
}

bool valid_secret_size(std::string_view first, std::string_view second) noexcept {
    return first.size() <= max_payload - header_size &&
           second.size() <= max_payload - header_size - first.size();
}

#ifdef __linux__

// linux/keyctl.h supplies the operation and keyring IDs but not the permission
// masks from libkeyutils. These are the Linux UAPI owner permission bits.
constexpr unsigned int owner_all_permissions = 0x003f0000U;

CredentialStoreError linux_error(int error) noexcept {
    if (error == ENOSYS || error == EPERM || error == EACCES ||
        error == EOPNOTSUPP || error == ENOKEY)
        return CredentialStoreError::unavailable;
    return CredentialStoreError::storage_failure;
}

long user_keyring() noexcept {
    return syscall(SYS_keyctl, KEYCTL_GET_KEYRING_ID, KEY_SPEC_USER_KEYRING, 1, 0, 0);
}

CredentialStoreError store_secret(const std::string& name, const SecretBytes& payload) noexcept {
    const long ring = user_keyring();
    if (ring < 0)
        return linux_error(errno);
    // A key added directly to @u receives possessor permissions but only
    // user-view permissions. Some login sessions do not possess @u, so even
    // its owner cannot then set permissions or read the key. Stage the new
    // value in this thread's keyring while it is possessed, give the owning
    // UID full permissions, and only then publish it in @u.
    const long staging = syscall(SYS_keyctl, KEYCTL_GET_KEYRING_ID,
                                 KEY_SPEC_THREAD_KEYRING, 1, 0, 0);
    if (staging < 0)
        return linux_error(errno);
    const long key = syscall(SYS_add_key, "user", name.c_str(), payload.value.data(),
                             payload.value.size(), staging);
    if (key < 0)
        return linux_error(errno);
    const auto discard = [key, staging, ring](bool published) noexcept {
        (void)syscall(SYS_keyctl, KEYCTL_REVOKE, key, 0, 0, 0);
        if (published)
            (void)syscall(SYS_keyctl, KEYCTL_UNLINK, key, ring, 0, 0);
        (void)syscall(SYS_keyctl, KEYCTL_UNLINK, key, staging, 0, 0);
    };
    if (syscall(SYS_keyctl, KEYCTL_SETPERM, key, owner_all_permissions, 0, 0) < 0) {
        const auto error = linux_error(errno);
        discard(false);
        return error;
    }
    if (syscall(SYS_keyctl, KEYCTL_LINK, key, ring, 0, 0) < 0) {
        const auto error = linux_error(errno);
        discard(false);
        return error;
    }
    if (syscall(SYS_keyctl, KEYCTL_UNLINK, key, staging, 0, 0) < 0) {
        const auto error = linux_error(errno);
        discard(true);
        return error;
    }
    return CredentialStoreError::none;
}

std::optional<SecretBytes> read_secret(const std::string& name) {
    const long ring = user_keyring();
    if (ring < 0)
        return std::nullopt;
    const long key = syscall(SYS_keyctl, KEYCTL_SEARCH, ring, "user", name.c_str(), 0);
    if (key < 0)
        return std::nullopt;
    const long size = syscall(SYS_keyctl, KEYCTL_READ, key, nullptr, 0, 0);
    if (size < static_cast<long>(header_size) || size > static_cast<long>(max_payload))
        return std::nullopt;
    SecretBytes result{static_cast<std::size_t>(size)};
    const long received = syscall(SYS_keyctl, KEYCTL_READ, key, result.value.data(),
                                  result.value.size(), 0);
    if (received != size)
        return std::nullopt;
    return result;
}

CredentialStoreError erase_secret(const std::string& name) noexcept {
    const long ring = user_keyring();
    if (ring < 0)
        return linux_error(errno);
    const long key = syscall(SYS_keyctl, KEYCTL_SEARCH, ring, "user", name.c_str(), 0);
    if (key < 0)
        return errno == ENOKEY ? CredentialStoreError::not_found : linux_error(errno);
    if (syscall(SYS_keyctl, KEYCTL_REVOKE, key, 0, 0, 0) < 0)
        return linux_error(errno);
    return CredentialStoreError::none;
}

#elif defined(_WIN32)

constexpr wchar_t registry_path[] = L"Software\\MAPP\\CredentialStore\\v1";
constexpr DWORD max_protected_blob = 128 * 1024;

struct RegistryKey {
    HKEY handle = nullptr;
    ~RegistryKey() {
        if (handle)
            RegCloseKey(handle);
    }
};

struct ProtectedBlob {
    DATA_BLOB value{};
    bool plaintext = false;
    ~ProtectedBlob() {
        if (value.pbData) {
            if (plaintext)
                SecureZeroMemory(value.pbData, value.cbData);
            LocalFree(value.pbData);
        }
    }
};

DATA_BLOB entropy_for(const std::string& name) noexcept {
    return DATA_BLOB{static_cast<DWORD>(name.size()),
                     reinterpret_cast<BYTE*>(const_cast<char*>(name.data()))};
}

CredentialStoreError store_secret(const std::string& name, const SecretBytes& payload) {
    DATA_BLOB input{static_cast<DWORD>(payload.value.size()),
                    const_cast<BYTE*>(payload.value.data())};
    DATA_BLOB entropy = entropy_for(name);
    ProtectedBlob protected_blob;
    if (!CryptProtectData(&input, L"MAPP project credential", &entropy, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &protected_blob.value))
        return CredentialStoreError::unavailable;
    if (protected_blob.value.cbData > max_protected_blob)
        return CredentialStoreError::storage_failure;

    RegistryKey key;
    const auto opened = RegCreateKeyExW(HKEY_CURRENT_USER, registry_path, 0, nullptr,
                                         REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr,
                                         &key.handle, nullptr);
    if (opened != ERROR_SUCCESS)
        return CredentialStoreError::unavailable;
    const std::wstring value_name(name.begin(), name.end());
    return RegSetValueExW(key.handle, value_name.c_str(), 0, REG_BINARY,
                          protected_blob.value.pbData, protected_blob.value.cbData) ==
                   ERROR_SUCCESS
               ? CredentialStoreError::none
               : CredentialStoreError::storage_failure;
}

std::optional<SecretBytes> read_secret(const std::string& name) {
    RegistryKey key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, registry_path, 0, KEY_QUERY_VALUE, &key.handle) !=
        ERROR_SUCCESS)
        return std::nullopt;
    const std::wstring value_name(name.begin(), name.end());
    DWORD type = 0;
    DWORD size = 0;
    if (RegQueryValueExW(key.handle, value_name.c_str(), nullptr, &type, nullptr, &size) !=
            ERROR_SUCCESS ||
        type != REG_BINARY || size == 0 || size > max_protected_blob)
        return std::nullopt;
    SecretBytes encrypted{size};
    if (RegQueryValueExW(key.handle, value_name.c_str(), nullptr, &type,
                         encrypted.value.data(), &size) != ERROR_SUCCESS ||
        type != REG_BINARY || size != encrypted.value.size())
        return std::nullopt;

    DATA_BLOB input{size, encrypted.value.data()};
    DATA_BLOB entropy = entropy_for(name);
    ProtectedBlob plain;
    plain.plaintext = true;
    if (!CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &plain.value) ||
        plain.value.cbData < header_size || plain.value.cbData > max_payload)
        return std::nullopt;
    SecretBytes result{plain.value.cbData};
    std::copy_n(plain.value.pbData, plain.value.cbData, result.value.data());
    return result;
}

CredentialStoreError erase_secret(const std::string& name) {
    RegistryKey key;
    const auto opened = RegOpenKeyExW(HKEY_CURRENT_USER, registry_path, 0, KEY_SET_VALUE,
                                       &key.handle);
    if (opened == ERROR_FILE_NOT_FOUND)
        return CredentialStoreError::not_found;
    if (opened != ERROR_SUCCESS)
        return CredentialStoreError::unavailable;
    const std::wstring value_name(name.begin(), name.end());
    const auto removed = RegDeleteValueW(key.handle, value_name.c_str());
    if (removed == ERROR_FILE_NOT_FOUND)
        return CredentialStoreError::not_found;
    return removed == ERROR_SUCCESS ? CredentialStoreError::none
                                    : CredentialStoreError::storage_failure;
}

#else

CredentialStoreError store_secret(const std::string&, const SecretBytes&) noexcept {
    return CredentialStoreError::unavailable;
}

std::optional<SecretBytes> read_secret(const std::string&) {
    return std::nullopt;
}

CredentialStoreError erase_secret(const std::string&) noexcept {
    return CredentialStoreError::unavailable;
}

#endif

} // namespace

CredentialStoreError SystemCredentialStore::put_upstream(
    std::string_view project_id, std::string_view reference, UpstreamCredential value) const {
    if (!valid_project_id(project_id) || !valid_reference(reference))
        return CredentialStoreError::invalid_reference;
    if ((value.username.empty() && value.password.empty()) ||
        contains_nul(value.username) || contains_nul(value.password) ||
        value.username.find(':') != std::string::npos ||
        !valid_secret_size(value.username, value.password))
        return CredentialStoreError::invalid_payload;
    auto payload = serialize(upstream_kind, value.username, value.password);
    return store_secret(storage_name(project_id, reference, upstream_kind), payload);
}

CredentialStoreError SystemCredentialStore::put_identity(
    std::string_view project_id, std::string_view reference, OriginClientIdentity value) const {
    if (!valid_project_id(project_id) || !valid_reference(reference))
        return CredentialStoreError::invalid_reference;
    if (value.certificate_chain_pem.empty() || value.private_key_pem.empty() ||
        contains_nul(value.certificate_chain_pem) || contains_nul(value.private_key_pem) ||
        !valid_secret_size(value.certificate_chain_pem, value.private_key_pem))
        return CredentialStoreError::invalid_payload;
    auto payload = serialize(identity_kind, value.certificate_chain_pem, value.private_key_pem);
    return store_secret(storage_name(project_id, reference, identity_kind), payload);
}

CredentialStoreError SystemCredentialStore::erase_upstream(
    std::string_view project_id, std::string_view reference) const {
    if (!valid_project_id(project_id) || !valid_reference(reference))
        return CredentialStoreError::invalid_reference;
    return erase_secret(storage_name(project_id, reference, upstream_kind));
}

CredentialStoreError SystemCredentialStore::erase_identity(
    std::string_view project_id, std::string_view reference) const {
    if (!valid_project_id(project_id) || !valid_reference(reference))
        return CredentialStoreError::invalid_reference;
    return erase_secret(storage_name(project_id, reference, identity_kind));
}

std::optional<UpstreamCredential> SystemCredentialStore::upstream_credential(
    std::string_view project_id, std::string_view credential_id) const {
    if (!valid_project_id(project_id) || !valid_reference(credential_id))
        return std::nullopt;
    auto payload = read_secret(storage_name(project_id, credential_id, upstream_kind));
    if (!payload)
        return std::nullopt;
    const auto fields = parse(*payload, upstream_kind);
    if (!fields)
        return std::nullopt;
    std::optional<UpstreamCredential> result{std::in_place, std::string{}, std::string{}};
    result->username.assign(reinterpret_cast<const char*>(payload->value.data() + header_size),
                            fields->second - header_size);
    result->password.assign(reinterpret_cast<const char*>(payload->value.data() + fields->second),
                            fields->end - fields->second);
    if ((result->username.empty() && result->password.empty()) ||
        contains_nul(result->username) || contains_nul(result->password) ||
        result->username.find(':') != std::string::npos)
        return std::nullopt;
    return result;
}

std::optional<OriginClientIdentity> SystemCredentialStore::origin_client_identity(
    std::string_view project_id, std::string_view identity_id) const {
    if (!valid_project_id(project_id) || !valid_reference(identity_id))
        return std::nullopt;
    auto payload = read_secret(storage_name(project_id, identity_id, identity_kind));
    if (!payload)
        return std::nullopt;
    const auto fields = parse(*payload, identity_kind);
    if (!fields)
        return std::nullopt;
    std::optional<OriginClientIdentity> result{std::in_place, std::string{}, std::string{}};
    result->certificate_chain_pem.assign(
        reinterpret_cast<const char*>(payload->value.data() + header_size),
        fields->second - header_size);
    result->private_key_pem.assign(
        reinterpret_cast<const char*>(payload->value.data() + fields->second),
        fields->end - fields->second);
    if (result->certificate_chain_pem.empty() || result->private_key_pem.empty() ||
        contains_nul(result->certificate_chain_pem) || contains_nul(result->private_key_pem))
        return std::nullopt;
    return result;
}

} // namespace mapp::proxy
