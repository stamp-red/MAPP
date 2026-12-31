#pragma once

#include <optional>

namespace mapp::cli {
// Return nullopt on invalid command syntax so the caller can print usage.
std::optional<int> history(int argc, char** argv);
} // namespace mapp::cli
