#include "Engines/QualityStrip.h"
#include "Engines/EnvelopeMath.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace adic;
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
struct Capture {
    std::array<std::vector<float>,2> pcm;
    int latency = 0;
};
void postCircuitReceivesTheBandSumBeforeItsOutputGain(bool external) {
    constexpr int frames = 257;
    for (auto colour : {ColourMode::Tube, ColourMode::Diode, ColourMode::Bright}) {
        CleanStripSettings settings;
        settings.style = StripStyle::ThreeBand;
        settings.external = external;
        settings.colour = colour;
        settings.colourDriveDb = 9.f;
        auto& d = settings.dynamics;
        d.thresholdDb = -21.6f;
        d.ratio = 6.f;
        d.attack = .2f;
        d.stereoLink = .7f;
        CleanStrip strip;
        auto neutralStrip = std::make_unique<CleanStrip>();
        auto neutralSettings = settings;
        neutralSettings.colour = ColourMode::Off;
        ThreeBandStyle bands;
        CharacterRack circuit;
        check(strip.prepare(48000., frames, settings) && neutralStrip->prepare(48000., frames, neutralSettings) &&
              bands.prepare(48000.) &&
              circuit.prepare(48000., settings.modulationSeed, nullptr), "prepare the two signal paths");
        circuit.configure(colour, settings.modulationSeed, settings.colourDriveDb, true, true);
        std::array<float, frames> rawL{}, rawR{}, keyMeter{}, reductionMeter{};
        ThreeBandStyle::StereoTap raw{rawL.data(), rawR.data()};
        bool sawMovingGain = false;
        for (int block = 0; block < 35; ++block) {
            if (block == 4) { d.attack = .55f; d.ratio = 9.f; }
            if (block == 9) { d.thresholdDb = -12.f; d.stereoLink = 1.f; }
            if (block == 12) d.autoGain = true;
            if (block == 18) d.ratio = 1.04f;
            neutralSettings.dynamics = d;
            check(strip.configure(settings) && neutralStrip->configure(neutralSettings) &&
                  bands.configure(d.thresholdDb, d.ratio, d.rangeDb, d.attack,
                  d.release, d.autoGain, d.autoRelease, d.kneeDb, d.reductionMix) &&
                  bands.setStereoLink(d.stereoLink, d.linkMode), "retarget the same compression controls");
            std::array<float, frames> sourceL{}, sourceR{}, sidechain{};
            for (int i = 0; i < frames; ++i) {
                const float t = float(block * frames + i);
                sourceL[i] = .78f * std::cos(t * .031f);
                sourceR[i] = .42f * std::sin(t * .19f);
                sidechain[i] = i < 83 ? .41f : .018f;
            }
            auto actualL = sourceL, actualR = sourceR, plainL = sourceL, plainR = sourceR;
            auto neutralL = sourceL, neutralR = sourceR;
            std::array<float, frames> neutralKey{}, neutralReduction{};
            EnvelopeRamp gain;
            const auto key = external ? sidechain.data() : nullptr;
            const bool rendered = external
                ? bands.processStereo(plainL, plainR, sidechain, sidechain, adi::mix::compressor::KeySource::External,
                                      false, &raw, nullptr, &gain)
                : bands.processStereo(plainL, plainR, false, &raw, nullptr, &gain);
            check(rendered && strip.process(actualL.data(), actualR.data(), key, key, frames,
                                keyMeter.data(), reductionMeter.data()) &&
                  neutralStrip->process(neutralL.data(), neutralR.data(), key, key, frames,
                                        neutralKey.data(), neutralReduction.data()), "render both band sums");
            sawMovingGain = sawMovingGain || gain.remaining() > 0;
            auto colouredL = rawL, colouredR = rawR;
            circuit.process(colouredL.data(), colouredR.data(), frames);
            for (int i = 0; i < frames; ++i) {
                const float g = gain.next();
                check(plainL[i] == rawL[i] * g && plainR[i] == rawR[i] * g, "sample-aligned output gain");
                check(actualL[i] == colouredL[i] * g && actualR[i] == colouredR[i] * g,
                      "apply each sample's output gain after the circuit");
                check(keyMeter[i] == neutralKey[i],
                      "key metering reads the input before the detector planes are reused");
                check(reductionMeter[i] == neutralReduction[i], "gain metering is independent of the circuit");
            }
        }
        check(sawMovingGain, "exercise moving and interrupted makeup ramps");
    }
}
Capture render(double rate, int quality, int chunk, StripStyle style = StripStyle::Clean,
               ColourMode colour = ColourMode::Off, bool before = false) {
    CleanStripSettings controls;
    controls.style = style;
    controls.colour = colour;
    controls.colourBefore = before;
    controls.colourDriveDb = colour == ColourMode::Off ? 0.f : 9.f;
    controls.maximumLookaheadMs = 5;
    controls.lookaheadMs = 2.5f;
    controls.dynamics.thresholdDb = -30.f;
    controls.dynamics.ratio = 4.f;
    controls.dynamics.stereoLink = 1.f;
    controls.external = true;
    QualityStrip strip;
    check(strip.prepare(rate, 257, controls, quality), "prepare quality bank");
    Capture out;
    out.latency = strip.latency();
    check(out.latency == strip.converterLatency(static_cast<std::size_t>(quality)) +
          Lookahead::latencyFor(rate, 5), "quality plus programme latency");
    const int count = out.latency + 1031;
    for (auto& channel : out.pcm) channel.resize(static_cast<std::size_t>(count));
    std::vector<float> key(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        key[i] = i > 29 && i < 390 ? .82f : .03f;
        out.pcm[0][i] = .2f * std::sin(float(i) * .16f);
        out.pcm[1][i] = .15f * std::cos(float(i) * .047f);
    }
    for (int start = 0; start < count; start += chunk) {
        const int n = std::min(chunk, count - start);
        check(strip.process(out.pcm[0].data()+start, out.pcm[1].data()+start, key.data()+start,
                            nullptr, n, nullptr, nullptr), "process finite stereo and mono key");
    }
    float stereoDifference = 0.f, programmePeak = 0.f;
    for (int i = out.latency; i < count; ++i) {
        check(std::isfinite(out.pcm[0][i]) && std::isfinite(out.pcm[1][i]), "finite output");
        programmePeak = std::max({programmePeak, std::abs(out.pcm[0][i]), std::abs(out.pcm[1][i])});
        stereoDifference = std::max(stereoDifference, std::abs(out.pcm[0][i] - out.pcm[1][i]));
    }
    // An external key can attenuate the entire three-band signal below 0.001.
    // Verify both signal presence and stereo separation relative to the processed level.
    const float minimumDifference = style == StripStyle::ThreeBand ? programmePeak * .1f : .001f;
    check(programmePeak > 1.e-7f && stereoDifference > minimumDifference,
          "independent stereo channels survive the selected quality");
    return out;
}
void vocalTimingBeforeFirstReduction() {
    // An active programme and a silent external key leave both detector lanes at rest.
    // Once either lane has reduced, subsequent time edits are shared stereo ramps.
    constexpr int frames = 127;
    using Block = std::array<float, frames>;
    enum class Prime { silence, right, lastSample, followedBySilence };
    for (const auto prime : {Prime::silence, Prime::right, Prime::lastSample, Prime::followedBySilence}) {
        CleanStripSettings settings;
        settings.style = StripStyle::Vocal;
        settings.external = true;
        settings.dynamics.thresholdDb = -30.f;
        settings.dynamics.stereoLink = 0.f;
        settings.dynamics.attack = .93f;
        settings.dynamics.release = 0.f;
        auto changed = settings;
        changed.dynamics.attack = .22f;
        changed.dynamics.release = .18f;
        CleanStrip moved, fixed;
        check(moved.prepare(48000., frames, settings) && fixed.prepare(48000., frames, changed),
              "prepare independent Vocal detector lanes");
        Block keyL{}, keyR{}, movedL{}, movedR{}, fixedL{}, fixedR{};
        if (prime == Prime::right) keyR[9] = .4f;
        if (prime == Prime::lastSample || prime == Prime::followedBySilence)
            keyR.back() = 2.e-9f;
        auto processBoth = [&] {
            movedL.fill(.25f);
            movedR.fill(.2f);
            fixedL = movedL;
            fixedR = movedR;
            check(moved.process(movedL.data(), movedR.data(), keyL.data(), keyR.data(), frames)
                  && fixed.process(fixedL.data(), fixedR.data(), keyL.data(), keyR.data(), frames),
                  "render independent Vocal detector lanes");
        };
        processBoth();
        if (prime == Prime::followedBySilence) {
            keyR.fill(0.f);
            processBoth();
        }
        check(moved.configure(changed), "change Vocal timing before first left reduction");
        keyR.fill(.57f);
        keyL.fill(.61f);
        processBoth();
        const bool shouldRamp = prime == Prime::right || prime == Prime::lastSample;
        check(shouldRamp ? movedL != fixedL : movedL == fixedL,
              "Vocal time controls use the new setting from rest and ramp after either lane wakes");
    }
}
void vocalTimingAtLargeBlockBoundary() {
    constexpr int frames = 600;
    CleanStripSettings settings;
    settings.style = StripStyle::Vocal;
    settings.external = true;
    settings.dynamics.thresholdDb = -30.f;
    settings.dynamics.attack = .93f;
    settings.dynamics.stereoLink = 0.f;
    for (const int pulseFrame : {490, 520}) {
        CleanStrip moved, fixed;
        auto changed = settings;
        changed.dynamics.attack = .22f;
        check(moved.prepare(48000., frames, settings) && fixed.prepare(48000., frames, changed),
              "prepare wide Vocal blocks");
        std::array<float, frames> kl{}, kr{}, l{}, r{}, fixedL{}, fixedR{};
        kr[pulseFrame] = 2.e-9f;
        auto render = [&] {
            l.fill(.27f);
            r.fill(.2f);
            fixedL = l;
            fixedR = r;
            check(moved.process(l.data(), r.data(), kl.data(), kr.data(), frames)
                  && fixed.process(fixedL.data(), fixedR.data(), kl.data(), kr.data(), frames),
                  "process wide Vocal block");
        };
        render();
        check(moved.configure(changed), "edit time after a wide block");
        kl.fill(.62f);
        kr.fill(.47f);
        render();
        check(pulseFrame < 512 ? l == fixedL : l != fixedL,
              "the final internal tile controls Vocal timing on a wide block");
    }
}
void generatedDetectorEdge(int quality) {
    constexpr int frames = 71;
    CleanStripSettings settings;
    settings.colour = ColourMode::Diode;
    settings.colourBefore = true;
    settings.external = true;
    QualityStrip strip;
    check(strip.prepare(48000., frames, settings, quality), "Prepare generated detector");
    check(strip.physicalTriggerClock() && strip.triggerRateFactor() == (1 << quality), "Pre-colour trigger clock");
    TriggerRouter router;
    TempoTrigger pulse;
    router.select(3, static_cast<float>(48000 * strip.triggerRateFactor()));
    std::array<float, 4096> clock{}, mixedL{}, mixedR{};
    TriggerBlock trigger{router, pulse, 0.f, clock.data(), mixedL.data(), mixedR.data()};
    std::array<float, frames> l{}, r{}, meter{};
    for (float gate : {0.f, 1.f, 0.f}) {
        trigger.note = gate;
        check(strip.process(l.data(), r.data(), nullptr, nullptr, frames, meter.data(), nullptr, nullptr, nullptr, &trigger),
              "Process generated detector edge");
        check(std::all_of(meter.begin(), meter.end(), [gate](float value) { return value == gate; }),
              "A note must take effect on its first detector sample without resampling delay");
    }
}
void threeBandGateSelection() {
    TriggerRouter router;
    router.select(3, 48000.f, true, true);
    check(router.uses(2) && !router.uses(3), "Initial coloured split opens the beat gate");
    router.select(1, 48000.f, true, true);
    router.select(3, 48000.f, true, true);
    check(router.uses(3) && !router.uses(2), "Selecting a note key opens the held-note gate");
    router.reset();
    router.select(3, 48000.f, true);
    check(router.uses(3) && !router.uses(2), "Normal split starts with the requested note gate");
}
void movingColourDrive(ColourMode mode, bool before) {
    using Stereo = std::array<std::array<float, 511>, 2>;
    CleanStripSettings controls;
    controls.colour = mode;
    controls.colourBefore = before;
    controls.colourDriveDb = -12.f;
    controls.dynamics.ratio = 1.f;
    CleanStrip moving, held, recalled;
    check(moving.prepare(48000., 511, controls) && held.prepare(48000., 511, controls),
          "Prepare identical fixed and moving strips");
    auto firstSettings = controls;
    firstSettings.colourDriveDb = 24.f;
    check(recalled.prepare(48000., 511, firstSettings) && recalled.configure(controls),
          "Recall initial drive before the first sample");
    Stereo input;
    for (int i = 0; i < 511; ++i) {
        input[0][i] = static_cast<float>(.64 + .17 * std::sin(.061 * i));
        input[1][i] = static_cast<float>(-.41 + .23 * std::cos(.19 * i));
    }
    const auto renderBlock = [&](CleanStrip& strip) {
        auto output = input;
        check(strip.process(output[0].data(), output[1].data(), nullptr, nullptr, 511),
              "Process character drive");
        return output;
    };
    const auto initial = renderBlock(moving);
    check(renderBlock(held) == initial && renderBlock(recalled) == initial,
          "Prepared and recalled initial drive must match on the first block");
    controls.colourDriveDb = 24.f;
    check(moving.configure(controls) && recalled.configure(controls), "Start drive ramp");
    const auto shifted = renderBlock(moving);
    const auto stationary = renderBlock(held);
    check(shifted[0][0] == stationary[0][0] && shifted[1][0] == stationary[1][0] && shifted != stationary,
          "Drive begins at the current gain and moves on subsequent samples");
    check(renderBlock(recalled) == shifted, "Recalled drive follows identical motion");
    for (int block = 0; block < 16; ++block) {
        if (block == 1) {
            controls.colourDriveDb = -24.f;
            check(moving.configure(controls) && recalled.configure(controls), "Retarget running drive");
        }
        check(moving.configure(controls), "Repeat drive without restarting it");
        check(renderBlock(moving) == renderBlock(recalled), "Repeated control preserves the drive trajectory");
    }
}
void movingAutomaticKeyLevel(double rate) {
    AutoThreshold vectorTracker, scalarTracker;
    vectorTracker.prepare(rate);
    scalarTracker.prepare(rate);
    int sequence = 0;
    for (const int count : {0, 7, 16, 19, 31, 32, 65}) {
        std::array<float, 65> left{}, right{}, expectedLeft{}, expectedRight{};
        for (int i = 0; i < count; ++i, ++sequence) {
            expectedLeft[i] = left[i] = static_cast<float>(.65 * std::sin(.3 * sequence));
            expectedRight[i] = right[i] = static_cast<float>(-.23 * std::cos(.17 * sequence));
            scalarTracker.normalise(expectedLeft[i], expectedRight[i]);
        }
        vectorTracker.normaliseValve(left.data(), right.data(), count);
        for (int i = 0; i < count; ++i) {
            const float tolerance = i < count - count % 16 ? 2e-7f : 0.f;
            check(std::abs(expectedLeft[i] - left[i]) <= tolerance &&
                  std::abs(expectedRight[i] - right[i]) <= tolerance,
                  "signed stereo normalization and exact scalar tail");
        }
    }
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    std::array<float,16> left{}, right{};
    float peak = .1f;
    for (int i = 0; i < 16; ++i) {
        left[i] = peak;
        right[i] = peak * -.375f;
        peak += .017f;
    }
    const auto rawLeft = left, rawRight = right;
    vectorTracker.reset();
    vectorTracker.normaliseValve(left.data(), right.data(), static_cast<int>(left.size()));
    for (std::size_t i = 0; i < left.size(); ++i) {
        const float estimate = _mm_cvtss_f32(_mm_rcp_ss(_mm_set_ss(rawLeft[i])));
        const float refined = (estimate + estimate) - ((estimate * estimate) * rawLeft[i]);
        check(left[i] == rawLeft[i] * refined && right[i] == rawRight[i] * refined,
              "complete block uses the same refined stereo detector reciprocal");
    }
#endif
}

