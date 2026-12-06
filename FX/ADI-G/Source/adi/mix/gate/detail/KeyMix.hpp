// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>

namespace adi::mix::gate::detail {
struct KeyMix {
    float left{1.f}, right{1.f};
    bool linear = false;
    bool operator==(const KeyMix&) const = default;

    static KeyMix from(float balance, bool sum) noexcept {
        if (sum)
            return {(.5f - .5f * balance), (.5f + .5f * balance), true};
        return {1.f - std::max(balance, 0.f), 1.f + std::min(balance, 0.f), false};
    }
    float apply(float leftEnvelope, float rightEnvelope) const noexcept {
        const float a = left * leftEnvelope, b = right * rightEnvelope;
        return linear ? a + b : std::max(a, b);
    }
};
} // namespace adi::mix::gate::detail
