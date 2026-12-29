#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mapp {
inline constexpr std::string_view lines_profile = "lines-v1";

enum class Side { left, right };
enum class Ending { lf, crlf, none };
enum class Completion { exact, incomplete };
enum class Conclusion { agree, different, unknown };

struct OccurrenceId {
    Side side;
    std::size_t ordinal; // One-based within a single side of this result.
    bool operator==(const OccurrenceId&) const = default;
};

struct Occurrence {
    OccurrenceId id;
    std::size_t begin; // Half-open byte range excluding the line ending.
    std::size_t end;
    std::string text;
    Ending ending;
    bool operator==(const Occurrence&) const = default;
};

// Missing input is nullopt. An empty vector represents a present zero-byte input.
using Source = std::optional<std::vector<Occurrence>>;

struct ResultV1 {
    static constexpr unsigned version = 1;
    static constexpr auto profile = lines_profile;
    Source left;
    Source right;
    Completion completion = Completion::incomplete;
    Conclusion conclusion = Conclusion::unknown;
    std::optional<std::size_t> retained;
};

// Input has already passed UTF-8 validation. All returned strings own their bytes.
[[nodiscard]] Source locate_lines(Side side, std::optional<std::string_view> bytes);

// Throws std::invalid_argument for a noncanonical layout. Preserves missing input.
[[nodiscard]] std::optional<std::string> restore_lines(Side side, const Source& source);
} // namespace mapp