void automaticKeyLevel(double rate) {
    AutoThreshold normaliser;
    normaliser.prepare(rate);
    float l = -.25f, r = .5f;
    normaliser.normalise(l, r);
    check(l == -.5f && r == 1.f, "stereo detector shares signed normalisation");
    l = .002f; r = -.004f;
    normaliser.normalise(l, r);
    const float initial = r;
    for (int sample = 0; sample < 256; ++sample) {
        l = .002f; r = -.004f;
        normaliser.normalise(l, r);
    }
    check(r < initial && r > -.01f, "automatic threshold releases continuously even at maximum oversampling");
    normaliser.reset();
    l = .002f; r = -.004f;
    normaliser.normalise(l, r);
    check(std::abs(r + .4f) < 1.e-7f && std::abs(l - .2f) < 1.e-7f, "reset restores the key floor");
}

void checkKeySourceChange(int rate, int quality, StripStyle style) {
    constexpr int block = 113;
    QualityStrip switched, explicitKey;
    CleanStripSettings settings;
    settings.style = style;
    settings.dynamics.thresholdDb = -36.f;
    settings.dynamics.ratio = 6.f;
    settings.dynamics.attack = .23f;
    check(switched.prepare(rate, block, settings, quality), "prepare smooth key transition");
    settings.external = true;
    check(explicitKey.prepare(rate, block, settings, quality), "prepare continuous signed external key");
    const int transition = static_cast<int>((20.f * static_cast<float>(rate)) * .001f);
    const int firstEvent = rate / 20 + 3, secondEvent = firstEvent + transition + 711;
    const int end = secondEvent + transition + 251;
    std::array<float,block> l{}, r{}, checkL{}, checkR{}, kL{}, kR{}, blendL{}, blendR{};
    for (int pos = 0; pos < end;) {
        if (pos == firstEvent || pos == secondEvent) {
            settings.external = pos == firstEvent;
            check(switched.configure(settings, quality), "switch the running key at an odd sample offset");
        }
        const auto boundary = pos < firstEvent ? firstEvent : pos < secondEvent ? secondEvent : end;
        const int frames = std::min(block, boundary - pos);
        for (int i = 0; i < frames; ++i) {
            const int time = pos + i;
            l[i] = checkL[i] = .7f * std::sin(time*.037f);
            r[i] = checkR[i] = .5f * std::cos(time*.019f);
            kL[i] = .35f * std::cos(time*.091f);
            kR[i] = .91f * std::sin(time*.121f);
            const bool returning = time >= secondEvent;
            const int elapsed = std::clamp(time - (returning ? secondEvent : firstEvent), 0, transition);
            const float step = 1.f / static_cast<float>(transition);
            const auto gain = [&](bool decreasing) {
                if (elapsed == 0) return decreasing ? 1.f : 0.f;
                if (elapsed == transition) return decreasing ? 0.f : 1.f;
                const float start = decreasing ? 1.f : 0.f;
                const float increment = decreasing ? -step : step;
                const int inside = style == StripStyle::Valve ? i % (256 >> quality) : elapsed;
                const float origin = start + static_cast<float>(elapsed - inside) * increment;
                return static_cast<float>(static_cast<double>(origin) + inside * static_cast<double>(increment));
            };
            const float external = gain(returning);
            const float internal = style == StripStyle::Valve ? gain(!returning) : 1.f - external;
            blendL[i] = internal*l[i] + external*kL[i];
            blendR[i] = internal*r[i] + external*kR[i];
        }
        check(switched.process(l.data(),r.data(),kL.data(),kR.data(),frames,nullptr,nullptr)
              && explicitKey.process(checkL.data(),checkR.data(),blendL.data(),blendR.data(),frames,nullptr,nullptr),
              "run both routes");
        for (int i=0; i<frames; ++i)
            check(std::abs(l[i]-checkL[i]) <= 2.e-6f && std::abs(r[i]-checkR[i]) <= 2.e-6f,
                  "smooth route must equal the explicitly blended signed key in both directions");
        pos += frames;
    }
}

