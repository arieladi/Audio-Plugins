// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <vector>

namespace adic {
class HostInputHistory {
public:
    void prepare(std::size_t capacity) {
        for (auto& lane : data) lane.resize(capacity);
        reset();
    }
    void reset() noexcept { write = valid = 0; }
    // Read every required tap before committing the current input. Samples later
    // in a block can already draw from its start, even when the block exceeds the ring.
    void read(const float* l, const float* r, std::size_t count, std::size_t delay, float* outL, float* outR) const noexcept {
        const auto size = data[0].size();
        const auto history = std::min(count, delay);
        const auto missing = std::min(history, delay - std::min(delay, valid));
        const auto pos = (write + size - delay + missing) % size;
        const auto first = std::min(history - missing, size - pos);
        const auto copy = [&](const float* input, const auto& ring, float* out) {
            std::fill_n(out, missing, 0.f);
            std::copy_n(ring.data() + pos, first, out + missing);
            std::copy_n(ring.data(), history - missing - first, out + missing + first);
            std::copy_n(input, count - history, out + history);
        };
        copy(l, data[0], outL);
        copy(r, data[1], outR);
    }
    void append(const float* l, const float* r, std::size_t count) noexcept {
        const auto size = data[0].size();
        if (count >= size) {
            std::copy_n(l + count - size, size, data[0].data());
            std::copy_n(r + count - size, size, data[1].data());
            write = 0;
            valid = size;
            return;
        }
        const auto first = std::min(count, size - write);
        std::copy_n(l, first, data[0].data() + write);
        std::copy_n(r, first, data[1].data() + write);
        if (first < count) {
            std::copy_n(l + first, count - first, data[0].data());
            std::copy_n(r + first, count - first, data[1].data());
        }
        write += count;
        if (write >= size) write -= size;
        valid = std::min(size, valid + count);
    }
private:
    std::array<std::vector<float>,2> data;
    std::size_t write{}, valid{};
};
}
