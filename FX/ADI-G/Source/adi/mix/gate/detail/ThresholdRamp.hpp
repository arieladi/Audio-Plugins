// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace adi::mix::gate::detail {
struct ThresholdRamp {
    float target = -30, base = -30, slope = 0;
    std::int32_t index = 0, length = 0;
    bool demanded = false;

    void settle(float value) noexcept {
        target = base = value;
        slope = 0;
        index = length = 0;
        demanded = false;
    }
    float current() const noexcept {
        return index < length ? static_cast<float>(index) * slope + base : target;
    }
    void admit(float value, float rate, float span = 120.f) noexcept {
        if (std::abs(value - target) <= std::numeric_limits<float>::epsilon())
            return;
        if (!demanded) {
            settle(value);
            return;
        }
        base = current();
        target = value;
        index = 0;
        const auto delta = target - base;
        const auto u = std::max(.3f - std::abs(delta) / span, 0.f);
        const auto ms = (130.f * u) * (u * 11.11111068725586f) + 20.f;
        length = static_cast<std::int32_t>((ms * rate) * .001f);
        slope = length > 0 ? delta / static_cast<float>(length) : 0;
    }
};
} // namespace adi::mix::gate::detail
