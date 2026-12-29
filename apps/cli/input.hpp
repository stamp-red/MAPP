#pragma once

#include "mapp/input.hpp"

#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace mapp::cli {
[[nodiscard]] inline ParsedInput read_lines(Side side, const std::filesystem::path& path,
                                            ComparisonLimits limits = {}) {
    std::error_code error;
    const auto status = std::filesystem::status(path, error);
    if (status.type() == std::filesystem::file_type::not_found) {
        return Source{};
    }
    if (error || !std::filesystem::is_regular_file(status)) {
        return InputFailure{InputError::read_failure, std::nullopt};
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return InputFailure{InputError::read_failure, std::nullopt};
    }
    std::array<char, 8192> block;
    std::string bytes;
    while (input) {
        input.read(block.data(), static_cast<std::streamsize>(block.size()));
        const auto count = static_cast<std::size_t>(input.gcount());
        if (count > limits.max_bytes - bytes.size()) {
            return InputFailure{InputError::byte_limit, std::nullopt};
        }
        bytes.append(block.data(), count);
    }
    if (input.bad() || !input.eof()) {
        return InputFailure{InputError::read_failure, std::nullopt};
    }
    return parse_lines(side, bytes, limits);
}
} // namespace mapp::cli