void keySettingsReset() {
    CleanStrip strip;
    CleanStripSettings settings;
    settings.external = true;
    settings.autoThreshold = true;
    settings.keyGainDb = -6.0205999f;
    check(strip.prepare(48000, 8, settings), "prepare auto-threshold bus");
    float l = .61f, r = -.18f, keyL = .25f, keyR = -.5f, meter = 0.f;
    auto read = [&] {
        check(strip.process(&l, &r, &keyL, &keyR, 1, &meter), "render key meter sample");
        return meter;
    };
    check(std::abs(read() - .5f) < 1.e-6f, "key gain follows automatic threshold");
    settings.autoThreshold = false;
    check(strip.configure(settings), "disable automatic threshold");
    keyL = .001f; keyR = -.002f;
    check(std::abs(read() - .001f) < 1.e-6f, "disabled detector uses manual key gain");
    settings.autoThreshold = true;
    check(strip.configure(settings), "reenable automatic threshold");
    check(std::abs(read() - .1f) < 1.e-6f, "toggling the detector resets its envelope");
}

void keyMonitorReleasesAtItsProcessingRate(int rate) {
    KeyMonitor monitor;
    check(monitor.prepare(rate), "prepare monitor recurrence");
    constexpr float ceiling = .8912509381337456f;
    const auto sampleRate = static_cast<float>(rate);
    const double attack = 1.f - std::exp(-2.3025851249694824f / (.001f * sampleRate));
    const double release = 1.f - std::exp(-2.3025851249694824f / (.5f * sampleRate));
    const float target = 1.f - ceiling / 2.f;
    const int loudFrames = static_cast<int>(.012 * rate);
    const int holdFrames = static_cast<int>(.05 * rate);
    double attenuation = 0.;
    for (int i = 0; i < loudFrames + holdFrames + rate / 4; ++i) {
        const float input = i < loudFrames ? 2.f : .75f;
        float left = input, right = -input;
        monitor.apply(left, right);
        const double held = i < loudFrames + holdFrames ? target : 0.;
        attenuation += (held > attenuation ? attack : release) * (held - attenuation);
        const float expected = input * static_cast<float>(1. - attenuation);
        check(std::abs(left - expected) <= 3e-7f && right == -left, "signed monitor release after its peak hold");
    }
}

Capture keyAuditionTransition(ColourMode colour, bool playBeforeSwitch, float keyDb, int quality = 2) {
    constexpr int block = 113, eventFrame = 1809, totalFrames = 5040;
    CleanStripSettings controls;
    controls.colour = colour;
    controls.colourBefore = true;
    controls.colourDriveDb = 12.f;
    controls.external = true;
    controls.auditionKey = true;
    controls.keyGainDb = keyDb;
    controls.dynamics.stereoLink = 1.f;
    QualityStrip strip;
    check(strip.prepare(48000., block, controls, quality), "prepare key audition transition");
    Capture result;
    for (auto& lane : result.pcm) lane.resize(totalFrames);
    std::array<float, block> key{};
    for (int start = 0; start < totalFrames;) {
        if (start == eventFrame) {
            controls.external = false;
            check(strip.configure(controls, quality), "switch audition to programme");
        }
        const int boundary = start < eventFrame ? eventFrame : totalFrames;
        const int frames = std::min(block, boundary - start);
        float* l = result.pcm[0].data() + start;
        float* r = result.pcm[1].data() + start;
        for (int i = 0; i < frames; ++i) {
            const int pos = start + i;
            const float input = playBeforeSwitch || pos >= eventFrame
                ? 1.5f * std::sin(pos * .91f) + .36f * std::cos(pos * .211f) : 0.f;
            l[i] = r[i] = input;
            key[i] = 1.36f * std::sin(pos * 1.79f) + .22f * std::cos(pos * .71f);
        }
        check(strip.process(l, r, key.data(), key.data(), frames, nullptr, nullptr), "render key audition transition");
        start += frames;
    }
    return result;
}
float recalledAuditionPulse(bool pulseInKey, int pulseFrame) {
    constexpr int block = 257;
    constexpr std::array switches{1776, 3600, 5520};
    constexpr int sampleCount = switches.back() + 128;
    CleanStripSettings controls;
    controls.colour = ColourMode::Bright;
    controls.colourBefore = true;
    controls.external = true;
    controls.auditionKey = true;
    QualityStrip strip;
    check(strip.prepare(48000., block, controls, 2), "prepare repeated key selection");
    std::size_t event = 0;
    float peak{};
    const int resume = pulseInKey ? switches[1] : switches[2];
    std::array<float, block> l{}, r{}, key{};
    for (int start = 0; start < sampleCount;) {
        if (event < switches.size() && start == switches[event]) {
            controls.external = !controls.external;
            check(strip.configure(controls, 2), "change repeated key selection");
            ++event;
        }
        const int boundary = event < switches.size() ? switches[event] : sampleCount;
        const int frames = std::min(block, boundary - start);
        for (int i = 0; i < frames; ++i) {
            const float sample = start + i >= pulseFrame && start + i < pulseFrame + 8 ? .37f : 0.f;
            l[i] = r[i] = pulseInKey ? 0.f : sample;
            key[i] = pulseInKey ? sample : 0.f;
        }
        check(strip.process(l.data(), r.data(), key.data(), key.data(), frames, nullptr, nullptr),
              "render parked source histories");
        for (int i = 0; i < frames; ++i)
            if (start + i >= resume && start + i < resume + 100)
                peak = std::max(peak, std::abs(l[i]));
        start += frames;
    }
    return peak;
}
void parkedCharacterDrive() {
    for (const auto mode : {ColourMode::Tube, ColourMode::Diode, ColourMode::Bright}) {
        CharacterRack running, sleeping;
        constexpr std::uint32_t seed = 1901;
        check(running.prepare(192000., seed, nullptr) && sleeping.prepare(192000., seed, nullptr),
              "prepare parked drive controls");
        running.configure(mode, seed, 0.f, false, true);
        sleeping.configure(mode, seed, 0.f, false, true);
        std::array<float, 32> l{}, r{}, x{}, y{};
        sleeping.park(16384);
        l.fill(.39f); r.fill(-.53f); x = l; y = r;
        running.process(l.data(), r.data(), 32);
        sleeping.process(x.data(), y.data(), 32);
        check(l == x && r == y, "a colour stage starts with fresh filters on its first audible sample");
        running.configure(mode, seed, 12.f, false, false);
        // One edit is already ramping when the source sleeps. The other is made while parked.
        running.park(32000);
        sleeping.park(32000);
        sleeping.configure(mode, seed, 12.f, false, false);
        l.fill(.41f); r.fill(-.27f);
        x = l; y = r;
        running.process(l.data(), r.data(), 32);
        sleeping.process(x.data(), y.data(), 32);
        check(l == x && r == y, "a dormant drive settles without advancing the colour circuit");
        if (mode != ColourMode::Tube) {
            // Equal magnitudes keep the noise followers matched while charging the filters in opposite directions.
            l.fill(.8f); r.fill(.8f); x.fill(-.8f); y.fill(-.8f);
            running.process(l.data(), r.data(), 32);
            sleeping.process(x.data(), y.data(), 32);
            running.park(96);
            sleeping.park(96);
            l.fill(-.27f); r.fill(.52f);
            x = l; y = r;
            running.process(l.data(), r.data(), 32);
            sleeping.process(x.data(), y.data(), 32);
            check(l == x && r == y, "reactivated colour filters initialize from the first input sample");
        }
    }
}
void checkAuditionTransition() {
    parkedCharacterDrive();
    const auto warm = keyAuditionTransition(ColourMode::Bright, true, 0.f);
    const auto silent = keyAuditionTransition(ColourMode::Bright, false, 0.f);
    check(warm.pcm == silent.pcm, "external audition retains only its audible interpolation history");
    const auto oneXWarm = keyAuditionTransition(ColourMode::Diode, true, 0.f, 0);
    const auto oneXSilent = keyAuditionTransition(ColourMode::Diode, false, 0.f, 0);
    check(oneXWarm.pcm == oneXSilent.pcm, "external audition parks the colour input at the host rate");
    const auto plain = keyAuditionTransition(ColourMode::Off, true, 0.f);
    float difference{};
    for (int frame = 2010; frame < 2350; ++frame)
        difference = std::max(difference, std::abs(plain.pcm[0][frame] - warm.pcm[0][frame]));
    check(difference > .001f, "pre-compression colour stays audible during the source fade");
    // Lower the key ahead of protection to render its unprotected waveform.
    const auto quiet = keyAuditionTransition(ColourMode::Bright, true, -12.f);
    const float undoGain = 1.f / std::pow(10.f, -.6f);
    KeyMonitor protection;
    check(protection.prepare(48000.), "prepare output-rate audition protection");
    double maximumError{};
    for (std::size_t i = 0; i < quiet.pcm[0].size(); ++i) {
        float l = quiet.pcm[0][i] * undoGain, r = quiet.pcm[1][i] * undoGain;
        protection.apply(l, r);
        maximumError = std::max({maximumError, double(std::abs(l - warm.pcm[0][i])),
                                 double(std::abs(r - warm.pcm[1][i]))});
    }
    check(maximumError < 3.e-6, "audition protection follows peaks in the host-rate output");
    for (const bool key : {false, true}) {
        const int lastTile = key ? 2736 : 4560;
        check(recalledAuditionPulse(key, lastTile) > .0001f,
              "a reselected source resumes its parked interpolation history");
        check(recalledAuditionPulse(key, lastTile + 64) < 1.e-6f,
              "the inactive source stops collecting samples after its final processing tile");
    }
}

