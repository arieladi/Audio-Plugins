// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <vector>

namespace adi::mix::gate::detail {

// A changing hold length moves the left endpoint of the detector window.
// Expired interior peaks stay expired. The sample at the moving endpoint
// can still be read from the delay, including while the window grows.
class MovingPeakHold {
public:
    void prepare(std::uint32_t maximumWindow) {
        maximum_ = window_ = maximumWindow;
        const auto samples = std::bit_ceil(maximumWindow + 2u);
        history_.resize(samples);
        // Interior maxima have a falling and a non-falling sample between them.
        const auto peaks = std::bit_ceil(maximumWindow / 2u + 3u);
        peakTimes_.resize(peaks);
        sampleMask_ = samples - 1;
        peakMask_ = peaks - 1;
        reset();
    }

    void reset() noexcept {
        clock_ = written_ = first_ = count_ = 0;
        previous_ = 0;
        falling_ = false;
    }

    void setWindow(std::uint32_t length) noexcept {
        window_ = std::min(length, maximum_);
    }

    float push(float value) noexcept {
        while (count_ && clock_ - peakTimes_[first_] > window_) {
            first_ = (first_ + 1) & peakMask_;
            --count_;
        }
        const bool falling = value < previous_;
        if (falling && !falling_ && window_) {
            while (count_) {
                const auto last = (first_ + count_ - 1) & peakMask_;
                if (history_[peakTimes_[last] & sampleMask_] > previous_)
                    break;
                --count_;
            }
            peakTimes_[(first_ + count_) & peakMask_] = clock_ - 1;
            ++count_;
        }
        previous_ = value;
        falling_ = falling;
        history_[clock_ & sampleMask_] = value;
        const auto endpoint = written_ >= window_ ? history_[(clock_ - window_) & sampleMask_] : 0.f;
        written_ = std::min(written_ + 1, maximum_);
        ++clock_;
        const auto interior = count_ ? history_[peakTimes_[first_] & sampleMask_] : 0.f;
        return std::max({value, endpoint, interior});
    }

private:
    std::vector<float> history_;
    std::vector<std::uint32_t> peakTimes_;
    std::uint32_t maximum_{}, window_{}, sampleMask_{}, peakMask_{};
    std::uint32_t clock_{}, written_{}, first_{}, count_{};
    float previous_{};
    bool falling_{};
};

} // namespace adi::mix::gate::detail
