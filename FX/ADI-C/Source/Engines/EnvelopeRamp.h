// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cmath>
#include <limits>

namespace adic {
// Smooth physical control values with a duration determined by the fraction of
// the full control range traversed. Repeated setters do not restart a ramp.
struct EnvelopeRamp {
    float target = 0, start = 0, increment = 0;
    int elapsed = 0, length = 0;
    int remaining() const noexcept { return length - elapsed; }
    float current() const noexcept {
        return remaining() ? start + static_cast<float>(elapsed) * increment : target;
    }
    void setFixed20ms(float value, float sampleRate, bool immediate) noexcept {
        if (immediate) { target = start = value; length = elapsed = 0; }
        else if (target != value) begin(value, sampleRate, 20.f);
    }
    void setFixed150ms(float value, float sampleRate, bool immediate) noexcept {
        set(value, std::numeric_limits<float>::infinity(), sampleRate, immediate);
    }
    void set(float value, float span, float sampleRate, bool immediate) noexcept {
        if (immediate) {
            target = start = value;
            length = elapsed = 0;
        } else if (value != target) {
            const float distance = value - current();
            const float shape = std::max(.3f - std::abs(distance) / span, 0.f);
            const float durationMs = (130.f * shape) * (shape * (100.f / 9.f)) + 20.f;
            begin(value, sampleRate, durationMs);
        }
    }
    float next() noexcept {
        if (remaining() == 0) return target;
        return static_cast<float>(start + static_cast<double>(elapsed++) * increment);
    }
private:
    void begin(float value, float sampleRate, float durationMs) noexcept {
        start = current();
        length = static_cast<int>((durationMs * sampleRate) * .001f);
        increment = (value - start) / static_cast<float>(length);
        elapsed = 0;
        target = value;
    }
};

// The control stream restarts its interpolation origin at each block or
// inner tile. A single origin for the entire ramp can alter the gain of
// this feedback detector even when two controls differ by only one ULP.
struct AnchoredControlRamp : EnvelopeRamp {
    int originFrame = 0;
    float origin = 0.f;
    void anchor() noexcept {
        originFrame = elapsed;
        origin = start + static_cast<float>(elapsed) * increment;
    }
    float next() noexcept {
        if (remaining() == 0) return target;
        const auto relative = elapsed++ - originFrame;
        return static_cast<float>(origin + static_cast<double>(relative) * increment);
    }
};
}