void changeKeyOnAPlayingBand() {
    CleanStripSettings internal;
    internal.dynamics.thresholdDb = -36.f;
    internal.dynamics.ratio = 10.f;
    internal.dynamics.attack = 0.f;
    QualityStrip real, oracle;
    check(real.prepare(48000., 63, internal, 3), "prepare a shared internal key");
    CleanStripSettings external = internal;
    external.external = true;
    check(oracle.prepare(48000., 63, external, 3), "prepare an independently interpolated comparison key");
    AutoThreshold tracker;
    tracker.prepare(48000.);
    std::array<float, 63> l{}, r{}, x{}, y{}, keyL{}, keyR{};
    for (int slice = 0; slice < 32; ++slice) {
        if (slice == 8 || slice == 13 || slice == 14 || slice == 19) {
            internal.autoThreshold = !internal.autoThreshold;
            tracker.reset();
            check(real.configure(internal, 3), "change key processing during audio");
        }
        for (int i = 0; i < 63; ++i) {
            const auto frame = static_cast<float>(slice * 63 + i);
            const float sample = .3f * std::sin(.27f * frame) + .06f * std::cos(.05f * frame);
            l[i] = r[i] = x[i] = y[i] = keyL[i] = keyR[i] = sample;
            if (internal.autoThreshold) tracker.normalise(keyL[i], keyR[i]);
        }
        check(real.process(l.data(), r.data(), nullptr, nullptr, 63, nullptr, nullptr) &&
              oracle.process(x.data(), y.data(), keyL.data(), keyR.data(), 63, nullptr, nullptr),
              "render shared-to-independent key transitions");
        for (int i = 0; i < 63; ++i)
            check(std::abs(l[i] - x[i]) < 3.e-7f && std::abs(r[i] - y[i]) < 3.e-7f,
                  "changing the detector must retain its interpolation history");
    }
}

void checkDetectorBeforeInterpolation(int rate, int quality, int block) {
    CleanStripSettings settings;
    settings.external = true;
    settings.autoThreshold = true;
    settings.dynamics.thresholdDb = -26.f;
    settings.dynamics.ratio = 6.f;
    settings.keyFilters.bands[0] = {true, 1800.f, 7.f, 1.1f};
    CleanStripSettings plain = settings;
    plain.autoThreshold = false;
    plain.keyFilters = {};
    QualityStrip internal, supplied;
    check(internal.prepare(rate, block, settings, quality) && supplied.prepare(rate, block, plain, quality),
          "prepare detector order regression");
    AutoThreshold normaliser;
    normaliser.prepare(rate);
    adi::mix::key_eq::Core keyFilter;
    using namespace adi::mix::key_eq;
    check(keyFilter.prepare({double(rate), block, 2}, settings.keyFilters) == Status::Ok, "prepare base key EQ");
    std::array<float, 127> l{}, r{}, compareL{}, compareR{}, keyL{}, keyR{}, baseL{}, baseR{};
    for (int start = 0; start < 3301; start += block) {
        const int count = std::min(block, 3301 - start);
        for (int i = 0; i < count; ++i) {
            const float phase = float(start + i);
            l[i] = compareL[i] = .3f * std::cos(.037f * phase);
            r[i] = compareR[i] = .28f * std::sin(.021f * phase);
            const float level = (start + i) % 331 < 121 ? .65f : .027f;
            keyL[i] = baseL[i] = level * std::sin(.116f * phase);
            keyR[i] = baseR[i] = level * std::cos(.039f * phase);
            normaliser.normalise(baseL[i], baseR[i]);
        }
        check(keyFilter.process(baseL.data(), baseR.data(), count) == Status::Ok, "filter isolated signed key");
        check(internal.process(l.data(), r.data(), keyL.data(), keyR.data(), count, nullptr, nullptr) &&
              supplied.process(compareL.data(), compareR.data(), baseL.data(), baseR.data(), count, nullptr, nullptr),
              "process conditioned or substituted key");
        for (int i = 0; i < count; ++i)
            check(std::abs(l[i] - compareL[i]) < 3e-7f && std::abs(r[i] - compareR[i]) < 3e-7f,
                  "quality must interpolate the already conditioned key");
    }
}

void linkMonitorRamp(int rate, int chunk) {
    CleanStrip strip;
    CleanStripSettings settings;
    settings.auditionKey = true;
    settings.dynamics.stereoLink = 1.f;
    check(strip.prepare(rate, 257, settings), "prepare signed key");
    std::array<float, 257> left{}, right{};
    left.fill(.42f);
    right.fill(.12f);
    check(strip.process(left.data(), right.data(), nullptr, nullptr, 1, nullptr, nullptr), "prime monitor");
    settings.dynamics.stereoLink = 0.f;
    check(strip.configure(settings), "retarget link");
    const int ramp = static_cast<int>(.001f * (20.f * static_cast<float>(rate)));
    for (int start = 0; start < ramp + 3; start += chunk) {
        const int count = std::min(chunk, ramp + 3 - start);
        left.fill(.42f);
        right.fill(.12f);
        check(strip.process(left.data(), right.data(), nullptr, nullptr, count, nullptr, nullptr), "render key");
        for (int i = 0; i < count; ++i) {
            const float position = std::min(1.f, static_cast<float>(start + i) / static_cast<float>(ramp));
            const float difference = (.42f - .12f) * position;
            check(std::abs(left[i] - right[i] - difference) < 2e-7f, "continuous signed link trajectory");
        }
    }
}

void copyDryOnlyWhenNeeded() {
    CleanStripSettings settings;
    settings.maximumLookaheadMs = 5;
    settings.lookaheadMs = 1.5f;
    settings.dynamics.thresholdDb = -30.f;
    settings.dynamics.ratio = 4.f;
    constexpr int count = 127;
    CleanStrip audible, metered;
    check(audible.prepare(44100, count, settings) && metered.prepare(44100, count, settings),
          "prepare matched meter comparison");
    std::array<float,count> a{}, b{}, c{}, d{}, key{}, gain{};
    bool sawReduction = false;
    for (int block = 0; block < 20; ++block) {
        settings.dryLevel = block >= 8 && block < 10 ? .3f : 0.f;
        settings.auditionDelta = block == 10;
        settings.auditionKey = block >= 12 && block <= 14;
        settings.wetBalance = block == 16 ? .42f : 0.f;
        settings.outputLevel = block == 18 ? .74f : 1.f;
        check(audible.configure(settings) && metered.configure(settings), "configure dry-bus comparison");
        for (int i = 0; i < count; ++i) {
            a[i] = c[i] = i % 19 == 0 ? -0.f : .83f * std::sin(float(block*count+i)*.053f);
            b[i] = d[i] = -a[i];
        }
        check(audible.process(a.data(), b.data(), nullptr, nullptr, count) &&
              metered.process(c.data(), d.data(), nullptr, nullptr, count, key.data(), gain.data()),
              "process active and inactive meter");
        for (int i = 0; i < count; ++i) {
            check(std::bit_cast<unsigned>(a[i]) == std::bit_cast<unsigned>(c[i]) &&
                  std::bit_cast<unsigned>(b[i]) == std::bit_cast<unsigned>(d[i]),
                  "subscribing to dry-derived reduction must preserve each output bit");
            check(std::isfinite(gain[i]) && std::isfinite(key[i]), "finite gain-meter values");
            sawReduction |= gain[i] < .9f;
        }
    }
    check(sawReduction, "gain meter reports reduction when dry bus is inaudible");
}

}
static void recoverSharedHistoryAfterStyleAndQualityChanges() {
    using namespace adic;
    constexpr int block = 127;
    CleanStripSettings threeBand;
    threeBand.style = StripStyle::ThreeBand;
    threeBand.maximumLookaheadMs = 5;
    threeBand.lookaheadMs = 2.5f;
    threeBand.dynamics.holdMs = 11.f;
    threeBand.dynamics.thresholdDb = -36.f;
    threeBand.dynamics.stereoLink = .65f;
    auto render = [&](QualityStrip& strip) {
        std::vector<float> result;
        for (int start = 0; start < block * 16; start += block) {
            std::array<float, block> l, r;
            for (int i = 0; i < block; ++i) {
                l[i] = .42f * std::sin(float(start + i) * .19f);
                r[i] = .24f * std::cos(float(start + i) * .071f);
            }
            check(strip.process(l.data(), r.data(), nullptr, nullptr, block, nullptr, nullptr), "shared Hold processing");
            result.insert(result.end(), l.begin(), l.end());
            result.insert(result.end(), r.begin(), r.end());
        }
        return result;
    };
    auto strip = std::make_unique<QualityStrip>();
    check(strip->prepare(48000., block, threeBand, 0), "three-band history preparation");
    const auto initial = render(*strip);
    auto fullBand = threeBand;
    fullBand.style = StripStyle::Clean;
    check(strip->configure(fullBand, 2), "full-band Hold after three-band Hold");
    const auto changed = render(*strip);
    check(changed != initial, "different style produced different audio");
    check(strip->configure(threeBand, 0), "restore three-band Hold and lookahead");
    check(render(*strip) == initial, "reselected bank must start with its own empty histories");
}

