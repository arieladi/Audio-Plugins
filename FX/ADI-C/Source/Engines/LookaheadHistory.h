// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cstddef>
#include <memory>

namespace adic {
struct LookaheadHistory {
    std::unique_ptr<float[]> samples;
    std::size_t capacity = 0;
    std::size_t write = 0, valid = 0;
    float initial = 0;
    void prepare(std::size_t n, float fill) { samples = std::make_unique_for_overwrite<float[]>(n); capacity = n; initial = fill; reset(); }
    void reset() noexcept { write = valid = 0; }
    float past(std::size_t distance) const noexcept {
        if (distance > valid) return initial;
        return samples[write >= distance ? write - distance : capacity - (distance - write)];
    }
    void push(float v) noexcept {
        samples[write] = v;
        if (++write == capacity) write = 0;
        if (valid < capacity) ++valid;
    }
    void append(const float* source, std::size_t count) noexcept {
        if (count >= capacity) {
            std::copy_n(source + count - capacity, capacity, samples.get());
            write = 0;
            valid = capacity;
            return;
        }
        const auto first = std::min(count, capacity - write);
        std::copy_n(source, first, samples.get() + write);
        if (first != count) std::copy_n(source + first, count - first, samples.get());
        write += count;
        if (write >= capacity) write -= capacity;
        valid = std::min(capacity, valid + count);
    }
    float exchange(float v, std::size_t distance) noexcept {
        const float delayed = distance ? past(distance) : v;
        push(v);
        return delayed;
    }
};
struct LookaheadMean {
    LookaheadHistory history;
    std::size_t width = 1;
    double sum = 1.;
    void reset() noexcept { history.reset(); sum = history.initial * static_cast<double>(width); }
    void configure(std::size_t n) noexcept {
        if (width == n) return;
        if (!history.valid) { width = n; sum = history.initial * static_cast<double>(n); return; }
        if (n < width) {
            for (auto i = n + 1; i <= width; ++i) sum -= history.past(i);
        } else {
            for (auto i = width + 1; i <= n; ++i) sum += history.past(i);
        }
        width = n;
    }
    float step(float x) noexcept {
        const auto previous = history.exchange(x, width);
        if (width == 1) { sum = x; return x; }
        sum += x;
        sum -= previous;
        return static_cast<float>(sum / static_cast<double>(width));
    }
};
} // namespace adic
