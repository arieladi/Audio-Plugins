// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "EnvelopeRamp.h"
#include "TriangularNoise.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace adic {

class MidiTrigger {
public:
    void noteOn() noexcept {
        if (notes < std::numeric_limits<std::uint32_t>::max()) ++notes;
    }
    void noteOff() noexcept { if (notes) --notes; }
    void clear() noexcept { notes = 0; }
    float level() const noexcept { return notes ? 1.f : 0.f; }
private:
    std::uint32_t notes = 0;
};

class TriggerRouter {
public:
    void reset() noexcept {
        selected = -1;
        requested = -1;
        remaining = 0;
        includeGeneratedFade = false;
        carrier = initialCarrier;
    }

    void select(int source, float rate, bool threeBands = false, bool beforeColourSplit = false) noexcept {
        if (source == requested && threeBands == broadband && beforeColourSplit == physical) return;
        const bool newSplit = selected < 0 || threeBands != broadband || beforeColourSplit != physical;
        requested = source;
        physical = beforeColourSplit;
        // A newly prepared coloured three-band split starts with its beat exciter.
        // Selecting the note source during playback connects the held-note gate.
        if (newSplit && beforeColourSplit && threeBands && source == 3) source = 2;
        const bool first = selected < 0;
        includeGeneratedFade = !first && (source >= 2 || selected >= 2 || (remaining && includeGeneratedFade));
        selected = source;
        broadband = threeBands;
        const int route = broadband && source >= 2 ? 2 : source;
        remaining = 0;
        for (int i = 0; i < 3; ++i) {
            auto& weight = weights[static_cast<std::size_t>(i)];
            weight.setFixed20ms(route == i + 1 ? 1.f : 0.f, rate, first);
            remaining = std::max(remaining, weight.remaining());
        }
        external.setFixed20ms(source == 0 ? 0.f : 1.f, rate, first);
        remaining = std::max(remaining, external.remaining());
    }
    bool uses(int source) const noexcept {
        if (broadband && source == 2)
            return selected != 3 && (selected == 2 || weights[1].remaining() > 0);
        if (broadband && source == 3) return selected == 3;
        return selected == source || (remaining && weights[static_cast<std::size_t>(source - 1)].remaining());
    }
    void route(const float*& l, const float*& r, float* clock, float note, float* mixL, float* mixR,
               int n, int tile = 256) noexcept {
        if (broadband) routeSources<true>(l, r, clock, note, mixL, mixR, n, tile);
        else routeSources<false>(l, r, clock, note, mixL, mixR, n, tile);
    }
private:
    template<bool useCarrier>
    void routeSources(const float*& l, const float*& r, float* clock, float note,
                      float* mixL, float* mixR, int n, int tile) noexcept {
        if (remaining && includeGeneratedFade) {
            const int moving = std::min(n, remaining);
            for (int i = 0; i < moving; ++i) {
                const float audio = weights[0].next();
                const float beat = weights[1].next();
                const float held = weights[2].next();
                float generated;
                if constexpr (useCarrier) {
                    // Both triggers share one exciter. The gate switches immediately;
                    // the exciter itself fades when entering or leaving an audio key.
                    const float gate = selected == 3 ? note : (beat ? clock[i] : 0.f);
                    generated = (gate * beat) * triangularNoise(carrier);
                } else generated = (beat ? clock[i] * beat : 0.f) + note * held;
                const float left = l ? l[i] : 0.f;
                const float right = r ? r[i] : left;
                // The strip separately fades the programme and its conditioned external tap.
                const float level = external.next();
                mixL[i] = level > 0.f ? (audio * left + generated) / level : 0.f;
                mixR[i] = level > 0.f ? (audio * right + generated) / level : 0.f;
            }
            remaining -= moving;
            if constexpr (useCarrier) {
                if (selected < 2 && moving < n) {
                    // A fade can end inside the last exciter tile. Its samples
                    // are silent in the mix, but the next gate resumes after them.
                    const int finish = std::min(n, (moving + tile - 1) / tile * tile);
                    for (int i = moving; i < finish; ++i) (void)triangularNoise(carrier);
                }
            }
            for (int i = moving; i < n; ++i) {
                if (selected >= 2) {
                    float value = selected == 2 ? clock[i] : note;
                    if constexpr (useCarrier) value *= triangularNoise(carrier);
                    mixL[i] = mixR[i] = value;
                }
                else {
                    mixL[i] = l ? l[i] : 0.f;
                    mixR[i] = r ? r[i] : mixL[i];
                }
            }
            l = mixL;
            r = mixR;
            return;
        }
        if (remaining) {
            for (auto& weight : weights) weight.elapsed += std::min(n, weight.remaining());
            external.elapsed += std::min(n, external.remaining());
            remaining = std::max(0, remaining - n);
        }
        if (selected >= 2) {
            if (selected == 3) std::fill_n(clock, n, note);
            if constexpr (useCarrier)
                for (int i = 0; i < n; ++i) clock[i] *= triangularNoise(carrier);
            l = r = clock;
        }
    }
    // One repeatable broadband trigger drives all three detector bands on the host clock.
    static constexpr std::uint32_t initialCarrier = 779u;
    std::uint32_t carrier = initialCarrier;
    std::array<EnvelopeRamp, 3> weights;
    EnvelopeRamp external;
    bool includeGeneratedFade = false, broadband = false, physical = false;
    int selected = -1, requested = -1, remaining = 0;
};