void sourceCrossfadeAcrossStyles() {
    using namespace adic;
    constexpr int block = 64, rate = 48000, fadeFrames = rate / 50;
    for (int style = 0; style <= int(StripStyle::Pumping); ++style) {
        CleanStripSettings settings;
        settings.style = static_cast<StripStyle>(style);
        auto strip = std::make_unique<CleanStrip>();
        check(strip->prepare(rate, block, settings), "prepare source switch");
        std::array<float, block> programmeL{}, programmeR{}, key{}, outL{}, outR{};
        programmeL.fill(.2f);
        programmeR.fill(.2f);
        key.fill(.6f);
        check(strip->process(programmeL.data(), programmeR.data(), key.data(), key.data(), block),
              "process before changing the key");
        programmeL.fill(.2f);
        programmeR.fill(.2f);
        for (const bool external : {true, false}) {
            settings.external = external;
            check(strip->configure(settings), "change an active detector source");
            for (int pos = 0; pos <= fadeFrames; pos += block) {
                check(strip->renderBaseKey(programmeL.data(), programmeR.data(), key.data(), key.data(),
                                          outL.data(), outR.data(), block), "read changing detector source");
                for (int i = 0; i < block; ++i) {
                    const float fraction = std::min(1.f, float(pos + i) / fadeFrames);
                    const float expected = external ? .2f + .4f * fraction : .6f - .4f * fraction;
                    check(std::abs(outL[i] - expected) < 3.e-6f && std::abs(outR[i] - expected) < 3.e-6f,
                          "detector source changes must use the same time in every style");
                }
            }
        }
    }
}

void internalColourDetectorClock() {
    using namespace adic;
    constexpr int block = 63;
    for (const int quality : {1, 2}) {
        const int factor = 1 << quality;
        CleanStripSettings settings;
        settings.colour = ColourMode::Bright;
        settings.colourBefore = true;
        settings.colourDriveDb = 8.f;
        settings.inputLevel = 1.45f;
        settings.keyGainDb = 5.f;
        settings.keyFilters.bands[0].enabled = true;
        settings.keyFilters.bands[0].shape = adi::mix::key_eq::Shape::LowCut;
        settings.keyFilters.bands[0].frequencyHz = 640.f;
        settings.dynamics.thresholdDb = -32.f;
        settings.dynamics.ratio = 8.f;
        auto product = std::make_unique<QualityStrip>();
        check(product->prepare(48000., block, settings, quality), "prepare colour and conditioned key");
        auto physical = std::make_unique<CleanStrip>();
        check(physical->prepare(48000. * factor, block * factor, settings), "prepare physical-rate comparison");
        adil::Multirate converter;
        converter.prepare(48000., 2, block, factor);
        std::array<float, block> left{}, right{}, expectedL{}, expectedR{};
        for (int n = 0; n < 40; ++n) {
            for (int i = 0; i < block; ++i) {
                left[i] = .68f * std::sin(.082f * (n * block + i));
                right[i] = .53f * std::cos(.019f * (n * block + i));
            }
            const float* input[]{left.data(), right.data()};
            auto high = converter.upsample(input, block);
            check(high && physical->process(high[0], high[1], nullptr, nullptr, block * factor),
                  "process full-rate internal key");
            float* output[]{expectedL.data(), expectedR.data()};
            check(converter.downsample(output, block), "return comparison to host rate");
            check(product->process(left.data(), right.data(), nullptr, nullptr, block, nullptr, nullptr),
                  "process oversampled internal key");
            for (int i = 0; i < block; ++i)
                check(std::abs(left[i] - expectedL[i]) < 2.e-6f && std::abs(right[i] - expectedR[i]) < 2.e-6f,
                      "internal key must hear the coloured programme before key gain and filtering");
        }
    }
}

static void hostDryUsesUnfilteredProgramme() {
    using namespace adic;
    constexpr int frames = 1501;
    const auto sample = [](int frame, int channel) {
        return static_cast<float>((frame * (channel ? 97 : 131) + 21) % 997 - 498) / 1100.f;
    };
    for (const auto rate : {44100., 96000., 768000.}) {
        auto mixed = std::make_unique<QualityStrip>();
        CleanStripSettings settings;
        settings.inputLevel = 2.25f;
        settings.inputBalance = -.35f;
        settings.wetLevel = 0.f;
        settings.outputLevel = .8f;
        settings.outputBalance = .25f;
        settings.dryLevel = .7f;
        settings.dryBalance = .5f;
        settings.colour = ColourMode::Bright;
        settings.colourBefore = true;
        std::array<float, frames> left{}, right{}, bypassL{}, bypassR{}, meter{}, gain{};
        check(mixed->prepare(rate, frames, settings, 0), "prepare parallel dry");
        int cursor = 0, sinceReset = 0, lastQuality = 0;
        for (int part = 0; part < 16; ++part) {
            const int quality = part < 4 ? 0 : (part < 12 ? 1 : 2);
            if (quality != lastQuality) sinceReset = 0;
            lastQuality = quality;
            settings.maximumLookaheadMs = part % 4 < 2 ? 0 : 1;
            settings.lookaheadMs = part % 4 == 3 ? .75f : 0.f;
            check(mixed->configure(settings, quality), "change lookahead or converter with hot dry");
            const int n = part & 1 ? 137 : frames;
            const auto delay = mixed->latency();
            for (int i = 0; i < n; ++i) {
                left[i] = sample(cursor + i, 0);
                right[i] = sample(cursor + i, 1);
            }
            check(mixed->process(left.data(), right.data(), nullptr, nullptr, n, meter.data(), gain.data(),
                                 bypassL.data(), bypassR.data()), "process parallel dry with isolated meters");
            for (int i = 0; i < n; ++i) {
                const bool valid = sinceReset + i >= delay;
                const float l = valid ? sample(cursor + i - delay, 0) : 0.f;
                const float r = valid ? sample(cursor + i - delay, 1) : 0.f;
                const float mid = (r + l) * .5f * .35f;
                const float side = (r - l) * .5f * .7f;
                check(bypassL[i] == l && bypassR[i] == r, "bypass must retain the exact host input and latency");
                check(std::abs(left[i] - (mid - side) * .6f) < 2.e-7f &&
                      std::abs(right[i] - (mid + side) * .8f) < 2.e-7f,
                      "parallel dry must retain the host input, dry M/S, output gain and latency");
            }
            cursor += n;
            sinceReset += n;
        }
    }
}

static void hostDryAutomationAndAudition() {
    using namespace adic;
    constexpr int block = 257;
    constexpr float level = .4f;
    std::array<float, block> left{}, right{};
    for (const auto quality : {0, 1, 2}) {
        CleanStripSettings settings;
        settings.wetLevel = 0.f;
        settings.dryLevel = .5f;
        auto strip = std::make_unique<QualityStrip>();
        check(strip->prepare(48000, block, settings, quality), "prepare dry automation");
        const auto render = [&] {
            left.fill(level); right.fill(-level);
            check(strip->process(left.data(), right.data(), nullptr, nullptr, block, nullptr, nullptr),
                  "render dry motion");
        };
        render();
        settings.dryLevel = 1.5f;
        check(strip->configure(settings, quality), "set dry gain");
        for (int part = 0; part < 32; ++part) {
            render();
            for (int i = 0; i < block; ++i) {
                const auto alpha = std::min(1.f, static_cast<float>(part * block + i) / 7199.f);
                check(std::abs(left[i] - (.5f + alpha) * level) < 2.e-7f &&
                      std::abs(right[i] + (.5f + alpha) * level) < 2.e-7f,
                      "dry automation must advance once per host frame");
            }
        }
        settings.auditionDelta = true;
        settings.dynamics.ratio = 1.f;
        settings.outputLevel = 2.f;
        settings.wetBalance = -.75f;
        check(strip->configure(settings, quality), "select delta with a parallel mix");
        for (int frames = 0; frames < 960 + block; frames += block) render();
        check(std::abs(left.back()) < 1.e-6f && std::abs(right.back()) < 1.e-6f,
              "delta listens to gain reduction ahead of wet, dry and output trims");
    }
}

static void auditionTracksTheHostClock(int rate) {
    CleanStripSettings controls;
    controls.dynamics.ratio = 1.f;
    controls.external = true;
    controls.dryLevel = .5f;
    controls.outputLevel = 2.f;
    auto strip = std::make_unique<QualityStrip>();
    constexpr int block = 127;
    check(strip->prepare(rate, block, controls, 0), "prepare audition transition");
    EnvelopeRamp mix;
    mix.set(0.f, 1.f, static_cast<float>(rate), true);
    std::array<float, block> l{}, r{}, key{};
    const int fadeFrames = rate / 50;
    for (int span : {block, fadeFrames / 15, fadeFrames / 7, fadeFrames / 3, fadeFrames + block, fadeFrames + block}) {
        controls.auditionKey = !controls.auditionKey;
        if (!strip->configure(controls, 0)) throw std::runtime_error("configure audition transition");
        mix.setFixed20ms(controls.auditionKey ? 1.f : 0.f, static_cast<float>(rate), span == block);
        for (int offset = 0; offset < span; offset += block) {
            const int n = std::min(block, span - offset);
            l.fill(.02f); r.fill(.02f); key.fill(-.01f);
            check(strip->process(l.data(), r.data(), key.data(), key.data(), n, nullptr, nullptr), "render audition transition");
            for (int i = 0; i < n; ++i) {
                const float expected = .06f - .07f * mix.next();
                check(std::abs(l[i] - expected) < 2.e-7f && std::abs(r[i] - expected) < 2.e-7f,
                      "key audition includes the complete programme during an interrupted switch");
            }
        }
    }
}

