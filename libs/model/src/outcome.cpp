#include "mapp/outcome.hpp"

namespace mapp {
namespace {
constexpr OutcomeInfo unresolved(int code, std::string_view explanation) {
    return {Completion::incomplete, Conclusion::unknown, code, explanation};
}

constexpr auto internal = unresolved(4, "An internal error stopped the comparison.");
constexpr auto storage = unresolved(4, "A storage operation failed.");
constexpr auto bytes = unresolved(3, "An input exceeds the byte limit.");
constexpr auto lines = unresolved(3, "An input exceeds the line limit.");

OutcomeInfo info(Decision decision) {
    switch (decision) {
    case Decision::agree:
        return {Completion::exact, Conclusion::agree, 0, "Required observations agree."};
    case Decision::different:
        return {Completion::exact, Conclusion::different, 1, "A required observation differs."};
    case Decision::indeterminate:
        return {Completion::exact, Conclusion::unknown, 3,
                "The computed bounds leave the answer open."};
    }
    return internal;
}

OutcomeInfo info(Incomplete reason) {
    switch (reason) {
    case Incomplete::missing_input:
        return unresolved(3, "Required input is missing.");
    case Incomplete::byte_limit:
        return bytes;
    case Incomplete::line_limit:
        return lines;
    case Incomplete::cell_limit:
        return unresolved(3, "The comparison exceeds the table cell limit.");
    case Incomplete::cancelled:
        return unresolved(3, "Comparison cancelled.");
    }
    return internal;
}

OutcomeInfo info(InputError error) {
    switch (error) {
    case InputError::invalid_utf8:
        return unresolved(2, "An input contains invalid UTF-8.");
    case InputError::byte_limit:
        return bytes;
    case InputError::line_limit:
        return lines;
    case InputError::read_failure:
        return unresolved(4, "Could not read the input file.");
    }
    return internal;
}

OutcomeInfo info(InvalidRequest reason) {
    switch (reason) {
    case InvalidRequest::invocation:
        return unresolved(2, "Check the command arguments.");
    case InvalidRequest::unsupported_profile:
        return unresolved(2, "The requested profile is unsupported.");
    case InvalidRequest::conflicting_assumptions:
        return unresolved(2, "The comparison assumptions conflict.");
    }
    return internal;
}

OutcomeInfo info(Failure reason) {
    return reason == Failure::storage ? storage : internal;
}

enum class Priority { agreement, difference, indeterminate, incomplete, invalid, failure };

Priority priority(OutcomeInfo outcome) {
    // Surface execution failures and invalid requests before evidence gaps.
    switch (outcome.exit_code) {
    case 0:
        return Priority::agreement;
    case 1:
        return Priority::difference;
    case 2:
        return Priority::invalid;
    case 3:
        return outcome.completion == Completion::exact ? Priority::indeterminate
                                                       : Priority::incomplete;
    default:
        return Priority::failure;
    }
}
} // namespace

OutcomeInfo describe(Outcome outcome) noexcept {
    return std::visit([](auto value) { return info(value); }, outcome);
}

Outcome lines_outcome(std::size_t left, std::size_t right, std::size_t retained) noexcept {
    if (retained > left || retained > right) {
        return Failure::internal;
    }
    return retained == left && retained == right ? Decision::agree : Decision::different;
}

Summary summarize(std::span<const Outcome> observations) {
    Summary result{Incomplete::missing_input, {}};
    if (observations.empty()) {
        return result;
    }
    result.overall = Decision::agree;
    auto highest = Priority::agreement;
    for (std::size_t i = 0; i < observations.size(); ++i) {
        const auto observation = describe(observations[i]);
        if (observation.conclusion == Conclusion::different) {
            result.differences.push_back(i);
        }
        if (const auto rank = priority(observation); rank > highest) {
            highest = rank;
            result.overall = observations[i];
        }
    }
    return result;
}
} // namespace mapp
