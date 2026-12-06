// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <cstdint>

namespace adic {
inline float triangularNoise(std::uint32_t& state) noexcept {
    const auto uniform = [&state] {
        state = state * 1103515245u + 12345u;
        return static_cast<float>(state & 0x7fffffffu) * 0x1p-31f;
    };
    const float first = uniform() - .5f;
    return (first + uniform()) - .5f;
}
}
