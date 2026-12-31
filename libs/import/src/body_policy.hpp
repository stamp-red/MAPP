#pragma once

#include "mapp/har.hpp"

namespace mapp::har::detail {
// Keep the same precedence for exported HAR text and saved application events.
inline BodyState reviewed_body(Permission permission, bool supplied, bool supported) {
    if (permission == Permission::redacted)
        return BodyState::removed;
    if (!supplied)
        return BodyState::unavailable;
    if (permission == Permission::omit)
        return BodyState::removed;
    if (!supported)
        return BodyState::unsupported;
    if (permission == Permission::truncated)
        return BodyState::truncated;
    return permission == Permission::approve ? BodyState::present : BodyState::unavailable;
}
} // namespace mapp::har::detail
