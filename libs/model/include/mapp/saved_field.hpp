#pragma once

#include <cstddef>
#include <string>

namespace mapp::har {
// Shared saved observations retain their original one-based array positions.
enum class FieldState { missing, removed, present };
struct Field {
    std::size_t position;
    std::string name;
    FieldState state;
    std::string value;
    bool operator==(const Field&) const = default;
};
} // namespace mapp::har
