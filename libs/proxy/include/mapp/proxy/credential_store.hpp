#pragma once

#include "mapp/proxy/upstream.hpp"

#include <optional>
#include <string_view>

namespace mapp::proxy {

// References are opaque, non-secret identifiers. Project IDs are canonical
// 32-character lowercase hexadecimal IDs; references are 1-64 characters from
// [a-z0-9._-] and start with an alphanumeric character.
enum class CredentialStoreError {
    none,
    invalid_reference,
    invalid_payload,
    not_found,
    unavailable,
    storage_failure,
};

class SystemCredentialStore final : public CredentialProvider {
public:
    // Payloads are move-only and wiped by their destructors. A successful put
    // replaces the previous value for the same project, kind, and reference.
    CredentialStoreError put_upstream(std::string_view project_id, std::string_view reference,
                                      UpstreamCredential value) const;
    CredentialStoreError put_identity(std::string_view project_id, std::string_view reference,
                                      OriginClientIdentity value) const;
    CredentialStoreError erase_upstream(std::string_view project_id,
                                        std::string_view reference) const;
    CredentialStoreError erase_identity(std::string_view project_id,
                                        std::string_view reference) const;

    // A missing, corrupt, or unavailable OS credential yields nullopt. The
    // connector must treat all three as a hard failure for credentialed routes.
    std::optional<UpstreamCredential> upstream_credential(
        std::string_view project_id, std::string_view credential_id) const override;
    std::optional<OriginClientIdentity> origin_client_identity(
        std::string_view project_id, std::string_view identity_id) const override;
};

} // namespace mapp::proxy
