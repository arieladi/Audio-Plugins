#pragma once

#include "../../helpers.hpp"

#include <algorithm>
#include <cmath>

namespace zldsp::filter {
    // A manual band's three controls have independent trajectories. Small edits
    // move gently; large edits reach their destination more quickly.
    class ManualBandRamp {
    public:
        static constexpr bool supports(FilterType shape, size_t order) {
            return order == 2 && (shape == kPeak || shape == kLowShelf || shape == kHighShelf || shape == kHighPass);
        }

        void start(const FilterParameters& current) {
            current_ = target_ = current;
            frequency_.reset(std::log2(current.freq));
            gain_.reset(current.gain);
            quality_.reset(current.q);
        }

        void setTarget(const FilterParameters& parameters, double sampleRate) {
            if (parameters.freq != target_.freq)
                frequency_.retarget(std::log2(parameters.freq), 4.5, sampleRate);
            if (parameters.gain != target_.gain)
                gain_.retarget(parameters.gain, 18.0, sampleRate);
            if (parameters.q != target_.q) {
                // Cut sections store prototype Q; slew distance is in the
                // same control units the user and host edit.
                const double span = parameters.filter_type == kHighPass ? 12.0 / std::numbers::sqrt2 : 12.0;
                quality_.retarget(parameters.q, span, sampleRate);
            }
            target_ = parameters;
        }

        void advance(int frames) {
            if (frequency_.remaining != 0) {
                frequency_.advance(frames);
                current_.freq = frequency_.remaining == 0 ? target_.freq : std::exp2(frequency_.value);
            }
            gain_.advance(frames);
            current_.gain = gain_.value;
            quality_.advance(frames);
            current_.q = quality_.value;
        }

        bool moving() const { return frequency_.remaining || gain_.remaining || quality_.remaining; }
        const FilterParameters& current() const { return current_; }
        const FilterParameters& target() const { return target_; }

    private:
        struct Axis {
            void reset(double initial) {
                value = destination = initial;
                remaining = 0;
            }

            void retarget(double next, double span, double sampleRate) {
                destination = next;
                const double delta = next - value;
                if (delta == 0.0) {
                    remaining = 0;
                    return;
                }
                const double distance = std::max(0.0, 1.0 - std::abs(delta) / span);
                remaining = std::max(1, static_cast<int>(sampleRate * (0.020 + 0.130 * distance * distance)));
                increment = delta / static_cast<double>(remaining);
            }

            void advance(int frames) {
                if (remaining == 0)
                    return;
                if (frames >= remaining) {
                    value = destination;
                    remaining = 0;
                } else {
                    value += increment * frames;
                    remaining -= frames;
                }
            }

            double value{}, destination{}, increment{};
            int remaining{};
        };

        Axis frequency_, gain_, quality_;
        FilterParameters current_{}, target_{};
    };
}