static void verifyMakeupAndDryTaps(StripStyle style, float link) {
    constexpr int size = 127;
    using Channel = std::array<float, size>;
    using Stereo = std::array<Channel, 2>;
    CleanStripSettings controls;
    controls.style = style;
    controls.dynamics.thresholdDb = -19.f;
    controls.dynamics.ratio = 5.f;
    controls.dynamics.attack = .3f;
    controls.dynamics.autoGain = true;
    controls.dynamics.stereoLink = link;
    auto deltaSettings = controls;
    deltaSettings.auditionDelta = true;
    CleanStrip normal, delta, both;
    check(normal.prepare(48000, size, controls) && delta.prepare(48000, size, deltaSettings) &&
          both.prepare(48000, size, deltaSettings), "prepare independent programme and difference arms");
    for (int part = 0; part < 32; ++part) {
        Stereo primary, monitor, simultaneous, tap;
        for (int i = 0; i < size; ++i) {
            const float t = static_cast<float>(i + part * size);
            primary[0][i] = .29f * std::sin(.1f * t);
            primary[1][i] = .18f * std::cos(.031f * t);
        }
        simultaneous = monitor = primary;
        const CleanStrip::DifferenceOutput capture{tap[0].data(), tap[1].data(), true};
        check(normal.process(primary[0].data(), primary[1].data(), nullptr, nullptr, size) &&
              delta.process(monitor[0].data(), monitor[1].data(), nullptr, nullptr, size) &&
              both.process(simultaneous[0].data(), simultaneous[1].data(), nullptr, nullptr, size,
                           nullptr, nullptr, false, false, false, nullptr, &capture), "render independent makeup taps");
        for (std::size_t lane = 0; lane < 2; ++lane)
            for (int i = 0; i < size; ++i) {
                check(std::abs(simultaneous[lane][i] - primary[lane][i]) < 2.e-6f,
                      "programme keeps its makeup through a difference audition");
                check(std::abs(tap[lane][i] - monitor[lane][i]) < 2.e-6f,
                      "difference uses the uncompensated signal");
            }
    }
}
static void checkThreeBandDryAutomation(int quality) {
    constexpr int block = 63;
    CleanStripSettings controls;
    controls.style = StripStyle::ThreeBand;
    controls.dynamics.ratio = 1.f;
    auto wet = std::make_unique<QualityStrip>();
    auto mixed = std::make_unique<QualityStrip>();
    check(wet->prepare(48000, block, controls, quality) && mixed->prepare(48000, block, controls, quality),
          "prepare three-band dry automation");
    EnvelopeRamp gain;
    gain.set(0.f, 100000.f, 48000.f, true);
    for (int part = 0; part < 190; ++part) {
        if (part == 13 || part == 31 || part == 97 || part == 172) {
            controls.dryLevel = part == 13 ? .83f : part == 31 ? .15f : part == 97 ? 0.f : .7f;
            gain.set(controls.dryLevel, 100000.f, 48000.f, false);
            check(mixed->configure(controls, quality), "retarget parallel dry level");
        }
        std::array<float, block> left, right, sumL, sumR;
        for (int i = 0; i < block; ++i) {
            const float t = static_cast<float>(part * block + i);
            left[i] = .41f * std::sin(.51f * t);
            right[i] = .27f * std::cos(.017f * t);
        }
        sumL = left;
        sumR = right;
        check(wet->process(left.data(), right.data(), nullptr, nullptr, block, nullptr, nullptr) &&
              mixed->process(sumL.data(), sumR.data(), nullptr, nullptr, block, nullptr, nullptr),
              "render unmuting and reversed dry moves");
        for (int i = 0; i < block; ++i) {
            const float level = 1.f + gain.next();
            check(std::abs(left[i] * level - sumL[i]) < 4.e-7f &&
                  std::abs(right[i] * level - sumR[i]) < 4.e-7f,
                  "parallel gain follows the host clock after crossover decimation");
        }
    }
}
static void checkThreeBandDryPhase() {
    constexpr int size = 128;
    CleanStripSettings wet;
    wet.style = StripStyle::ThreeBand;
    wet.dynamics.ratio = 1.f;
    auto parallel = wet;
    parallel.dryLevel = .75f;
    CleanStrip first, second;
    check(first.prepare(48000, size, wet) && second.prepare(48000, size, parallel), "prepare phase-aligned dry");
    std::array<float, size> l{}, r{}, pl{}, pr{};
    l[9] = .63f;
    r[22] = -.22f;
    pl = l;
    pr = r;
    check(first.process(l.data(), r.data(), nullptr, nullptr, size) &&
          second.process(pl.data(), pr.data(), nullptr, nullptr, size), "render crossover impulse");
    check(std::abs(l[10]) > .01f, "crossover has a measurable impulse tail");
    for (int i = 0; i < size; ++i)
        check(std::abs(pl[i] - 1.75f * l[i]) < 2.e-7f && std::abs(pr[i] - 1.75f * r[i]) < 2.e-7f,
              "three-band parallel signal follows the crossover phase on both channels");
}

static void differenceAuditionTracksTheHostClock(int rate) {
    constexpr int block = 127;
    CleanStripSettings controls;
    controls.dynamics.ratio = 1.f;
    controls.outputLevel = 2.f;
    controls.dryLevel = .5f;
    auto strip = std::make_unique<QualityStrip>();
    check(strip->prepare(rate, block, controls, 0), "prepare difference audition");
    std::array<float, block> left, right;
    EnvelopeRamp audible;
    audible.setFixed20ms(0.f, static_cast<float>(rate), true);
    const int fadeFrames = rate / 50;
    float programme = .06f;
    const auto render = [&](int frames) {
        for (int begin = 0; begin < frames; begin += block) {
            const int count = std::min(block, frames - begin);
            left.fill(.02f);
            right.fill(-.02f);
            check(strip->process(left.data(), right.data(), nullptr, nullptr, count, nullptr, nullptr),
                  "render difference audition");
            for (int i = 0; i < count; ++i) {
                const float expected = programme * (1.f - audible.next());
                check(std::abs(left[i] - expected) < 2.e-7f && std::abs(right[i] + expected) < 2.e-7f,
                      "difference audition must fade from the current stereo programme mix");
            }
        }
    };
    render(block);
    for (const int frames : {fadeFrames / 15, fadeFrames / 7, 2 * fadeFrames, 2 * fadeFrames}) {
        controls.auditionDelta = !controls.auditionDelta;
        check(strip->configure(controls, 0), "change difference audition");
        audible.setFixed20ms(controls.auditionDelta ? 1.f : 0.f, static_cast<float>(rate), false);
        render(frames);
    }
    controls.auditionDelta = true;
    check(strip->configure(controls, 0), "audition the difference until settled");
    audible.setFixed20ms(1.f, static_cast<float>(rate), false);
    render(2 * fadeFrames);
    controls.wetLevel = 3.5f;
    check(strip->configure(controls, 0), "change wet level during difference audition");
    render(11);
    controls.auditionDelta = false;
    check(strip->configure(controls, 0), "restore the current wet level on re-entry");
    audible.setFixed20ms(0.f, static_cast<float>(rate), false);
    programme = .16f;
    render(2 * fadeFrames);
    controls.auditionDelta = true;
    check(strip->configure(controls, 0), "settle before changing stereo wet balance");
    // The difference is silent for this input at a one-to-one ratio.
    for (int i = 0; i < 2 * fadeFrames; i += block) {
        left.fill(.02f);
        right.fill(-.02f);
        check(strip->process(left.data(), right.data(), nullptr, nullptr, block, nullptr, nullptr),
              "hold the difference monitor");
    }
    controls.wetBalance = -.5f;
    controls.auditionDelta = false;
    check(strip->configure(controls, 0), "restore wet gain and balance");
    EnvelopeRamp side;
    side.set(3.5f, 100000.f, static_cast<float>(rate), true);
    side.set(1.75f, 100000.f, static_cast<float>(rate), false);
    for (int i = 0; i < 2 * fadeFrames; i += block) {
        left.fill(.02f);
        right.fill(-.02f);
        check(strip->process(left.data(), right.data(), nullptr, nullptr, block, nullptr, nullptr),
              "render re-entry with a nonzero wet balance");
        for (int j = 0; j < block; ++j) {
            const float fade = std::min(1.f, static_cast<float>(i+j) / static_cast<float>(fadeFrames));
            const float expected = .04f * (side.next() + .5f) * fade;
            check(std::abs(left[j] - expected) < 3.e-7f && std::abs(right[j] + expected) < 3.e-7f,
                  "stereo wet balance resumes from the unpanned level");
        }
    }
}

static void changingAuditionPreservesTheRunningDetectorTap() {
    CleanStripSettings controls;
    controls.maximumLookaheadMs = 20;
    controls.lookaheadMs = 5.f;
    CleanStrip strip;
    check(strip.prepare(48000., 32, controls), "prepare detector tap");
    std::array<float, 32> l{}, r{};
    check(strip.process(l.data(), r.data(), nullptr, nullptr, 32), "start detector tap");
    check(strip.detectorLatency() == 720, "normal key tap uses the requested advance");
    controls.auditionKey = true;
    check(strip.configure(controls) && strip.detectorLatency() == 720, "audition keeps the running key tap");
    controls.lookaheadMs = 10.f;
    check(strip.configure(controls) && strip.detectorLatency() == 960, "editing lookahead in audition aligns the key");
    controls.auditionKey = false;
    check(strip.configure(controls) && strip.detectorLatency() == 960, "returning from audition keeps the edited tap");
    controls.maximumLookaheadMs = 10;
    check(strip.configure(controls) && strip.detectorLatency() == 0, "editing the normal maximum restores the advance");
}

