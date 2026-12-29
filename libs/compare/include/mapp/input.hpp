#pragma once

#include "mapp/alignment.hpp"

#include <cstddef>
#include <optional>
#include <string_view>
#include <variant>

namespace mapp {
struct InputFailure {
    InputError reason;
    std::optional<std::size_t> offset; // Start of the first invalid sequence, in bytes.
    bool operator==(const InputFailure&) const = default;
};

// A null Source means missing input. Failed validation never returns partial lines.
using ParsedInput = std::variant<Source, InputFailure>;
[[nodiscard]] ParsedInput parse_lines(Side side, std::string_view bytes,
                                      ComparisonLimits limits = {});
} // namespace mapp