class TempoTrigger {
public:
    void reset() noexcept { phase = nextBeat = 0.; lastReportedBeat.reset(); }
    void begin(double sampleRate, double tempo, std::optional<double> quarterNote,
               int division, float periodScale, float length) noexcept {
        const float period = periodScale / static_cast<float>(1 << std::clamp(division, 0, 4));
        const float hz = ((1.f / 240.f) / period) * static_cast<float>(tempo);
        increment = static_cast<double>(hz) / sampleRate;
        beatsPerFrame = tempo / (60. * sampleRate);
        duty = .99f * length + .005f;
        const float edge = hz * .0002f;
        transition = std::min(1.f, edge * edge);
        if (quarterNote && std::isfinite(*quarterNote) && (!lastReportedBeat || *quarterNote != *lastReportedBeat)) {
            nextBeat = *quarterNote;
            lastReportedBeat = *quarterNote;
        }
        const double position = (static_cast<float>(nextBeat) * .25f) / period;
        if (std::isfinite(position)) phase = position - std::floor(position);
    }
    void render(float* out, int frames) noexcept {
        // Some hosts keep sending the same beat with transport stopped, while audio still runs.
        nextBeat += static_cast<double>(frames) * beatsPerFrame;
        const double falling = duty * static_cast<double>(1.f - transition);
        const double rising = duty + (1. - duty) * static_cast<double>(1.f - transition);
        for (int i = 0; i < frames; ++i) {
            const bool on = phase < duty;
            float level = on ? 1.f : 0.f;
            if (phase >= (on ? falling : rising) && transition > 0.f) {
                const float relative = static_cast<float>(on ? phase / duty : (phase - duty) / (1. - duty));
                if (relative > 1.f - transition) {
                    const float blend = (relative - (1.f - transition)) / transition;
                    level = on ? 1.f - blend : blend;
                }
            }
            out[i] = level;
            phase += increment;
            if (phase >= 1.) phase -= std::floor(phase);
        }
    }
private:
    std::optional<double> lastReportedBeat;
    double nextBeat = 0., beatsPerFrame = 0.;
    double phase = 0., increment = 0.;
    float duty = .5f, transition = 0.f;
};

struct TriggerBlock {
    TriggerRouter& router;
    TempoTrigger& pulse;
    float note;
    float* clock;
    float* mixL;
    float* mixR;
    int tile = 256;

    void render(const float*& l, const float*& r, int count) const noexcept {
        if (router.uses(2)) pulse.render(clock, count);
        router.route(l, r, clock, note, mixL, mixR, count, tile);
    }
};

} // namespace adic
