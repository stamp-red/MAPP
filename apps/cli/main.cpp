#include "explain.hpp"
#include "history.hpp"
#include "input.hpp"
#include "json.hpp"
#include "proxy.hpp"
#include "mapp/lines.hpp"

#include <iostream>
#include <optional>
#include <string_view>
#include <utility>

namespace {
using namespace mapp;
using namespace std::string_view_literals;

constexpr auto usage =
    "Usage: mapp compare LEFT RIGHT [--profile lines-v1] [--format text|json] [--explain]\n"
    "       mapp profile describe lines-v1\n"
    "       mapp import FILE --policy review-v1 --project DB [--approve ORD METHOD LABEL BODY]...\n"
    "       mapp compare-saved DB LEFT_REV LEFT_ORD RIGHT_REV RIGHT_ORD\n"
    "BODY is approve, omit, redacted or truncated. No rows are approved by default.\n"
    "       mapp proxy ... (run 'mapp proxy' for proxy commands)\n"
    "JSON includes both input texts. Use --explain with text output only.\n";

int diagnostic(Outcome outcome, bool json, std::string_view side = {},
               std::optional<std::size_t> offset = {}) {
    const auto info = describe(outcome);
    if (json) {
        std::cerr << "{\"version\":1,\"exit\":" << info.exit_code << ",\"error\":";
        cli::quote(std::cerr, info.explanation);
        if (!side.empty()) {
            std::cerr << ",\"side\":\"" << side << '"';
        }
        if (offset) {
            std::cerr << ",\"offset\":" << *offset;
        }
        std::cerr << "}\n";
    } else {
        std::cerr << info.explanation;
        if (!side.empty()) {
            std::cerr << " (" << side << " input";
            if (offset) {
                std::cerr << ", byte " << *offset;
            }
            std::cerr << ')';
        }
        std::cerr << '\n';
        if (outcome == Outcome{InvalidRequest::invocation}) {
            std::cerr << usage;
        }
    }
    return info.exit_code;
}

int compare(const char* left, const char* right, bool json, bool explain) {
    auto before = cli::read_lines(Side::left, left);
    auto after = cli::read_lines(Side::right, right);
    const auto* a = std::get_if<InputFailure>(&before);
    const auto* b = std::get_if<InputFailure>(&after);
    if (a || b) {
        if (a && b) {
            const Outcome failures[]{a->reason, b->reason};
            if (summarize(failures).overall != failures[0]) {
                a = nullptr;
            }
        }
        const auto& failure = a ? *a : *b;
        return diagnostic(failure.reason, json, a ? "left" : "right", failure.offset);
    }

    ResultV1 result;
    result.left = std::get<Source>(std::move(before));
    result.right = std::get<Source>(std::move(after));
    const auto alignment = compare_lines(result.left, result.right);
    const auto* exact = std::get_if<ExactAlignment>(&alignment);
    Outcome outcome;
    if (exact) {
        result.retained = exact->choices.size();
        outcome = lines_outcome(result.left->size(), result.right->size(), *result.retained);
    } else {
        outcome = std::get<Incomplete>(alignment);
    }
    const auto info = describe(outcome);
    if (info.exit_code == 4) {
        return diagnostic(outcome, json);
    }
    result.completion = info.completion;
    result.conclusion = info.conclusion;
    if (json) {
        cli::write_json(std::cout, result);
    } else if (exact) {
        std::cout << (result.conclusion == Conclusion::agree ? "Agree" : "Different") << " under "
                  << result.profile << '\n'
                  << result.left->size() << (result.left->size() == 1 ? " line" : " lines")
                  << " before, " << result.right->size() << " after, " << *result.retained
                  << " retained\n";
        if (explain) {
            cli::write_explanation(std::cout, *exact);
        }
    } else {
        std::cout << "Incomplete under " << result.profile << "\n"
                  << info.explanation << " Conclusion unknown.\n";
    }
    return info.exit_code;
}

int run(int argc, char** argv, bool json) {
    if (argc >= 2 && (argv[1] == "import"sv || argv[1] == "compare-saved"sv)) {
        if (auto result = cli::history(argc, argv))
            return *result;
        return diagnostic(InvalidRequest::invocation, false);
    }
    if (argc == 2 && argv[1] == "--help"sv) {
        std::cout << usage;
        return 0;
    }
    if (argc == 4 && argv[1] == "profile"sv && argv[2] == "describe"sv) {
        if (argv[3] != lines_profile) {
            return diagnostic(InvalidRequest::unsupported_profile, false);
        }
        std::cout << lines_profile << " — " << describe_lines() << '\n';
        return 0;
    }
    if (argc < 4 || argv[1] != "compare"sv || std::string_view(argv[2]).starts_with("--") ||
        std::string_view(argv[3]).starts_with("--")) {
        return diagnostic(InvalidRequest::invocation, json);
    }
    bool explain = false, profile = false, format = false;
    for (int i = 4; i < argc; ++i) {
        const std::string_view option = argv[i];
        if (option == "--profile" && !profile && i + 1 < argc) {
            profile = true;
            if (argv[++i] != lines_profile) {
                return diagnostic(InvalidRequest::unsupported_profile, json);
            }
        } else if (option == "--format" && !format && i + 1 < argc) {
            format = true;
            const std::string_view value = argv[++i];
            if (value != "text" && value != "json") {
                return diagnostic(InvalidRequest::invocation, json);
            }
        } else if (option == "--explain" && !explain && !json) {
            explain = true;
        } else {
            return diagnostic(InvalidRequest::invocation, json);
        }
    }
    return compare(argv[2], argv[3], json, explain);
}
} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string_view(argv[1]) == "proxy")
        return mapp::cli::proxy_main(argc, argv);
    bool json = false;
    for (int i = 2; i + 1 < argc; ++i) {
        if (std::string_view(argv[i]) == "--format" && std::string_view(argv[i + 1]) == "json") {
            json = true;
        }
    }
    try {
        const auto code = run(argc, argv, json);
        return std::cout.flush() ? code : diagnostic(mapp::Failure::storage, json);
    } catch (const std::exception&) {
        return diagnostic(mapp::Failure::internal, json);
    }
}
