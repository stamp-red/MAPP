#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace mapp::har {
// Keep seconds separate so four-digit years and sub-millisecond precision both fit.
struct Instant {
    std::int64_t unix_seconds;
    unsigned nanoseconds;
    auto operator<=>(const Instant&) const = default;
};

struct StartTime {
    std::string source;
    Instant utc;
    int offset_minutes;
    unsigned fractional_digits;
    bool operator==(const StartTime&) const = default;
};
[[nodiscard]] std::optional<StartTime> parse_start_time(std::string_view source);

enum class Phase { blocked, dns, connect, ssl, send, wait, receive };
inline constexpr std::array<std::string_view, 7> phase_names{"blocked", "dns",  "connect", "ssl",
                                                             "send",    "wait", "receive"};

struct Timing {
    std::optional<StartTime> start{};
    std::array<std::optional<double>, phase_names.size()> phases_ms{};
    [[nodiscard]] std::optional<double> phase_ms(Phase phase) const {
        return phases_ms.at(static_cast<std::size_t>(phase));
    }
    // Unknown if an additive phase is missing. SSL is already included in connect.
    [[nodiscard]] std::optional<double> phase_total_ms() const noexcept;
    bool operator==(const Timing&) const = default;
};
} // namespace mapp::har
