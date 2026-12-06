// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "../CleanStrip.h"
#include "HostInputHistory.h"
#include "TriggerKey.h"
#include "../adi/mix/filters/FiniteInput.hpp"
#include "../../../ADI-L/Source/Dsp/Multirate.h"
#include <array>
#include <algorithm>
#include <vector>

namespace adic {

// Interpolate before detection, apply the envelope on the same clock as the
// programme, and decimate after gain. The 1x path uses the original strip.
class QualityStrip {
public:
    bool prepare(double rate, int block, const CleanStripSettings& settings, int quality) {
        if (!std::isfinite(rate) || rate < 8000. || rate > 768000. ||
            block < 1 || block > 4096 || quality < 0 || quality >= int(banks.size())) return false;
        if (!threeBandHistory.prepare(rate * 32.) || !lookaheadStorage.prepare(rate * 32.) ||
            !masteringPeaks.prepare(rate * 32., 10.f) || !colourHistory.prepare(rate * 32., 10.f) || !keyMonitor.prepare(rate)) return false;
        hostRate = static_cast<float>(rate);
        largestConverterDelay = 0;
        maximumFrames = block;
        for (std::size_t i = 0; i < banks.size(); ++i) {
            auto& bank = banks[i];
            const int factor = 1 << i;
            bank.chunk = std::min(block, 4096 / factor);
            const int innerFrames = bank.chunk * factor;
            if (!bank.strip.prepare(rate * factor, innerFrames, settings, factor,
                                    &threeBandHistory.hold.fullBandStorage(), &lookaheadStorage,
                                    &masteringPeaks, &keyMonitor, &threeBandHistory, &colourHistory, factor > 1)) return false;
            if (factor > 1) {
                bank.programme.prepare(rate, 2, bank.chunk, factor);
                bank.key.prepare(rate, 2, bank.chunk, factor);
                bank.difference.prepare(rate, 2, bank.chunk, factor);
                bank.bandDry.prepare(rate, 2, bank.chunk, factor);
                // Each symmetric stage contributes at most twice its group delay of
                // input memory. The reported round-trip latency already includes both halves.
                bank.dryPrimeFrames = bank.bandDry.getLatencySamples() + 1;
                bank.phaseHistory.prepare(static_cast<std::size_t>(bank.dryPrimeFrames * factor));
                bank.programme.prepareInputCheckpoint();
                largestConverterDelay = std::max(largestConverterDelay, bank.programme.getLatencySamples());
            }
        }
        const auto hostCapacity = static_cast<std::size_t>(Lookahead::latencyFor(rate, 20) + largestConverterDelay + 2);
        programmeHistory.prepare(hostCapacity);
        rawHistory.prepare(hostCapacity);
        detectorHistory.prepare(hostCapacity);
        for (auto* scratch : {&dryBlock, &delayedMain, &detectorMain, &delayedKey, &monitorBlock, &differenceBlock})
            for (auto& channel : *scratch) channel.resize(static_cast<std::size_t>(block));
        active = quality;
        banks[static_cast<std::size_t>(active)].strip.activateDelay();
        external = settings.external;
        separateKey = false;
        reset();
        return configure(settings, quality);
    }

