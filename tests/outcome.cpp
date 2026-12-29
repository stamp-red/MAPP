#include "mapp/outcome.hpp"

#include <iostream>

namespace {
using namespace mapp;

struct Case {
    Outcome outcome;
    int code;
    Completion completion = Completion::incomplete;
    Conclusion conclusion = Conclusion::unknown;
};

bool mappings() {
    const Case cases[]{
        {Decision::agree, 0, Completion::exact, Conclusion::agree},
        {Decision::different, 1, Completion::exact, Conclusion::different},
        {Decision::indeterminate, 3, Completion::exact},
        {Incomplete::missing_input, 3},
        {Incomplete::byte_limit, 3},
        {Incomplete::line_limit, 3},
        {Incomplete::cell_limit, 3},
        {Incomplete::cancelled, 3},
        {InputError::invalid_utf8, 2},
        {InputError::byte_limit, 3},
        {InputError::line_limit, 3},
        {InputError::read_failure, 4},
        {InvalidRequest::invocation, 2},
        {InvalidRequest::unsupported_profile, 2},
        {InvalidRequest::conflicting_assumptions, 2},
        {Failure::internal, 4},
        {Failure::storage, 4},
    };
    for (const auto& test : cases) {
        const auto info = describe(test.outcome);
        if (info.exit_code != test.code || info.completion != test.completion ||
            info.conclusion != test.conclusion || info.explanation.empty()) {
            return false;
        }
    }
    return lines_outcome(0, 0, 0) == Outcome{Decision::agree} &&
           lines_outcome(2, 2, 2) == Outcome{Decision::agree} &&
           lines_outcome(3, 2, 2) == Outcome{Decision::different} &&
           lines_outcome(2, 2, 1) == Outcome{Decision::different} &&
           lines_outcome(2, 1, 2) == Outcome{Failure::internal};
}

bool mixed() {
    const Outcome required[]{Decision::different, Incomplete::missing_input, Decision::different,
                             Decision::agree, Incomplete::cancelled};
    const auto report = summarize(required);
    if (report.overall != Outcome{Incomplete::missing_input} ||
        report.differences != std::vector<std::size_t>{0, 2} ||
        summarize({}).overall != Outcome{Incomplete::missing_input}) {
        return false;
    }
    const Outcome ranked[]{Decision::agree,       Decision::different,      Decision::indeterminate,
                           Incomplete::cancelled, InputError::invalid_utf8, Failure::storage};
    std::vector<Outcome> forward, reverse;
    for (auto outcome : ranked) {
        forward.push_back(outcome);
        reverse.insert(reverse.begin(), outcome);
        if (summarize(forward).overall != outcome || summarize(reverse).overall != outcome) {
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    if (!mappings() || !mixed()) {
        std::cerr << "Outcome mapping or mixed evidence summary failed\n";
        return 1;
    }
}
