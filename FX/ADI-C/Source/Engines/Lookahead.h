// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/mix/compressor/detail/HoldPeak.hpp"
#include "LookaheadHistory.h"
#include "EnvelopeRamp.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>

namespace adic {
// Programme and key delays are in the detector's sample-rate domain. The host
// compensates the maximum delay even when the current lookahead is shorter.
class Lookahead {
public:
    bool prepare(double sampleRate, int qualityFactor = 1) {
        if (!std::isfinite(sampleRate) || sampleRate < 8000. || sampleRate > 768000. * 32.) return false;
        capacityRate = sampleRate;
        const auto size = static_cast<std::size_t>(std::ceil(sampleRate * .020)) + 1;
        for (auto &line : delay) line.prepare(size, 0.f);
        for (auto &lane : gain) lane.prepare(size);
        return activate(sampleRate, qualityFactor);
    }
    bool activate(double sampleRate, int qualityFactor = 1) noexcept {
        if (!std::isfinite(sampleRate) || sampleRate < 8000. || sampleRate > capacityRate ||
            qualityFactor < 1 || qualityFactor > 32 || (qualityFactor & (qualityFactor - 1)) != 0) return false;
        rate = static_cast<float>(sampleRate);
        detectorFramesPerInputFrame = qualityFactor;
        inputRate = static_cast<float>(sampleRate / qualityFactor);
        const auto activeCapacity = static_cast<std::size_t>(std::ceil(sampleRate * .020)) + 1;
        for (auto& line : delay) line.capacity = activeCapacity;
        maximum = -1;
        current = -1.f;
        reset();
        return configure(0, 0);
    }
    bool configure(int maximumMs, float requestedMs, bool immediate = true) noexcept {
        if (rate <= 0 || (maximumMs != 0 && maximumMs != 1 && maximumMs != 2 && maximumMs != 5 &&
            maximumMs != 10 && maximumMs != 20) || !std::isfinite(requestedMs) || requestedMs < 0.f) return false;
        const float effective = std::min(requestedMs, static_cast<float>(maximumMs));
        if (maximumMs == maximum && effective == current) return true;
        maximum = maximumMs;
        current = effective;
        // Programme and key taps occupy whole input frames. Gain smoothing
        // runs on the faster detector clock, even between those taps.
        programmeDelay = latencyFor(inputRate, maximumMs) * detectorFramesPerInputFrame;
        const int advance = static_cast<int>((static_cast<double>(effective) * .001) * inputRate) * detectorFramesPerInputFrame;
        keyDelay = std::max(0, programmeDelay - advance);
        const float widthMs = std::max(0.f, .5f * effective - .125f);
        for (auto &lane : gain) lane.configure(effective, rate, widthMs, immediate);
        return true;
    }
    void reset() noexcept {
        for (auto &line : delay) line.reset();
        for (auto &lane : gain) lane.reset();
        wetTail = 0;
    }
    static int latencyFor(double sampleRate, int maximumMs) noexcept {
        return static_cast<int>(static_cast<double>(static_cast<float>(sampleRate)) * (maximumMs * .001));
    }
    int latency() const noexcept { return programmeDelay; }
    int detectorDelay() const noexcept { return keyDelay; }
    void clearProgrammeTaps() noexcept {
        for (auto index : {0, 1, 4, 5}) delay[index].reset();
        wetTail = 0;
    }
    void rememberCleanInput(const float* l, const float* r, int count) noexcept {
        delay[0].append(l, static_cast<std::size_t>(count));
        delay[1].append(r, static_cast<std::size_t>(count));
    }
    void rememberUndelayed(const float* l, const float* r, const float* kl, const float* kr,
                           int count, bool coloured) noexcept {
        if (!coloured) rememberCleanInput(l, r, count);
        if (coloured || wetTail > 0) {
            delay[4].append(l, static_cast<std::size_t>(count));
            delay[5].append(r, static_cast<std::size_t>(count));
            if (coloured) wetTail = static_cast<int>(delay[4].capacity - 1);
            else if ((wetTail = std::max(0, wetTail - count)) == 0) {
                delay[4].reset();
                delay[5].reset();
            }
        }
        delay[2].append(kl, static_cast<std::size_t>(count));
        delay[3].append(kr, static_cast<std::size_t>(count));
    }
    void delayBlock(float *l, float *r, float *kl, float *kr, int n,
                    float *dryL = nullptr, float *dryR = nullptr, bool separateWet = false) noexcept {
        // The dry line is the programme history. A second pair holds coloured
        // input only while needed, including its tail after a routing change.
        const int parallelFrames = separateWet ? n : std::min(n, wetTail);
        for (int i = 0; i < parallelFrames; ++i) {
            const float cleanL = delay[0].exchange(separateWet ? dryL[i] : l[i], programmeDelay);
            const float cleanR = delay[1].exchange(separateWet ? dryR[i] : r[i], programmeDelay);
            const bool hasWet = delay[4].valid >= static_cast<std::size_t>(programmeDelay);
            const float wetL = delay[4].exchange(l[i], programmeDelay);
            const float wetR = delay[5].exchange(r[i], programmeDelay);
            l[i] = hasWet ? wetL : cleanL;
            r[i] = hasWet ? wetR : cleanR;
            if (dryL) { dryL[i] = cleanL; dryR[i] = cleanR; }
            kl[i] = delay[2].exchange(kl[i], keyDelay);
            kr[i] = delay[3].exchange(kr[i], keyDelay);
        }
        if (separateWet) wetTail = static_cast<int>(delay[4].capacity - 1);
        else if (wetTail > 0 && (wetTail -= parallelFrames) == 0) {
            delay[4].reset();
            delay[5].reset();
        }
        for (int i = parallelFrames; i < n; ++i) {
            l[i] = delay[0].exchange(l[i], programmeDelay);
            r[i] = delay[1].exchange(r[i], programmeDelay);
            kl[i] = delay[2].exchange(kl[i], keyDelay);
            kr[i] = delay[3].exchange(kr[i], keyDelay);
        }
        if (dryL) {
            std::copy(l + parallelFrames, l + n, dryL + parallelFrames);
            std::copy(r + parallelFrames, r + n, dryR + parallelFrames);
        }
    }
    float smoothGain(float linearGain, std::size_t channel) noexcept { return gain[channel].step(linearGain); }
    void beginGainSpan() noexcept {
        for (auto& lane : gain) lane.rampFrame = 0;
    }
    bool shaping() const noexcept { return current > 0.f || gain[0].holdMs.remaining() > 0; }
private:
    using History = LookaheadHistory;
    using Mean = LookaheadMean;
    struct Gain {
        adi::mix::compressor::detail::HoldPeak peak;
        AnchoredControlRamp holdMs, averageMs;
        unsigned rampFrame = 0;
        std::array<Mean, 2> means;
        float rate = 0.f, samplesPerMs = 0.f;
        bool averageEnabled = false;
        unsigned finalWindow = 0;
        void prepare(std::size_t n) {
            peak.prepare(static_cast<unsigned>(n - 1));
            peak.setWindow(0);
            holdMs = averageMs = {};
            averageEnabled = false;
            finalWindow = 0;
            for (auto &m : means) { m.history.prepare(n / 2 + 2, 1); m.width = 1; }
        }
        void reset() noexcept {
            peak.reset();
            holdMs.set(holdMs.target, 20.f, rate, true);
            peak.setWindow(finalWindow);
            averageMs.set(averageMs.target, 20.f, rate, true);
            for (auto &m : means) {
                m.reset();
                m.configure(widthFrames(averageMs.target));
            }
        }
        unsigned frames(float ms) const noexcept {
            return static_cast<unsigned>(static_cast<double>(rate * ms) * .001);
        }
        unsigned widthFrames(float milliseconds) const noexcept {
            return static_cast<unsigned>(samplesPerMs * milliseconds) + 1u;
        }
        void configure(float milliseconds, float sampleRate, float windowMs, bool immediate) noexcept {
            rate = sampleRate;
            samplesPerMs = static_cast<float>(static_cast<double>(rate) * .001);
            if (!holdMs.remaining() && holdMs.target == 0.f && milliseconds > 0.f) peak.reset();
            holdMs.set(milliseconds, 20.f, rate, immediate);
            finalWindow = frames(milliseconds);
            if (holdMs.remaining() == 0) peak.setWindow(finalWindow);
            rampFrame = 0;
            const bool enabled = windowMs > std::numeric_limits<float>::epsilon();
            if (enabled && !averageEnabled)
                for (auto& m : means) m.reset();
            averageMs.set(windowMs, 20.f, rate, immediate || !enabled || !averageEnabled);
            averageEnabled = enabled;
            if (averageMs.remaining() == 0)
                for (auto& m : means) m.configure(widthFrames(windowMs));
        }
        float step(float x) noexcept {
            if ((holdMs.remaining() || averageMs.remaining()) && (rampFrame++ & 255u) == 0u) {
                holdMs.anchor();
                averageMs.anchor();
            }
            if (holdMs.remaining()) {
                // Even the steepest ramp cannot move the left window edge backwards.
                peak.setWindow(frames(holdMs.next()));
                x = -peak.push(-x);
                if (!holdMs.remaining()) peak.setWindow(finalWindow);
            } else if (finalWindow) {
                x = -peak.push(-x);
            }
            if (!averageEnabled) return x;
            if (averageMs.remaining()) {
                const auto width = widthFrames(averageMs.next());
                for (auto& m : means) m.configure(width);
                const float result = means[1].step(means[0].step(x));
                if (!averageMs.remaining())
                    for (auto& m : means) m.configure(widthFrames(averageMs.target));
                return result;
            }
            return means[1].step(means[0].step(x));
        }
    };
    double capacityRate = 0;
    float rate = 0, inputRate = 0, current = -1;
    int detectorFramesPerInputFrame = 1;
    int maximum = -1, programmeDelay = 0, keyDelay = 0;
    std::array<History, 6> delay;
    int wetTail{};
    std::array<Gain, 2> gain;
};
}
