#pragma once

#include <openssl/ssl.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace mapp::proxy {

// A leaf's private key stays inside this move-only identity. The public API
// deliberately offers no PEM or file export for private key material.
class ServerCertificate {
  public:
    ServerCertificate(ServerCertificate&&) noexcept;
    ServerCertificate& operator=(ServerCertificate&&) noexcept;
    ~ServerCertificate();
    ServerCertificate(const ServerCertificate&) = delete;
    ServerCertificate& operator=(const ServerCertificate&) = delete;

    [[nodiscard]] std::string public_certificate_pem() const;
    [[nodiscard]] bool valid_at(std::chrono::system_clock::time_point when) const noexcept;
    // Installs the in-memory certificate and key into an existing server TLS
    // context; the caller still owns the SSL_CTX and selects its TLS policy.
    [[nodiscard]] bool install_into(SSL_CTX* context,
                                    std::chrono::system_clock::time_point when =
                                        std::chrono::system_clock::now()) const noexcept;

  private:
    struct Impl;
    explicit ServerCertificate(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
    friend class LocalCa;
};

// Store one per installation outside project/history/export roots. On Linux
// and macOS the directory and state file are owner-only; on Windows the state is
// protected with the current user's DPAPI key. Nothing installs trust into a
// system or browser store automatically. Supply an absolute store path without
// symlink components; the API does not resolve user-supplied aliases.
class LocalCa {
  public:
    static LocalCa
    open_or_create(const std::filesystem::path& store_dir,
                   std::chrono::system_clock::time_point now = std::chrono::system_clock::now());
    LocalCa(LocalCa&&) noexcept;
    LocalCa& operator=(LocalCa&&) noexcept;
    ~LocalCa();
    LocalCa(const LocalCa&) = delete;
    LocalCa& operator=(const LocalCa&) = delete;

    [[nodiscard]] std::string public_certificate_pem() const;
    [[nodiscard]] std::string public_fingerprint_sha256() const;
    [[nodiscard]] bool valid_at(std::chrono::system_clock::time_point when) const noexcept;
    // Explicitly replaces the installation trust anchor. Existing clients
    // must remove the old public CA and install this new public certificate.
    void rotate(std::chrono::system_clock::time_point now);
    [[nodiscard]] ServerCertificate issue_server_certificate(
        std::string_view hostname,
        std::chrono::system_clock::time_point now = std::chrono::system_clock::now(),
        std::chrono::seconds lifetime = std::chrono::hours{24}) const;

  private:
    struct Impl;
    explicit LocalCa(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

} // namespace mapp::proxy
