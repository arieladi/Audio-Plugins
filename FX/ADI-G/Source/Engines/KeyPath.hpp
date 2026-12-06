// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <array>

namespace adi::mix::gate {
struct KeyPathControls {
    double highPassHz = 5, lowPassHz = 30000;
    double leftLevelDb = 0, rightLevelDb = 0;
    double leftMix = 0, rightMix = 0;
    bool expert = false;
    bool operator==(const KeyPathControls&) const = default;
};

// The source is the selected, already channel-encoded internal or external key.
// Detector outputs feed the style engine; its followers own detector mix/level.
// Audition taps are signed, post-filter and post-mix. In M/S they stay M/S.
class KeyPath final {
  public:
    bool prepare(double sampleRate) noexcept;
    void reset() noexcept;
    bool configure(const KeyPathControls&) noexcept;
    // Either output pair may be omitted. A missing source channel is silent.
    void process(const float* const* source, float* const* detectorKey,
                 float* const* audition, int frames) noexcept;
    static void encode(float left, float right, float& mid, float& side) noexcept;
    static void decode(float mid, float side, float& left, float& right) noexcept;

  private:
    struct Filter {
        double b0{}, b1{}, a1{}, a2{};
        struct State { double z1{}, z2{}; };
        std::array<std::array<State, 4>, 2> channels{};
        bool enabled = false;
        void set(double, double, bool, bool) noexcept;
        float tick(float x, std::size_t channel) noexcept;
    };
    Filter high, low;
    double rate{};
    KeyPathControls controls;
    std::array<std::array<float, 2>, 2> mixes{};
    std::array<float, 2> levels{1, 1};
};
} // namespace adi::mix::gate