    bool configure(const CleanStripSettings& settings, int quality) noexcept {
        if (quality < 0 || quality >= int(banks.size())) return false;
        auto& next = banks[static_cast<std::size_t>(quality)];
        const bool nextHostTaps = !settings.colourBefore || settings.colour == ColourMode::Off;
        if (active != quality || hostTaps != nextHostTaps) {
            next.strip.activateDelay();
            active = quality;
            reset();
        }
        const bool leavingSettledDifference = running && differenceAudition
            && !settings.auditionDelta && differenceBlend.remaining() == 0;
        if (!next.strip.configure(settings, leavingSettledDifference)) return false;
        // The feedback detector is sensitive to the rounding of the base-rate M/S
        // transform. Its key therefore needs its own interpolation history.
        const bool needsConditioning = settings.style == StripStyle::Valve || settings.external ||
                settings.autoThreshold || settings.inputLevel != 1.f ||
                settings.inputBalance != 0.f || settings.keyGainDb != 0.f ||
                std::any_of(settings.keyFilters.bands.begin(), settings.keyFilters.bands.end(),
                            [](const auto &band) { return band.enabled; });
        // A pre-compression circuit produces its internal detector signal at
        // the oversampled rate. An external sidechain keeps its own converter.
        hostTaps = nextHostTaps;
        const bool preColour = !hostTaps;
        const bool nextKeyAudition = settings.auditionKey && !settings.auditionDelta;
        if (running && keyAudition && !nextKeyAudition && keyBlend.remaining() == 0) {
            // The outgoing listen signal still needs its live interpolation tail.
            // With a running crossover, its input history lives on the programme converter.
            if (active && next.sharedInput && !next.key.synchronizeStateFrom(next.programme, false))
                return false;
            if (active && programmeParked && !next.programme.checkpointInput(true)) return false;
            programmeParked = false;
            programmeHistory.reset();
            if (!hostTaps) next.strip.clearProgrammeTaps();
            dryRefill = latency();
            keyTail = std::max(keyTail, dryRefill + 2 * next.programme.getLatencySamples() + 2);
        }
        keyAudition = nextKeyAudition;
        keyBlend.setFixed20ms(keyAudition ? 1.f : 0.f, hostRate, !running || settings.auditionDelta);
        if (leavingSettledDifference) dryRefill = latency();
        differenceAudition = settings.auditionDelta;
        differenceBlend.setFixed20ms(differenceAudition ? 1.f : 0.f, hostRate, !running);
        colourKey = preColour && needsConditioning;
        programmeFrames = hostTaps ? next.strip.latency() / (1 << active) : 0;
        keyFrames = hostTaps ? next.strip.detectorLatency() / (1 << active) : 0;
        const bool conditioned = (hostTaps && needsConditioning) || keyFrames != programmeFrames;
        if (preColour) keyTail = 0;
        if (active != 0 || hostTaps) {
            if (external != settings.external && next.strip.sourceTransitionFrames() == 0) {
                if (active) next.key.reset();
                keyTail = 0;
            } else if (conditioned && !separateKey && keyTail == 0) {
                if (active && !next.key.synchronizeStateFrom(next.programme, false)) return false;
            } else if (!conditioned && separateKey && !preColour) {
                // Preserve the finite interpolation tail before sharing the programme again.
                keyTail = std::max(next.strip.sourceTransitionFrames(), next.strip.keyLevelTransitionFrames()) +
                          keyFrames + 2 * next.programme.getLatencySamples() + 4;
            }
        }
        separateKey = conditioned;
        external = settings.external;
        return true;
    }
    int converterLatency(std::size_t i) const noexcept { return banks[i].programme.getLatencySamples(); }
    int latency() const noexcept {
        const auto& bank = banks[static_cast<std::size_t>(active)];
        return bank.programme.getLatencySamples() + bank.strip.latency() / (1 << active);
    }
    bool physicalTriggerClock() const noexcept { return !hostTaps; }
    int triggerRateFactor() const noexcept { return hostTaps ? 1 : 1 << active; }
    int triggerTile() const noexcept { return hostTaps ? 256 >> active : 256; }
    void reset() noexcept {
        auto& bank = banks[static_cast<std::size_t>(active)];
        bank.strip.reset();
        if (active) { bank.programme.reset(); bank.key.reset(); bank.difference.reset(); bank.bandDry.reset(); }
        bank.phaseHistory.reset();
        bank.bandDryWarm = false;
        keyTail = 0;
        programmeHistory.reset();
        rawHistory.reset();
        detectorHistory.reset();
        running = programmeParked = false;
        dryRefill = 0;
        keyBlend.setFixed20ms(keyAudition ? 1.f : 0.f, hostRate, true);
        differenceBlend.setFixed20ms(differenceAudition ? 1.f : 0.f, hostRate, true);
    }
    bool process(float* l, float* r, const float* keyL, const float* keyR, int n,
                 float* meterKey, float* meterGain, float* bypassL = nullptr, float* bypassR = nullptr,
                 const TriggerBlock* trigger = nullptr) noexcept {
        if (n < 0 || n > maximumFrames) return false;
        auto& bank = banks[static_cast<std::size_t>(active)];
        if (!n) return true;
        const int keyFramesLeft = keyBlend.remaining();
        const int differenceFramesLeft = differenceBlend.remaining();
        const int frames = differenceFramesLeft && (!keyFramesLeft || differenceFramesLeft < keyFramesLeft)
            ? differenceFramesLeft : keyFramesLeft;
        if (frames > 0 && frames < n) {
            const int tile = 256 >> active;
            const int boundary = (frames + tile - 1) / tile * tile;
            if (boundary < n) {
                const auto offset = [boundary](auto* p) { return p ? p + boundary : nullptr; };
                return process(l, r, keyL, keyR, boundary, meterKey, meterGain, bypassL, bypassR, trigger) &&
                       process(l + boundary, r + boundary, offset(keyL), offset(keyR), n - boundary,
                               offset(meterKey), offset(meterGain), offset(bypassL), offset(bypassR), trigger);
            }
        }
        running = true;
        const bool difference = differenceAudition || differenceBlend.remaining() > 0;
        const bool baseAudible = !differenceAudition || differenceBlend.remaining() > 0;
        const bool monitor = baseAudible && (keyAudition || keyBlend.remaining() > 0);
        const bool programme = baseAudible && (!keyAudition || keyBlend.remaining() > 0);
        // With the three-band crossover running, the main interpolator still feeds its filters.
        // Parking its input history would replay old programme into their live state.
        if (active && !programme && !difference && !programmeParked && !bank.strip.usesBandDry()) {
            if (!bank.programme.checkpointInput(false)) return false;
            programmeParked = true;
        }
        const bool mixDry = programme && !bank.strip.usesBandDry() && bank.strip.hasParallelDry(true);
        const bool captureBandDry = active && bank.strip.usesBandDry();
        const bool mixPhaseDry = captureBandDry && programme && bank.strip.hasParallelDry(true);
        if (!captureBandDry) bank.phaseHistory.reset();
        if (!mixPhaseDry) bank.bandDryWarm = false;
        const bool mixAtHost = mixDry || mixPhaseDry || (programme && bank.strip.hasHostOutputTrim(true));
        if (!programme) bank.strip.advanceMonitoredMix(n);
        // Bypass and the parallel input share one host-clock history. Both can become audible mid-stream.
        float* dryL = bypassL ? bypassL : (mixDry ? dryBlock[0].data() : nullptr);
        float* dryR = bypassR ? bypassR : (mixDry ? dryBlock[1].data() : nullptr);
        if (dryL) rawHistory.read(l, r, n, latency(), dryL, dryR);
        rawHistory.append(l, r, n);
        if (dryRefill > 0) {
            const int missing = std::min(dryRefill, n);
            if (mixDry) {
                if (bypassL) {
                    std::copy_n(dryL, n, dryBlock[0].data());
                    std::copy_n(dryR, n, dryBlock[1].data());
                    dryL = dryBlock[0].data(); dryR = dryBlock[1].data();
                }
                std::fill_n(dryL, missing, 0.f);
                std::fill_n(dryR, missing, 0.f);
            }
            dryRefill -= missing;
        }
        const float* mainL = l;
        const float* mainR = r;
        const bool distinct = separateKey || keyTail > 0;
        if (hostTaps) {
            bank.strip.applyHostInput(l, r, n);
            const float* detectorL = l;
            const float* detectorR = r;
            if (distinct) {
                if (!bank.strip.renderBaseKey(l, r, keyL, keyR, detectorMain[0].data(), detectorMain[1].data(), n, true))
                    return false;
                detectorL = detectorMain[0].data();
                detectorR = detectorMain[1].data();
            }
            if (keyFrames && distinct) {
                detectorHistory.read(detectorL, detectorR, n, keyFrames, delayedKey[0].data(), delayedKey[1].data());
                keyL = delayedKey[0].data();
                keyR = delayedKey[1].data();
            } else {
                keyL = detectorL;
                keyR = detectorR;
            }
            detectorHistory.append(detectorL, detectorR, n);
            if (programmeFrames) {
                programmeHistory.read(l, r, n, programmeFrames, delayedMain[0].data(), delayedMain[1].data());
                mainL = delayedMain[0].data();
                mainR = delayedMain[1].data();
            }
            programmeHistory.append(l, r, n);
        }
        if (!active) {
            if (trigger) trigger->render(keyL, keyR, n);
            if (programmeFrames) { std::copy_n(mainL, n, l); std::copy_n(mainR, n, r); }
            if (hostTaps && !distinct) { keyL = l; keyR = r; }
            const CleanStrip::KeyOutput listen{programme ? monitorBlock[0].data() : l,
                                               programme ? monitorBlock[1].data() : r, programme};
            const CleanStrip::DifferenceOutput removed{baseAudible ? differenceBlock[0].data() : l,
                                                       baseAudible ? differenceBlock[1].data() : r, programme};
            if (!bank.strip.process(l, r, keyL, keyR, n, meterKey, meterGain, hostTaps, mixAtHost, hostTaps,
                                    monitor ? &listen : nullptr, difference ? &removed : nullptr)) return false;
            keyTail = std::max(0, keyTail - n);
            if (mixAtHost) bank.strip.mixOutput(l, r, mixDry ? dryL : nullptr, mixDry ? dryR : nullptr, n);
            if (monitor) mixKeyOutput(l, r, n, programme);
            if (difference && baseAudible) mixDifference(l, r, n);
            return true;
        }
        const int factor = 1 << active;
        if (mixPhaseDry && !bank.bandDryWarm) {
            // Processing a full finite tail overwrites every relevant sample from the last use.
            for (int offset = 0; offset < bank.dryPrimeFrames; offset += bank.chunk) {
                const int count = std::min(bank.chunk, bank.dryPrimeFrames - offset);
                auto* const* planes = bank.bandDry.beginOutput(count);
                if (!planes) return false;
                bank.phaseHistory.read(planes[0], planes[1], static_cast<std::size_t>(count * factor),
                    static_cast<std::size_t>((bank.dryPrimeFrames - offset) * factor), planes[0], planes[1]);
                float* discard[]{nullptr, nullptr};
                if (!bank.bandDry.downsample(discard, count)) return false;
            }
            bank.bandDryWarm = true;
        }
        const bool preColour = !hostTaps;
        for (int start = 0; start < n;) {
            int length = std::min(n - start, bank.chunk);
            const float* mainIn[]{mainL + start, mainR + start};
            const int fadeFrames = preColour ? bank.strip.sourceTransitionFrames() : 0;
            const bool switching = fadeFrames != 0;
            if (switching) {
                constexpr int tile = 256;
                const int tiles = (fadeFrames + tile - 1) / tile;
                length = std::min(length, tiles * (tile / factor));
            }
            const bool physicalKey = colourKey || switching;
            const bool rawExternal = physicalKey && (external || switching);
            const bool muteProgramme = !programme && !difference && preColour && external && !switching;
            float* const* high = muteProgramme ? bank.programme.beginSilentOutput(length)
                                               : bank.programme.upsample(mainIn, length);
            float* const* highKey = high;
            const bool needsKeyInput = !trigger || trigger->router.uses(1);
            const bool renderKey = hostTaps ? distinct : (separateKey || keyTail > 0 || (rawExternal && needsKeyInput));
            bank.sharedInput = !renderKey && !trigger;
            if (renderKey) {
                const float* k0 = keyL ? keyL + start : nullptr;
                const float* k1 = keyR ? keyR + start : k0;
                const float* keyIn[]{keyBase[0].data(), keyBase[1].data()};
                if (hostTaps) {
                    keyIn[0] = k0;
                    keyIn[1] = k1;
                } else if (rawExternal) {
                    const auto copy = [length](const float* input, float* output) -> const float* {
                        if (!input) return nullptr;
                        std::transform(input, input + length, output, adi::mix::filters::finiteInput<float>);
                        return output;
                    };
                    keyIn[0] = copy(k0, keyBase[0].data());
                    keyIn[1] = k1 == k0 ? keyIn[0] : copy(k1, keyBase[1].data());
                } else if (!bank.strip.renderBaseKey(mainIn[0], mainIn[1], k0, k1,
                                              keyBase[0].data(), keyBase[1].data(), length)) {
                    bank.programme.finishUpsampling();
                    return false;
                }
                highKey = bank.key.upsample(keyIn, length);
                keyTail = std::max(0, keyTail - length);
            }
            const bool supplyDetector = renderKey || !trigger || !physicalKey;
            const float* detL = highKey && supplyDetector ? highKey[0] : nullptr;
            const float* detR = highKey && supplyDetector ? highKey[1] : nullptr;
            if (trigger) trigger->render(detL, detR, length * factor);
            auto* const* listenPlanes = monitor ? (renderKey ? highKey : bank.key.beginOutput(length)) : nullptr;
            const CleanStrip::KeyOutput listen{listenPlanes ? listenPlanes[0] : nullptr,
                                               listenPlanes ? listenPlanes[1] : nullptr, programme};
            auto* const* differencePlanes = difference ? bank.difference.beginOutput(length) : nullptr;
            const CleanStrip::DifferenceOutput removed{differencePlanes ? differencePlanes[0] : nullptr,
                                                       differencePlanes ? differencePlanes[1] : nullptr, programme};
            // When Dry is inaudible retain the short crossover tail and skip decimation.
            auto* const* dryPlanes = captureBandDry ? bank.bandDry.beginOutput(length) : nullptr;
            const ThreeBandStyle::StereoTap crossover{dryPlanes ? dryPlanes[0] : nullptr, dryPlanes ? dryPlanes[1] : nullptr};
            const bool ready = (!captureBandDry || dryPlanes) && high && highKey && (!monitor || listenPlanes) && (!difference || differencePlanes) &&
                bank.strip.process(high[0], high[1], detL, detR, length * factor,
                                   meterKey ? keyMeter.data() : nullptr, meterGain ? gainMeter.data() : nullptr,
                                   !physicalKey, mixAtHost, hostTaps, monitor ? &listen : nullptr,
                                   difference ? &removed : nullptr, dryPlanes ? &crossover : nullptr);
            if (dryPlanes) {
                if (ready)
                    bank.phaseHistory.append(dryPlanes[0], dryPlanes[1], static_cast<std::size_t>(length * factor));
                if (ready && mixPhaseDry) {
                    float* out[]{dryBlock[0].data() + start, dryBlock[1].data() + start};
                    if (!bank.bandDry.downsample(out, length)) return false;
                } else bank.bandDry.finishUpsampling();
            }
            if (difference && ready) {
                float* out[]{(baseAudible ? differenceBlock[0].data() : l) + start,
                             (baseAudible ? differenceBlock[1].data() : r) + start};
                if (!bank.difference.downsample(out, length)) return false;
            } else if (differencePlanes) bank.difference.finishUpsampling();
            if (monitor && ready) {
                float* monitorOut[]{(programme ? monitorBlock[0].data() : l) + start,
                                    (programme ? monitorBlock[1].data() : r) + start};
                if (!bank.key.downsample(monitorOut, length)) return false;
            } else if (renderKey || listenPlanes) bank.key.finishUpsampling();
            if (!ready) { bank.programme.finishUpsampling(); return false; }
            float* mainOut[]{l + start, r + start};
            if (programme) {
                if (!bank.programme.downsample(mainOut, length)) return false;
            } else {
                bank.programme.finishUpsampling();
            }
            if (meterKey || meterGain) {
                for (int i = 0; i < length; ++i) {
                    const auto offset = static_cast<std::size_t>(i * factor);
                    if (meterKey) meterKey[start + i] = *std::max_element(keyMeter.data() + offset, keyMeter.data() + offset + factor);
                    if (meterGain) meterGain[start + i] = *std::min_element(gainMeter.data() + offset, gainMeter.data() + offset + factor);
                }
            }
            start += length;
        }
        if (mixAtHost) bank.strip.mixOutput(l, r, mixPhaseDry ? dryBlock[0].data() : mixDry ? dryL : nullptr,
                                         mixPhaseDry ? dryBlock[1].data() : mixDry ? dryR : nullptr, n);
        if (monitor) mixKeyOutput(l, r, n, programme);
        if (difference && baseAudible) mixDifference(l, r, n);
        return true;
    }

private:
    void mixDifference(float* left, float* right, int frames) noexcept {
        const int moving = std::min(frames, differenceBlend.remaining());
        for (int i = 0; i < moving; ++i) {
            const float mix = differenceBlend.next();
            left[i] += (differenceBlock[0][i] - left[i]) * mix;
            right[i] += (differenceBlock[1][i] - right[i]) * mix;
        }
        if (differenceAudition) {
            std::copy_n(differenceBlock[0].data() + moving, frames - moving, left + moving);
            std::copy_n(differenceBlock[1].data() + moving, frames - moving, right + moving);
        }
    }
    void mixKeyOutput(float* l, float* r, int n, bool programme) noexcept {
        if (!programme) {
            for (int i = 0; i < n; ++i) keyMonitor.apply(l[i], r[i]);
            return;
        }
        auto* keyL = monitorBlock[0].data();
        auto* keyR = monitorBlock[1].data();
        const int moving = std::min(n, keyBlend.remaining());
        for (int i = 0; i < moving; ++i) {
            keyMonitor.apply(keyL[i], keyR[i]);
            const float amount = keyBlend.next();
            l[i] += (keyL[i] - l[i]) * amount;
            r[i] += (keyR[i] - r[i]) * amount;
        }
        if (keyAudition) {
            for (int i = moving; i < n; ++i) {
                keyMonitor.apply(keyL[i], keyR[i]);
                l[i] = keyL[i]; r[i] = keyR[i];
            }
        } else {
            for (int i = moving; i < n; ++i)
                keyMonitor.apply(keyL[i], keyR[i]);
        }
    }
    struct Bank {
        CleanStrip strip;
        adil::Multirate programme, key, difference, bandDry;
        HostInputHistory phaseHistory;
        int dryPrimeFrames = 0;
        bool bandDryWarm = false;
        int chunk = 0;
        bool sharedInput = false;
    };
    // Only one rate bank runs at a time. Delay and Hold own one shared set of
    // rings sized at prepare time; switching rates invalidates their cursors.
    adi::mix::compressor::HoldStorage colourHistory;
    CleanStrip::ThreeBandHistory threeBandHistory;
    adi::mix::compressor::HoldStorage masteringPeaks;
    KeyMonitor keyMonitor;
    Lookahead lookaheadStorage;
    std::array<Bank, 6> banks;
    HostInputHistory rawHistory, programmeHistory, detectorHistory;
    std::array<std::vector<float>, 2> dryBlock, delayedMain, detectorMain, delayedKey, monitorBlock, differenceBlock;
    std::array<std::array<float, 2048>, 2> keyBase{};
    std::array<float, 4096> keyMeter{}, gainMeter{};
    int programmeFrames = 0, keyFrames = 0;
    float hostRate = 48000.f;
    EnvelopeRamp keyBlend;
    EnvelopeRamp differenceBlend;
    bool differenceAudition = false;
    int dryRefill = 0;
    bool running = false, programmeParked = false, hostTaps = true;
    int active = 0, maximumFrames = 0, largestConverterDelay = 0, keyTail = 0;
    bool external = false, separateKey = false, colourKey = false, keyAudition = false;
};
} // namespace adic
