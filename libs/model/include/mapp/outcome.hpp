#pragma once

#include "mapp/result.hpp"

#include <span>
#include <string_view>
#include <variant>
#include <vector>

namespace mapp {
enum class Incomplete { missing_input, byte_limit, line_limit, cell_limit, cancelled };
enum class InputError { invalid_utf8, byte_limit, line_limit, read_failure };
enum class InvalidRequest { invocation, unsupported_profile, conflicting_assumptions };
enum class Failure { internal, storage };
enum class Decision { agree, different, indeterminate };

using Outcome = std::variant<Incomplete, InputError, InvalidRequest, Failure, Decision>;

struct OutcomeInfo {
    Completion completion;
    Conclusion conclusion;
    int exit_code;
    std::string_view explanation;
};

[[nodiscard]] OutcomeInfo describe(Outcome outcome) noexcept;
[[nodiscard]] Outcome lines_outcome(std::size_t left, std::size_t right,
                                    std::size_t retained) noexcept;

struct Summary {
    Outcome overall;
    std::vector<std::size_t> differences; // Zero-based indices in the original observations.
};

// Every observation in the supplied span is required.
[[nodiscard]] Summary summarize(std::span<const Outcome> observations);
} // namespace mapp
