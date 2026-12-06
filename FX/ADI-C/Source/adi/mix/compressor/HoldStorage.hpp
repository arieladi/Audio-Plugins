// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

namespace adi::mix::compressor {

// Rate banks share one workspace. Only the active bank writes sample pages.
// Starting a new stream invalidates cursors without clearing the allocation.
class HoldStorage {
    static constexpr std::uint32_t width = 64;
    static constexpr auto invalid = std::numeric_limits<std::uint64_t>::max();
    struct Query {
        std::array<float,width> suffix{};
        std::uint64_t suffixBlock = invalid, firstMiddle = invalid, endMiddle = invalid;
        float middle = 0.f;
        void reset() noexcept { suffixBlock = firstMiddle = endMiddle = invalid; }
    };
    struct Lane {
        std::unique_ptr<float[]> samples;
        std::vector<float> maxima;
        std::uint32_t blocks{}, activeBlocks{}, leafCount{}, writeBlock{};
        std::uint64_t written{};
        float tailPeak{}, previous{}, initialPrevious{};
        Query own;
        std::array<float,width> shortPeaks{};
        std::array<std::uint64_t,width> shortPositions{};
        std::uint32_t shortWindow = width, shortHead = 0, shortCount = 0;
        void prepare(std::uint32_t maximum) {
            blocks = maximum / width + 3;
            activeBlocks = blocks;
            leafCount = std::bit_ceil(blocks);
            samples = std::make_unique_for_overwrite<float[]>(static_cast<std::size_t>(blocks) * width);
            maxima.assign(static_cast<std::size_t>(leafCount) * 2, 0.f);
            reset();
        }
        void reset() noexcept {
            written = writeBlock = 0; tailPeak = 0.f; own.reset(); shortWindow = width;
            previous = initialPrevious = std::numeric_limits<float>::lowest();
        }
        void publish(std::uint32_t slot, float peak) noexcept {
            auto i = leafCount + slot;
            maxima[i] = peak;
            while ((i /= 2) != 0) {
                const float joined = std::max(maxima[2*i], maxima[2*i+1]);
                if (maxima[i] == joined) break;
                maxima[i] = joined;
            }
        }
        void append(float v, float candidate) noexcept {
            const auto offset = static_cast<std::uint32_t>(written % width);
            if (!offset) {
                if (written && ++writeBlock == activeBlocks) writeBlock = 0;
                tailPeak = candidate;
            } else tailPeak = std::max(tailPeak, candidate);
            samples[static_cast<std::size_t>(writeBlock)*width + offset] = v;
            ++written;
            if (offset == width - 1) publish(writeBlock, tailPeak);
        }
        float treeRange(std::uint32_t i, std::uint32_t end) const noexcept {
            float best = std::numeric_limits<float>::lowest();
            for (i += leafCount, end += leafCount; i < end; i /= 2, end /= 2) {
                if (i & 1) best = std::max(best, maxima[i++]);
                if (end & 1) best = std::max(best, maxima[--end]);
            }
            return best;
        }
        const float *block(std::uint64_t absolute) const noexcept {
            return samples.get() + (absolute % activeBlocks)*width;
        }
        float raw(std::uint64_t frame) const noexcept { return block(frame / width)[frame % width]; }
        template<bool rising>
        float selected(const float* page, std::uint64_t index, float prior) const noexcept {
            if constexpr (rising) {
                const auto preceding = index ? page[index - 1] : prior;
                return page[index] >= preceding ? page[index] : std::numeric_limits<float>::lowest();
            } else {
                return page[index];
            }
        }
        template<bool rising>
        float precedingPage(std::uint64_t page) const noexcept {
            if constexpr (rising) return page ? raw(page * width - 1) : initialPrevious;
            else return 0.f;
        }
        template<bool rising>
        float partial(std::uint64_t page, std::uint64_t first, std::uint64_t last) const noexcept {
            const float* values = block(page);
            if constexpr (rising) {
                const float prior = precedingPage<true>(page);
                float result = std::numeric_limits<float>::lowest();
                for (auto i = first; i <= last; ++i) result = std::max(result, selected<true>(values, i, prior));
                return result;
            } else {
                return *std::max_element(values + first, values + last + 1);
            }
        }
        template<bool rising>
        float shortMaximum(std::uint64_t first, std::uint64_t last, std::uint32_t window, float v) noexcept {
            auto add = [&](std::uint64_t at, float value) {
                while (shortCount && shortPeaks[(shortHead + shortCount - 1) % width] <= value) --shortCount;
                const auto tail = (shortHead + shortCount++) % width;
                shortPeaks[tail] = value;
                shortPositions[tail] = at;
            };
            const auto mode = window + (rising ? width + 1 : 0);
            if (shortWindow != mode) {
                shortWindow = mode;
                shortHead = shortCount = 0;
                for (auto i = first; i < last; ++i) {
                    const auto page = i / width;
                    add(i, selected<rising>(block(page), i % width, precedingPage<rising>(page)));
                }
            } else if (shortCount && shortPositions[shortHead] < first) {
                shortHead = (shortHead + 1) % width;
                --shortCount;
            }
            add(last, v);
            return shortPeaks[shortHead];
        }
        // The inclusive endpoints must belong to the retained stream.
        template<bool rising>
        float range(std::uint64_t first, std::uint64_t last, Query &q) const noexcept {
            const auto firstBlock = first / width, finalBlock = last / width;
            const auto firstOffset = first % width, finalOffset = last % width;
            if (firstBlock == finalBlock) {
                if (firstOffset == 0 && last + 1 == written) {
                    if constexpr (rising) return tailPeak;
                    else return std::max(tailPeak, block(firstBlock)[0]);
                }
                return partial<rising>(firstBlock, firstOffset, finalOffset);
            }
            const auto suffixKey = firstBlock * 2 + (rising ? 1 : 0);
            if (q.suffixBlock != suffixKey) {
                const auto *p = block(firstBlock);
                const float prior = precedingPage<rising>(firstBlock);
                q.suffix.back() = selected<rising>(p, width - 1, prior);
                for (auto i = width-1; i > 0; --i)
                    q.suffix[i-1] = std::max(selected<rising>(p, i-1, prior), q.suffix[i]);
                q.suffixBlock = suffixKey;
            }
            float best = q.suffix[firstOffset];
            if (last + 1 == written) best = std::max(best, tailPeak);
            else {
                best = std::max(best, partial<rising>(finalBlock, 0, finalOffset));
            }
            if (firstBlock + 1 == finalBlock) return best;
            if (q.firstMiddle != firstBlock + 1 || q.endMiddle != finalBlock) {
                q.firstMiddle = firstBlock + 1;
                q.endMiddle = finalBlock;
                const auto i = static_cast<std::uint32_t>(q.firstMiddle % activeBlocks);
                const auto end = static_cast<std::uint32_t>(finalBlock % activeBlocks);
                q.middle = i < end ? treeRange(i, end) : std::max(treeRange(i, activeBlocks), treeRange(0, end));
            }
            return std::max(best, q.middle);
        }
    };
public:
    [[nodiscard]] bool prepare(double maximumRate, float maximumMs = 500.f, unsigned channels = 2) noexcept {
        if (!std::isfinite(maximumRate) || maximumRate < 8000. || maximumRate > 24576000. ||
            !std::isfinite(maximumMs) || maximumMs <= 0.f || maximumMs > 500.f ||
            channels < 1 || channels > lanes.size()) return false;
        const auto count = static_cast<std::uint32_t>(std::ceil(maximumRate * maximumMs * .001));
        try {
            std::array<Lane,2> prepared;
            for (unsigned channel = 0; channel < channels; ++channel) prepared[channel].prepare(count);
            lanes.swap(prepared);
        } catch (...) { return false; }
        capacity = count;
        owner = nullptr;
        return true;
    }
    [[nodiscard]] std::uint32_t maximumFrames() const noexcept { return capacity; }
    [[nodiscard]] std::size_t allocatedBytes() const noexcept {
        std::size_t total = 0;
        for (const auto &lane : lanes)
            total += (static_cast<std::size_t>(lane.blocks)*width + lane.maxima.size()) * sizeof(float);
        return total;
    }
    void activate(const void *bank, std::uint64_t generation, std::uint32_t bankCapacity = 0) noexcept {
        const auto blocks = (bankCapacity ? std::min(bankCapacity, capacity) : capacity) / width + 3;
        if (bank == owner && generation == epoch && lanes[0].activeBlocks == blocks) return;
        owner = bank;
        epoch = generation;
        for (auto &lane : lanes) {
            lane.activeBlocks = blocks;
            lane.reset();
        }
        split = 0;
        sharedPrefix.reset();
    }
    // The previous left history remains readable, including when the hold
    // duration increases during an unlink. No samples are copied at the edit.
    void unlink() noexcept {
        split = lanes[0].written;
        lanes[1].reset();
        lanes[1].previous = lanes[1].initialPrevious = lanes[0].previous;
        sharedPrefix.reset();
    }
    enum class Prehistory { FirstSample, Zero };
    template<Prehistory beforeStart = Prehistory::FirstSample>
    float delayed(std::size_t channel, std::uint32_t delay) const noexcept {
        const auto &lane = lanes[channel];
        if (!lane.written && (!channel || !split)) return 0.f;
        if (lane.written > delay) {
            const auto frame = lane.written - 1 - delay;
            return lane.block(frame / width)[frame % width];
        }
        const auto beforeSplit = static_cast<std::uint64_t>(delay) + 1 - lane.written;
        if (channel == 0 || beforeSplit > split) {
            if constexpr (beforeStart == Prehistory::Zero) return 0.f;
            else return (channel && split ? lanes[0] : lane).raw(0);
        }
        const auto frame = split - beforeSplit;
        return lanes[0].block(frame / width)[frame % width];
    }
    float push(std::size_t channel, float value, std::uint32_t window) noexcept {
        auto &lane = lanes[channel];
        lane.append(value, value);
        return peak<false>(channel, window, value);
    }
    // With a closed window only the raw values can be revisited. Keep those in
    // the ring in contiguous runs, without maintaining peak queues or the tree.
    void remember(std::size_t channel, std::span<const float> values) noexcept {
        if (values.empty()) return;
        auto& lane = lanes[channel];
        const auto offset = static_cast<std::uint32_t>(lane.written % width);
        auto page = lane.writeBlock;
        if (offset == 0 && lane.written && ++page == lane.activeBlocks) page = 0;
        std::size_t index = static_cast<std::size_t>(page) * width + offset;
        const auto capacityFrames = static_cast<std::size_t>(lane.activeBlocks) * width;
        const float last = values.back();
        lane.written += values.size();
        while (!values.empty()) {
            const auto count = std::min(values.size(), capacityFrames - index);
            std::copy_n(values.data(), count, lane.samples.get() + index);
            lane.writeBlock = static_cast<std::uint32_t>((index + count - 1) / width);
            values = values.subspan(count);
            index = 0;
        }
        lane.previous = lane.tailPeak = last;
        lane.shortWindow = width;
        lane.own.reset();
    }
    // A growing reduction window sees both endpoints and the unexpired crests
    // of the stream. A sample on a falling slope is eligible only while it
    // coincides with the current read boundary.
    template<Prehistory beforeStart = Prehistory::FirstSample>
    float pushReduction(std::size_t channel, float value, std::uint32_t retained, std::uint32_t requested) noexcept {
        auto& lane = lanes[channel];
        const float candidate = value >= lane.previous ? value : std::numeric_limits<float>::lowest();
        lane.previous = value;
        lane.append(value, candidate);
        if (!requested) { lane.shortWindow = width; return value; }
        if (retained == requested) return std::max(value, peak<false>(channel, retained, value));
        const auto inside = peak<true>(channel, retained, candidate);
        return std::max(std::max(delayed<beforeStart>(channel, requested), value), inside);
    }
private:
    template<bool rising>
    float peak(std::size_t channel, std::uint32_t window, float value) noexcept {
        auto& lane = lanes[channel];
        if (!window) { lane.shortWindow = width; return value; }
        const auto last = lane.written - 1;
        const auto first = last > window ? last - window : 0;
        float peak;
        if (window < width) peak = lane.shortMaximum<rising>(first, last, window, value);
        else {
            lane.shortWindow = width;
            peak = lane.range<rising>(first, last, lane.own);
        }
        if (channel && last < window && split) {
            const auto missing = window - last;
            const auto begin = split > missing ? split - missing : 0;
            peak = std::max(peak, lanes[0].range<rising>(begin, split-1, sharedPrefix));
        }
        return peak;
    }
    std::array<Lane,2> lanes;
    Query sharedPrefix;
    const void *owner = nullptr;
    std::uint64_t epoch{}, split{};
    std::uint32_t capacity{};
};
}