static void settledKeyParksProgrammeInterpolationAtItsFinalTile() {
    constexpr int block = 256;
    CleanStripSettings controls;
    controls.external = true;
    controls.dynamics.ratio = 1.f;
    auto switched = std::make_unique<QualityStrip>();
    auto continuous = std::make_unique<QualityStrip>();
    check(switched->prepare(48000., block, controls, 1) && continuous->prepare(48000., block, controls, 1),
          "prepare independent programme clock");
    std::array<float, block> l{}, r{}, referenceL{}, referenceR{}, key{};
    unsigned input = 1;
    for (int tile = 0; tile < 15; ++tile) {
        if (tile == 2 || tile == 10) {
            controls.auditionKey = tile == 2;
            check(switched->configure(controls, 1), "change key monitor");
        }
        for (int i = 0; i < block; ++i) {
            input = input * 1664525u + 1013904223u;
            l[i] = referenceL[i] = static_cast<float>(input >> 12) * 0x1p-21f - .25f;
            r[i] = referenceR[i] = .25f - .5f * l[i];
        }
        check(switched->process(l.data(), r.data(), key.data(), key.data(), block, nullptr, nullptr), "run key monitor");
        if (tile >= 6 && tile < 10) continue;
        check(continuous->process(referenceL.data(), referenceR.data(), key.data(), key.data(), block, nullptr, nullptr),
              "run programme through its audible tiles");
        if (tile < 10) continue;
        for (int i = 0; i < block; ++i) {
            const float gain = std::min(1.f, static_cast<float>((tile - 10) * block + i) / 960.f);
            check(std::abs(l[i] - referenceL[i] * gain) < 2.e-7f && std::abs(r[i] - referenceR[i] * gain) < 2.e-7f,
                  "returning programme keeps the converter samples from its last audible tile");
        }
    }
}

static void wetAndOutputRampsUseTheirOwnClocks() {
    using namespace adic;
    constexpr int rate = 48000, block = 251;
    constexpr float sample = .03125f;
    for (const int quality : {0, 1, 2}) {
        for (const bool useOutput : {false, true}) {
            CleanStripSettings settings;
            settings.dynamics.ratio = 1.f;
            settings.maximumLookaheadMs = 5;
            auto strip = std::make_unique<QualityStrip>();
            check(strip->prepare(rate, block, settings, quality), "prepare wet and output trims");
            std::array<float,block> l{}, r{};
            const int converter = strip->latency() - 240;
            for (int chunk = 0; chunk < 43; ++chunk) {
                if (chunk == 8) {
                    if (useOutput) settings.outputLevel = 2.f;
                    else settings.wetLevel = 2.f;
                    check(strip->configure(settings, quality), "change output or wet gain");
                }
                l.fill(sample); r.fill(sample);
                check(strip->process(l.data(), r.data(), nullptr, nullptr, block, nullptr, nullptr), "render output or wet gain");
                if (chunk < 8) continue;
                for (int i = 0; i < block; ++i) {
                    const int pos = (chunk - 8) * block + i;
                    const auto phase = std::clamp(static_cast<float>(pos) / 7199.f, 0.f, 1.f);
                    const float expected = sample * (1.f + phase);
                    // The final output trim runs on host samples. Wet trim traverses
                    // the downsampler first and must depart from unity later.
                    if (useOutput || quality == 0)
                        check(std::abs(l[i] - expected) < 2.e-7f, "output trim advanced early, late, or on the wrong clock");
                    else if (pos == converter)
                        check(l[i] > sample && l[i] < expected - 1.e-5f, "wet gain must precede the output converter");
                    if (pos > 7500) check(std::abs(l[i] - 2.f * sample) < 2.e-7f, "trim ramp failed to reach its destination");
                }
            }
        }
    }
}

static void inputAndKeyControlsTravelWithTheirSamples() {
    using namespace adic;
    constexpr int block = 64;
    for (const bool listenToKey : {false, true}) {
        CleanStripSettings settings;
        settings.maximumLookaheadMs = 5;
        settings.auditionKey = listenToKey;
        settings.dynamics.ratio = 1.f;
        auto strip = std::make_unique<QualityStrip>();
        check(strip->prepare(48000., block, settings, 0), "prepare delayed controls");
        std::array<float,block> l{}, r{};
        constexpr int event = 2048, delay = 240;
        // The sidechain ramp covers -30 to +30 dB in linear amplitude.
        const int duration = listenToKey ? 1406 : 7197;
        constexpr float target = 7.943282f;
        for (int pos = 0; pos < 4608; pos += block) {
            if (pos == event) {
                if (listenToKey) settings.keyGainDb = 18.f;
                else settings.inputLevel = target;
                check(strip->configure(settings, 0), "retarget delayed gain");
            }
            l.fill(.005f); r.fill(.005f);
            check(strip->process(l.data(), r.data(), nullptr, nullptr, block, nullptr, nullptr), "render delayed control");
            for (int i = 0; i < block; ++i) {
                const int frame = pos + i;
                if (frame < delay + 256) continue;
                const float amount = std::clamp(static_cast<float>(frame - event - delay) / float(duration), 0.f, 1.f);
                const float expected = .005f * (1.f + (target - 1.f) * amount);
                check(std::abs(l[i] - expected) < 2.e-6f && std::abs(r[i] - expected) < 2.e-6f,
                      "input or key trim lost its ramp or moved ahead of the delayed audio");
            }
        }
    }
}

static void dryDecimatorOverwritesItsPast() {
    constexpr int capacity = 127;
    for (const int rate : {44100, 48000, 96000, 384000, 768000}) {
        for (const int factor : {2, 4, 8, 16, 32}) {
            adil::Multirate continuous, parked;
            continuous.prepare(rate, 2, capacity, factor);
            parked.prepare(rate, 2, capacity, factor);
            const int tail = parked.getLatencySamples() + 1;
            std::array<float, capacity> a{}, b{}, c{}, d{};
            auto render = [&](adil::Multirate& filter, int base, int length, float* l, float* r) {
                auto* const* lanes = filter.beginOutput(length);
                check(lanes != nullptr, "obtain high-rate dry tap");
                for (int i = 0; i < length * factor; ++i) {
                    const int t = base * factor + i;
                    lanes[0][i] = float((t * 67) % 541 - 270) / 271.f;
                    lanes[1][i] = float((t * 43) % 997 - 498) / 499.f;
                }
                float* out[]{l,r};
                check(filter.downsample(out, length), "decimate retained crossover history");
            };
            render(continuous, 0, capacity, a.data(), b.data());
            render(parked, 211, capacity, a.data(), b.data());
            for (int pos = 0; pos < tail; pos += capacity) {
                const int n = std::min(tail - pos, capacity);
                render(continuous, capacity + pos, n, a.data(), b.data());
                render(parked, capacity + pos, n, nullptr, nullptr);
            }
            render(continuous, capacity + tail, capacity, a.data(), b.data());
            render(parked, capacity + tail, capacity, c.data(), d.data());
            check(a == c && b == d, "finite decimator priming must reproduce both channels exactly");
        }
    }
}

static void leavingThreeBandListenKeepsTheKeyInterpolator(int quality) {
    constexpr int frames = 173;
    CleanStripSettings settings;
    settings.style = StripStyle::ThreeBand;
    settings.auditionKey = true;
    settings.dynamics.thresholdDb = -24.f;
    settings.dynamics.ratio = 6.f;
    auto shared = std::make_unique<QualityStrip>();
    auto separate = std::make_unique<QualityStrip>();
    // A unity bell exercises the dedicated key converter with the same audio.
    auto conditioned = settings;
    conditioned.keyFilters.bands[0].enabled = true;
    check(shared->prepare(48000, frames, settings, quality) &&
          separate->prepare(48000, frames, conditioned, quality), "prepare shared and dedicated key converters");
    for (int part = 0; part < 33; ++part) {
        if (part == 17) {
            settings.external = true;
            settings.auditionKey = false;
            conditioned.external = true;
            conditioned.auditionKey = false;
            check(shared->configure(settings, quality) && separate->configure(conditioned, quality),
                  "switch key source and return to programme together");
        }
        std::array<float, frames> a{}, b{};
        for (int i = 0; i < frames; ++i) {
            const float t = float(part*frames+i);
            a[i] = .19f + .073f*std::sin(.029f*t);
            b[i] = .23f + .061f*std::cos(.037f*t);
        }
        auto c = a, d = b, keyL = a, keyR = b;
        check(shared->process(a.data(), b.data(), keyL.data(), keyR.data(), frames, nullptr, nullptr) &&
              separate->process(c.data(), d.data(), keyL.data(), keyR.data(), frames, nullptr, nullptr),
              "render both sides of the monitor fade");
        for (int i = 0; i < frames; ++i)
            check(std::abs(a[i]-c[i]) < 1.e-6f && std::abs(b[i]-d[i]) < 1.e-6f,
                  "returning from key listen must keep the shared interpolator's input history");
    }
}

static void threeBandKeepsProgrammePhaseWhileListening(int quality) {
    using namespace adic;
    constexpr int block = 128;
    CleanStripSettings settings;
    settings.style = StripStyle::ThreeBand;
    settings.dynamics.ratio = 1.f;
    settings.external = true;
    auto listen = std::make_unique<QualityStrip>();
    auto ordinary = std::make_unique<QualityStrip>();
    check(listen->prepare(48000, block, settings, quality) && ordinary->prepare(48000, block, settings, quality),
          "prepare three-band monitor return");
    std::array<float, block> l{}, r{}, plainL{}, plainR{}, key{};
    for (int part = 0; part < 64; ++part) {
        if (part == 24 || part == 48) {
            settings.auditionKey = part == 24;
            check(listen->configure(settings, quality), "toggle physical key monitor");
        }
        for (int i = 0; i < block; ++i) {
            const int frame = part * block + i;
            l[i] = plainL[i] = float(((frame * 67) % 499) - 249) / 1000.f;
            r[i] = plainR[i] = float(((frame * 43) % 293) - 146) / 1000.f;
        }
        check(listen->process(l.data(), r.data(), key.data(), key.data(), block, nullptr, nullptr)
              && ordinary->process(plainL.data(), plainR.data(), key.data(), key.data(), block, nullptr, nullptr),
              "render programme and monitor");
        if (part < 49) continue;
        for (int i = 0; i < block; ++i) {
            const float fade = std::min(float((part - 48) * block + i) / 960.f, 1.f);
            check(std::abs(l[i] - fade * plainL[i]) < 2.e-6f && std::abs(r[i] - fade * plainR[i]) < 2.e-6f,
                  "settled key listen replayed pre-audition input through the crossover");
        }
    }
}

