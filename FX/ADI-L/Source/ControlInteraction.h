#pragma once

#include <algorithm>
#include <cmath>

namespace adil
{
inline constexpr int wheelIdleMilliseconds = 500;

inline double wheelChange(double detents, double elapsedMilliseconds, bool fine) noexcept
{
    if (!std::isfinite(detents) || !std::isfinite(elapsedMilliseconds)) return 0.0;
    const auto acceleration = std::clamp(500.0 / std::max(20.0, elapsedMilliseconds), 1.0, 25.0);
    return detents * 0.002 * acceleration * (fine ? 0.125 : 1.0);
}
}
