// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Engines/OpticalFeedback.h"
#include "Engines/SmoothEnvelope.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <type_traits>

namespace {
bool testFollowerExponentPairs() {
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    const auto& table = adic::EnvelopeExponent::prepare();
    for (int step = -270000; step <= 270000; step += 7) {
        const float a = static_cast<float>(step) / 2954.639404296875f;
        const float b = std::nextafter(-a, -std::numeric_limits<float>::infinity());
        std::array<float, 4> result;
        _mm_storeu_ps(result.data(), table.evaluatePair(_mm_setr_ps(a, b, 0.f, -0.f)));
        if (std::bit_cast<std::uint32_t>(result[0]) != std::bit_cast<std::uint32_t>(table.evaluate(a)) ||
            std::bit_cast<std::uint32_t>(result[1]) != std::bit_cast<std::uint32_t>(table.evaluate(b)))
            return false;
    }
#endif
    return true;
}

bool testPairedSmooth(double rate, bool useHold, bool independentControls) {
    std::array<adic::SmoothEnvelope, 2> scalar, paired;
    for (auto* lanes : {&scalar, &paired})
        for (auto& lane : *lanes)
            if (!lane.prepare(rate) || !lane.configure(-27.f, 4.f, 36.f, .08f, .24f))
                return false;
    for (int frame = 0; frame < 4097; ++frame) {
        if (frame == 1333 || frame == 1777) {
            for (std::size_t channel = 0; channel < 2; ++channel) {
                const bool softer = (frame == 1333) != (independentControls && channel == 1);
                for (auto* lane : {&scalar[channel], &paired[channel]}) {
                    if (!lane->configure(softer ? -12.f : -42.f, 6.f, softer ? 12.f : 42.f, .24f, .46f))
                        return false;
                    lane->setTransfer(softer ? 18.f : 2.f, softer ? .48f : .88f);
                }
            }
        }
        const float left = frame == 115 ? std::numeric_limits<float>::infinity()
                                       : static_cast<float>(.61 * std::sin(.037 * frame));
        const float right = frame == 2013 ? -0.f : static_cast<float>(.32 * std::cos(.123 * frame));
        const auto actual = useHold
            ? adic::SmoothEnvelope::stereoReduction(paired[0], paired[1], left, right)
            : adic::SmoothEnvelope::stereoGain(paired[0], paired[1], left, right);
        const std::array signal{left, right};
        for (std::size_t channel = 0; channel < signal.size(); ++channel) {
            const float expected = useHold ? scalar[channel].reductionDb(signal[channel])
                                           : scalar[channel].process(signal[channel]);
            if (std::bit_cast<std::uint32_t>(actual[channel]) != std::bit_cast<std::uint32_t>(expected))
                return false;
            if (useHold && scalar[channel].nextMix() != paired[channel].nextMix()) return false;
        }
    }
    return true;
}

bool testCommonKeyHistory(double rate) {
    adic::SmoothDetectorPair tested;
    std::array<adic::SmoothEnvelope, 2> reference;
    if (!tested.prepare(rate, 1)) return false;
    for (auto& channel : reference)
        if (!channel.prepare(rate)) return false;
    for (int frame = 0; frame < 8192; ++frame) {
        if (frame == 0 || frame == 571 || frame == 2841 || frame == 4013) {
            const bool moving = frame == 571 || frame == 4013;
            const auto threshold = moving ? -38.f : -21.f;
            const auto width = moving ? 12.f : 3.f;
            const auto mix = moving ? .48f : .84f;
            if (!tested.configure(threshold, 6.f, 24.f, .22f, .46f, width, mix, moving)) return false;
            for (auto& channel : reference) {
                if (!channel.configure(threshold, 6.f, 24.f, .22f, .46f, moving)) return false;
                channel.setTransfer(width, mix);
            }
        }
        if (frame == 3901) {
            tested.reset();
            for (auto& channel : reference) channel.reset();
        }
        const float left = static_cast<float>(.72 * std::sin(frame * .049));
        const float right = (frame >= 943 && frame < 1900) || (frame >= 6100 && frame < 6104)
                ? static_cast<float>(.11 * std::cos(frame * .031)) : left;
        const bool hold = frame % 859 < 431;
        const auto expected = hold ? adic::SmoothEnvelope::stereoReduction(reference[0], reference[1], left, right)
                                   : adic::SmoothEnvelope::stereoGain(reference[0], reference[1], left, right);
        const auto actual = hold ? tested.reduction(left, right) : tested.gain(left, right);
        for (std::size_t lane = 0; lane < 2; ++lane) {
            if (std::bit_cast<std::uint32_t>(actual[lane]) != std::bit_cast<std::uint32_t>(expected[lane]))
                return false;
            if (hold && tested.nextMix(lane) != reference[lane].nextMix()) return false;
        }
    }
    return true;
}

bool testLinkedOpticalDetector(double rate) {
    adic::OpticalFeedback direct, split, quiet;
    for (auto* detector : {&direct, &split, &quiet}) {
        if (!detector->prepare(rate) || !detector->configure(-24.f, 6.f, 42.f, .1f, .4f))
            return false;
    }
    bool observedSeparateDirectBranch = false;
    for (int i = 0; i < static_cast<int>(rate * .04); ++i) {
        const auto sample = static_cast<float>(.8 * std::sin(2000. * i / rate));
        const float primary = split.filterKey(sample);
        const float combined = split.gainFromLinked(std::abs(primary));
        if (combined != direct.process(sample)) return false;
        quiet.filterKey(0.f);
        const float independent = quiet.gainFromLinked(std::abs(primary));
        if (independent > combined + .0001f) observedSeparateDirectBranch = true;
    }
    return observedSeparateDirectBranch;
}

bool testAdaptiveRelease(double rate) {
    adic::SmoothEnvelope fixed, adaptive, low, lowNeighbour;
    for (auto* lane : {&fixed, &adaptive, &low, &lowNeighbour})
        if (!lane->prepare(rate)) return false;
    if (!fixed.configure(-30.f, 6.f, 42.f, .2f, .55f) ||
        !adaptive.configure(-30.f, 6.f, 42.f, .2f, .55f, true) ||
        !low.configure(-30.f, 6.f, 42.f, .2f, 0.f, true) ||
        !lowNeighbour.configure(-30.f, 6.f, 42.f, .2f, .02f, true)) return false;
    float largestDifference = 0.f;
    const auto frames = static_cast<int>(.16 * rate);
    for (int frame = 0; frame < frames; ++frame) {
        const float sample = frame < frames / 2 ? .75f : .07f;
        const auto manual = fixed.process(sample);
        const auto automatic = adaptive.process(sample);
        if (!std::isfinite(automatic) || low.process(sample) != lowNeighbour.process(sample)) return false;
        if (frame > frames / 2) largestDifference = std::max(largestDifference, std::abs(manual - automatic));
    }
    return largestDifference > .001f;
}

template <class Detector>
bool testTransfer(double rate) {
    Detector hard, soft, repeated;
    for (auto *detector : {&hard, &soft, &repeated}) {
        if (!detector->prepare(rate) || !detector->configure(-18.f, 4.f, 50.f, .12f, .35f)) return false;
    }
    if constexpr (std::is_same_v<Detector, adic::SmoothEnvelope>) {
        hard.setTransfer(0.f, 1.f);
        soft.setTransfer(24.f, 1.f);
        repeated.setTransfer(24.f, 1.f);
    } else {
        for (auto *detector : {&soft, &repeated})
            if (!detector->configure(-18.f, 4.f, 50.f, .12f, .35f, 24.f)) return false;
    }
    const auto muteReduction = [](Detector& detector) {
        if constexpr (std::is_same_v<Detector, adic::SmoothEnvelope>) detector.setTransfer(24.f, 0.f);
        else detector.setMix(0.f);
    };
    const int frameCount = static_cast<int>(rate * .1);
    const int change = frameCount / 2;
    bool hasSofterKnee = false;
    float lastGain = 0.f;
    for (int i = 0; i < frameCount; ++i) {
        if (i == change) muteReduction(soft);
        if (i >= change) muteReduction(repeated);
        const float sample = static_cast<float>(.10 * std::sin(2000. * i / rate));
        const float hardGain = hard.process(sample);
        lastGain = soft.process(sample);
        if (i < change && lastGain < hardGain - .01f) hasSofterKnee = true;
        if (lastGain != repeated.process(sample)) return false;
    }
    return hasSofterKnee && lastGain == 1.f;
}

template <class Detector>
bool exercise(double rate) {
    Detector tested, reference;
    if (tested.prepare(std::numeric_limits<double>::quiet_NaN())) return false;
    for (int factor : {2, 4, 8, 16, 32}) {
        if (!tested.prepare(rate * factor, factor) || !tested.configure(-12.f, 3.f, 50.f, .2f, .4f)) return false;
        for (int i = 0; i < 1403; ++i)
            if (!std::isfinite(tested.process(i % 17 == 0 ? -.8f : .3f))) return false;
    }
    if (!tested.prepare(rate) || !reference.prepare(rate)) return false;
    if (!tested.configure(-24.f, 4.f, 0.f, .2f, .3f)) return false;
    float zeroRangeGain = 1.f;
    for (int i = 0; i < 512; ++i) zeroRangeGain = tested.process(.8f);
    if constexpr (std::is_same_v<Detector, adic::OpticalFeedback>) {
        // The narrow contribution of the direct detector has an independent range.
        if (!(zeroRangeGain < 1.f && zeroRangeGain > .7f)) return false;
    } else if (zeroRangeGain != 1.f) return false;
    tested.reset();
    if (!tested.configure(-24.f, 4.f, 48.f, .03f, .3f) ||
        !reference.configure(-24.f, 4.f, 48.f, .03f, .3f)) return false;
    if (tested.configure(-24.f, 0.f, 48.f, .03f, .3f)) return false;
    float lowestGain = 1.f;
    for (int i = 0; i < static_cast<int>(rate * .06); ++i) {
        const float clean = i == 37 ? 0.f : static_cast<float>(.66 * std::sin(i * .08));
        const float input = i == 37 ? std::numeric_limits<float>::infinity() : clean;
        const float actual = tested.process(input);
        if (!std::isfinite(actual) || actual != reference.process(clean)) return false;
        lowestGain = std::min(lowestGain, actual);
    }
    tested.reset();
    reference.reset();
    return lowestGain < .8f && tested.process(.52f) == reference.process(.52f);
}
}
int main() {
    if (!testFollowerExponentPairs()) return 1;
    constexpr std::array rates{44100,48000,88200,96000,176400,192000,352800,384000,705600,768000};
    for (const int rate : rates) {
        for (const bool held : {false, true})
            for (const bool independent : {false, true})
                if (!testPairedSmooth(rate, held, independent)) {
                    std::cerr << "Smooth stereo regression at sample rate " << rate << '\n';
                    return 1;
                }
        if (!testAdaptiveRelease(rate) || !testCommonKeyHistory(rate) || !testLinkedOpticalDetector(rate) || !exercise<adic::OpticalFeedback>(rate) ||
            !exercise<adic::SmoothEnvelope>(rate) || !testTransfer<adic::SmoothEnvelope>(rate) ||
            !testTransfer<adic::OpticalFeedback>(rate)) {
            std::cerr << "Detector regression at sample rate " << rate << '\n';
            return 1;
        }
    }
    return 0;
}
