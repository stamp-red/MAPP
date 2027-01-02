#pragma once

#include "mapp/proxy/scope.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mapp::proxy {

enum class RewriteTarget : std::uint8_t {
    request_header, request_body, response_header, response_body,
    websocket_client_text, websocket_origin_text,
};

struct RewriteRule {
    std::string id;
    bool enabled = true;
    RewriteTarget target = RewriteTarget::request_header;
    ScopeSelector selector;
    std::string header; // Required for a header target, empty otherwise.
    std::string needle;
    std::string replacement;
    bool operator==(const RewriteRule&) const = default;
};

struct RewriteConfig {
    std::string project_id;
    std::uint64_t generation = 0;
    std::uint64_t revision = 1;
    std::vector<RewriteRule> rules;
};

enum class RewriteError {
    none, invalid_config, wrong_session, unavailable, too_large, invalid_text,
    evaluation_limit,
};

struct RewriteResult {
    RewriteError error = RewriteError::none;
    std::string value;
    std::vector<std::string> changed_rules;
    std::size_t replacements = 0;
    [[nodiscard]] explicit operator bool() const noexcept { return error == RewriteError::none; }
};

// Ordered literal matching only. No regex, backreferences, or implicit route
// edits. A selected body/text input above 64 KiB fails closed before send;
// unselected streaming and binary messages retain their existing path.
class RewritePolicy {
  public:
    explicit RewritePolicy(const RewriteConfig&);
    [[nodiscard]] bool configured() const noexcept;
    [[nodiscard]] std::uint64_t revision() const noexcept;
    [[nodiscard]] bool selects(RewriteTarget target, std::string_view project_id,
                               std::uint64_t generation, const ScopeInput& input) const;
    [[nodiscard]] RewriteResult apply(RewriteTarget target, std::string_view project_id,
                                      std::uint64_t generation, const ScopeInput& input,
                                      std::string_view header, std::string_view value) const;
    [[nodiscard]] const std::vector<RewriteRule>& rules() const noexcept;

  private:
    struct Impl;
    std::shared_ptr<const Impl> impl_;
};

// Canonical bounded project payload. Decode rejects unknown fields, duplicate
// IDs, malformed UTF-8 and noncanonical encodings before a listener can start.
[[nodiscard]] std::optional<std::string> encode_rewrite_rules(
    const std::vector<RewriteRule>& rules);
[[nodiscard]] std::optional<std::vector<RewriteRule>> decode_rewrite_rules(
    std::string_view encoded);

} // namespace mapp::proxy