static void movingProgrammeDelayPrecedesRateConversion() {
    using namespace adic;
    constexpr int block = 137;
    const auto sample = [](int frame, int lane) {
        return frame < 0 ? 0.f : static_cast<float>((frame * (lane * 36 + 81) + 43) % 997 - 498) / 1250.f;
    };
    for (const int quality : {0, 1, 2, 5}) {
        for (const bool external : {false, true}) {
            CleanStripSettings settings;
            settings.external = external;
            settings.dynamics.ratio = 4.f;
            settings.dynamics.thresholdDb = -24.f;
            auto changing = std::make_unique<QualityStrip>(), fixed = std::make_unique<QualityStrip>();
            check(changing->prepare(48000, block, settings, quality) && fixed->prepare(48000, block, settings, quality),
                  "prepare moving wet delay and timeline oracle");
            std::array<float,block> a{}, b{}, c{}, d{}, kL{}, kR{}, earlierKL{}, earlierKR{};
            for (int part = 0; part < 48; ++part) {
                settings.maximumLookaheadMs = part < 8 ? 0 : part < 20 ? 20 : part < 29 ? 0 : part < 39 ? 5 : 1;
                check(changing->configure(settings, quality), "retarget running programme and key taps");
                const int delay = Lookahead::latencyFor(48000., settings.maximumLookaheadMs);
                for (int i = 0; i < block; ++i) {
                    const int pos = part * block + i;
                    a[i] = sample(pos, 0); b[i] = sample(pos, 1);
                    c[i] = sample(pos - delay, 0); d[i] = sample(pos - delay, 1);
                    kL[i] = sample(pos, 2); kR[i] = sample(pos, 3);
                    earlierKL[i] = sample(pos - delay, 2); earlierKR[i] = sample(pos - delay, 3);
                }
                check(changing->process(a.data(), b.data(), kL.data(), kR.data(), block, nullptr, nullptr),
                      "render moving wet delay");
                check(fixed->process(c.data(), d.data(), earlierKL.data(), earlierKR.data(), block, nullptr, nullptr),
                      "render delayed programme and independent key");
                check(a == c && b == d, "switching delay must feed the selected host frames to the converters and detector");
            }
        }
    }
}

static void heldGainAfterPlateaus() {
    using namespace adi::mix::compressor;
    constexpr std::size_t frames = 2048;
    constexpr std::size_t window = 48;
    std::array<float,frames> raw{}, expected{};
    double envelope = 0.;
    for (std::size_t i = 0; i < frames; ++i) {
        const auto phase = i % 431;
        raw[i] = phase < 61 ? 0.f : phase < 131 ? static_cast<float>(phase - 60) * .25f
              : phase < 213 ? 17.5f : phase < 336 ? 3.25f : static_cast<float>((phase * 7) % 31);
        const auto begin = i > window ? i - window : 0;
        const float held = *std::max_element(raw.begin() + begin, raw.begin() + i + 1);
        const float samples = (held * .0001f) * 48000.f;
        const float exponent = samples > 0.f ? -2.3025851249694824f / samples : -88.f;
        const float release = 1.f - adic::envelope_math::amplitudeFromLog(exponent);
        const double delta = static_cast<double>(held) - envelope;
        envelope += delta * (delta > 0. ? 1. : static_cast<double>(release));
        expected[i] = adic::envelope_math::amplitudeFromLog(-static_cast<float>(envelope) * .115129254758358f);
    }
    struct Sequence { const float* data; std::array<std::size_t,2> offset{}; };
    const auto checkStream = [&](Core& core, const Settings& controls) {
        Sequence sequence{raw.data()};
        Core::Detector detector{&sequence, [](void*, float, std::size_t) noexcept { return 1.f; },
            [](void* state, float, std::size_t channel) noexcept -> double {
                auto& s = *static_cast<Sequence*>(state);
                return s.data[s.offset[channel]++];
            }};
        for (std::size_t pos = 0; pos < frames;) {
            std::array<float,127> l{}, r{}; l.fill(1.f); r.fill(1.f);
            float* out[]{l.data(), r.data()};
            const float* key[]{l.data(), r.data()};
            const auto count = static_cast<int>(std::min(frames-pos, l.size()));
            check(core.processWithDetector(core.beginBlock(count), count, out, key, controls, detector)==Status::Ok,
                  "render known held reductions");
            for (int i = 0; i < count; ++i) {
                check(l[i] == expected[pos + i] && r[i] == l[i], "held plateau and release retain sample gains");
            }
            pos += static_cast<std::size_t>(count);
        }
    };
    Settings controls; controls.holdMs = 1.f; controls.ratio = 4.f;
    Core core;
    check(core.prepare({48000.,127,2}, controls) == Status::Ok, "prepare held plateau");
    checkStream(core, controls);
    core.reset();
    checkStream(core, controls);
}
int main() {
    try {
        for (const int quality : {1,2,3,4,5}) leavingThreeBandListenKeepsTheKeyInterpolator(quality);
        postCircuitReceivesTheBandSumBeforeItsOutputGain(false);
        postCircuitReceivesTheBandSumBeforeItsOutputGain(true);
        vocalTimingBeforeFirstReduction();
        vocalTimingAtLargeBlockBoundary();
        heldGainAfterPlateaus();
        for (int quality : {0, 1, 2, 5}) generatedDetectorEdge(quality);
        threeBandGateSelection();
        checkAuditionTransition();
        sourceCrossfadeAcrossStyles();
        hostDryUsesUnfilteredProgramme();
        movingProgrammeDelayPrecedesRateConversion();
        inputAndKeyControlsTravelWithTheirSamples();
        wetAndOutputRampsUseTheirOwnClocks();
        changingAuditionPreservesTheRunningDetectorTap();
        settledKeyParksProgrammeInterpolationAtItsFinalTile();
        for (int rate : {44100, 48000, 768000}) auditionTracksTheHostClock(rate);
        for (int rate : {44100, 48000, 768000}) differenceAuditionTracksTheHostClock(rate);
        hostDryAutomationAndAudition();
        internalColourDetectorClock();
        for (const int quality : {0, 1}) {
            const auto bypass = render(48000., quality, 257);
            for (const auto colour : {ColourMode::Tube, ColourMode::Diode, ColourMode::Bright}) {
                const auto pre = render(48000., quality, 257, StripStyle::Clean, colour, true);
                const auto post = render(48000., quality, 257, StripStyle::Clean, colour, false);
                const auto recalled = render(48000., quality, 257, StripStyle::Clean, colour, true);
                check(pre.latency == bypass.latency && post.latency == bypass.latency,
                      "Colour changed reported latency");
                check(pre.pcm == recalled.pcm, "Fresh colour instance failed to recall its seed");
                check(pre.pcm != post.pcm && pre.pcm != bypass.pcm && post.pcm != bypass.pcm,
                      "Colour or its routing did not affect programme audio");
            }
        }
          for (auto mode : {ColourMode::Tube, ColourMode::Diode, ColourMode::Bright})
              for (bool pre : {false, true}) movingColourDrive(mode, pre);
          copyDryOnlyWhenNeeded();
        recoverSharedHistoryAfterStyleAndQualityChanges();
        for (const int rate : {44100,48000,96000})
            for (const int quality : {0,1,3,5})
                for (auto style : {StripStyle::Smooth, StripStyle::Valve})
                    checkKeySourceChange(rate, quality, style);
        checkThreeBandDryPhase();
        dryDecimatorOverwritesItsPast();
        for (int q : {0, 1, 2, 5}) {
            checkThreeBandDryAutomation(q);
            threeBandKeepsProgrammePhaseWhileListening(q);
        }
        for (const auto style : {StripStyle::Upward, StripStyle::ThreeBand})
            for (const float link : {.3f, 1.f, 1.67f}) verifyMakeupAndDryTaps(style, link);
        keySettingsReset();
        changeKeyOnAPlayingBand();
        for (const int rate : {44100, 48000, 96000, 384000, 768000})
            for (const int quality : {1, 3, 5}) checkDetectorBeforeInterpolation(rate, quality, 127);
        for (const int rate : {44100,48000,88200,96000,176400,192000,352800,384000,705600,768000})
            for (int multiplier : {1,2,4,8,16,32}) {
                automaticKeyLevel(double(rate) * multiplier);
                movingAutomaticKeyLevel(double(rate) * multiplier);
            }
        for (const int rate : {44100, 48000, 96000, 768000}) {
            linkMonitorRamp(rate, 113);
            keyMonitorReleasesAtItsProcessingRate(rate);
        }
        for (const int rate : {44100,48000,88200,96000,176400,192000,352800,384000,705600,768000})
            for (const int q : {0,2,5}) {
                for (auto style : {StripStyle::Clean, StripStyle::Mastering, StripStyle::Versatile, StripStyle::ThreeBand}) {
                    const auto a = render(rate,q,257,style), b = render(rate,q,63,style);
                    double difference = 0.;
                    for (std::size_t channel = 0; channel < a.pcm.size(); ++channel) {
                        check(a.pcm[channel].size() == b.pcm[channel].size(), "partition render length");
                        for (std::size_t i = 0; i < a.pcm[channel].size(); ++i)
                            difference = std::max(difference,
                                std::abs(static_cast<double>(a.pcm[channel][i]) - b.pcm[channel][i]));
                    }
                    // At the start of a very quiet band, the detector's silence decision
                    // depends on its block. Bound that difference in full-scale amplitude.
                    const double limit = style == StripStyle::ThreeBand ? 1.e-9 : 0.;
                    if (a.latency != b.latency || difference > limit)
                        throw std::runtime_error("split blocks changed audio or delay at " + std::to_string(rate) +
                            " Hz, " + std::to_string(1 << q) + "x, style " + std::to_string(int(style)));
                }
            }
        std::cout << "240 quality runs across ten host rates passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
