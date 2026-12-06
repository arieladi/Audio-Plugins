// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Engines/ThreeBandStyle.h"
#include "Engines/TriggerKey.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace {
void require(bool good, const char *message) {
    if (!good) throw std::runtime_error(message);
}
void midSideLinkKeepsGainAndMakeupOnTheirOwnClocks() {
    using Mode = adi::mix::compressor::LinkMode;
    adic::ThreeBandStyle unchanged, edited;
    constexpr float threshold = -21.6f, ratio = 6.f, attack = .2f;
    for (auto* style : {&unchanged, &edited})
        require(style->prepare(48000.) && style->configure(threshold, ratio, 60.f, attack, .28f)
                && style->setStereoLink(1.f, Mode::Mid), "configure aligned detectors");
    std::array<float, 256> left{}, right{};
    left.fill(.23f);
    right.fill(-.57f);
    for (int i = 0; i < 12; ++i) {
        auto a = left, b = right, c = left, d = right;
        require(unchanged.processStereo(a, b) && edited.processStereo(c, d), "prime both perspectives");
    }
    require(edited.setStereoLink(2.f, Mode::Mid), "select the mid axis");
    auto a = left, b = right, c = left, d = right;
    require(unchanged.processStereo(a, b) && edited.processStereo(c, d), "render the first moving axis sample");
    const float headroom = 1.f + threshold / 36.f;
    const float makeup = std::pow(10.f, -.6f * 36.f * std::sqrt(attack)
                                        * headroom * (1.f - 1.f / ratio) / 20.f);
    require(std::abs((c[0] + d[0]) - (a[0] + b[0])) < 3.e-6f,
            "the newly selected axis starts with the existing detector gain");
    require(std::abs((c[0] - d[0]) * makeup - (a[0] - b[0])) < 3.e-6f,
            "the complementary output receives the destination makeup at the first sample");
}
void changingStereoTopologySettlesPendingMakeup() {
    using Mode = adi::mix::compressor::LinkMode;
    const auto check = [](float initial, float next, bool expectSettled) {
        adic::ThreeBandStyle style;
        require(style.prepare(48000.) && style.configure(-21.6f, 6.f, 60.f, .2f, .28f)
                && style.setStereoLink(initial, Mode::Mid), "prepare three-band stereo routing");
        std::array<float, 1104> left{}, right{};
        require(style.processStereo(left, right), "establish initial makeup");
        require(style.configure(-21.6f, 9.f, 60.f, .2f, .28f), "start moving makeup");
        adic::EnvelopeRamp before, after;
        require(style.processStereo(left, right, false, nullptr, nullptr, &before)
                && before.remaining() > static_cast<int>(left.size()), "ratio edit starts a gain ramp");
        require(style.setStereoLink(next, Mode::Mid)
                && style.processStereo(left, right, false, nullptr, nullptr, &after), "apply link edit");
        require(after.target == before.target, "link edit preserves the ratio target");
        if (expectSettled)
            require(after.current() == before.target && after.remaining() == 0, "new topology takes current ratio immediately");
        else
            require(after.remaining() == before.remaining() - static_cast<int>(left.size()),
                    "continuing topology preserves the remaining gain ramp");
    };
    check(.7f, 1.f, true);
    check(1.f, .7f, true);
    check(.7f, 1.002f, true);
    check(1.002f, .7f, true);
    check(.3f, .9f, false);
    check(1.f, 1.f, false);
}
void aBriefSharedDetectorKeepsBothReleaseHistories() {
    constexpr std::size_t frames = 7200;
    constexpr std::size_t moveUp = 4096;
    constexpr std::size_t moveDown = 4640;
    using Mode = adi::mix::compressor::LinkMode;
    auto run = [&](bool swapKey) {
        adic::ThreeBandStyle engine;
        require(engine.prepare(48000) && engine.configure(-28.f, 6.f, 60.f, .2f, .28f, false, false, 0.f, 1.f) &&
                engine.setStereoLink(0.f, Mode::Mid), "prepare independently held stereo detectors");
        std::array<std::vector<float>, 2> output{std::vector<float>(frames), std::vector<float>(frames)};
        std::array<std::vector<float>, 2> key{std::vector<float>(frames), std::vector<float>(frames)};
        for (std::size_t i = 0; i < frames; ++i) {
            const auto t = static_cast<double>(i) / 48000.;
            output[0][i] = output[1][i] = static_cast<float>(.26 + .13 * std::sin(2. * 3.141592653589793 * 211. * t));
            key[swapKey ? 1 : 0][i] = static_cast<float>(.15 + .17 * std::sin(2. * 3.141592653589793 * 317. * t));
            key[swapKey ? 0 : 1][i] = static_cast<float>(.52 * std::cos(2. * 3.141592653589793 * 733. * t) - .09);
        }
        for (std::size_t i = 0; i < frames; i += 32) {
            if (i == moveUp) require(engine.setStereoLink(1.84f, Mode::Mid), "move into the shared detector");
            if (i == moveDown) require(engine.setStereoLink(.36f, Mode::Mid), "turn back before the move settles");
            require(engine.processStereo(std::span(output[0]).subspan(i, 32), std::span(output[1]).subspan(i, 32),
                                         std::span(key[0]).subspan(i, 32), std::span(key[1]).subspan(i, 32),
                                         adi::mix::compressor::KeySource::Internal), "render interrupted detector move");
        }
        return output;
    };
    const auto normal = run(false);
    const auto swapped = run(true);
    bool distinct = false;
    for (std::size_t i = moveDown + 128; i < frames; ++i) {
        distinct = distinct || std::abs(normal[0][i] - normal[1][i]) > 1.e-4f;
        require(std::abs(normal[0][i] - swapped[1][i]) < 2.e-6f &&
                std::abs(normal[1][i] - swapped[0][i]) < 2.e-6f,
                "the right envelope follows the shared key throughout the brief M/S excursion");
    }
    require(distinct, "the interrupted move retains independently measurable envelopes");
}

void firstStereoSplitPreservesLookaheadHistory() {
    using Mode = adi::mix::compressor::LinkMode;
    constexpr std::size_t frames = 12000, split = 7710;
    adic::ThreeBandStyle engine;
    adic::ThreeBandStyle::AnticipationWorkspace ahead;
    require(engine.prepare(48000) && ahead.prepare(48000, 20.f)
            && engine.configure(-25.f, 6.f, 60.f, .2f, .28f)
            && engine.setStereoLink(1.f, Mode::Mid) && engine.setLookahead(14.f, &ahead),
            "prepare linked lookahead history");
    std::vector<float> left(frames);
    for (std::size_t i = 0; i < frames; ++i)
        left[i] = .32f * std::sin(static_cast<float>(i) * .033f) + .08f * std::cos(static_cast<float>(i) * .215f);
    auto right = left;
    auto l = std::span(left), r = std::span(right);
    require(engine.processStereo(l.first(split), r.first(split))
            && engine.setStereoLink(0.f, Mode::Mid)
            && engine.processStereo(l.subspan(split), r.subspan(split)), "unlink the running lookahead detector");
    require(left == right, "dual mono stays identical when splitting a linked lookahead detector");
}

void stereoLinkMovesFromTheCurrentDetectorState() {
    using Mode = adi::mix::compressor::LinkMode;
    const auto render = [](bool move, std::size_t block) {
        adic::ThreeBandStyle engine;
        require(engine.prepare(48000.) && engine.configure(-30.f, 4.f, 60.f, .35f, .285f)
                && engine.setStereoLink(0.f, Mode::Mid), "prepare independent detectors");
        std::vector<float> left(6144), right(6144);
        for (std::size_t i = 0; i < left.size(); ++i) {
            left[i] = .15f + .13f * std::sin(static_cast<float>(i) * .041f);
            right[i] = -.09f + .51f * std::cos(static_cast<float>(i) * .096f);
        }
        constexpr std::size_t edit = 2048;
        require(engine.processStereo(std::span(left).first(edit), std::span(right).first(edit)), "prime stereo detector");
        if (move) require(engine.setStereoLink(1.f, Mode::Mid), "move both detectors to linked");
        for (std::size_t pos = edit; pos < left.size(); pos += block) {
            const auto count = std::min(block, left.size() - pos);
            require(engine.processStereo(std::span(left).subspan(pos, count), std::span(right).subspan(pos, count)),
                    "follow the stereo link edit");
        }
        return left;
    };
    const auto fixed = render(false, 257), linked = render(true, 257), reblocked = render(true, 37);
    require(fixed[2048] == linked[2048], "the first edited sample retains its original gain");
    require(fixed[3009] != linked[3009], "the stereo link edit reaches the detector");
    require(linked == reblocked, "a link edit follows the same sample clock with split callbacks");
}

void exciterResumesAfterItsLastMixedTile() {
    for (const int tile : {256, 64}) {
        adic::TriggerRouter switched, continuous;
        std::array<float, 256> clock{}, mixL{}, mixR{};
        const auto render = [&](adic::TriggerRouter& router, int frames) {
            const float* left = nullptr;
            const float* right = nullptr;
            router.route(left, right, clock.data(), 1.f, mixL.data(), mixR.data(), frames, tile);
            return left ? left[frames - 1] : 0.f;
        };
        switched.select(3, 48000.f, true);
        continuous.select(3, 48000.f, true);
        require(render(switched, 256) == render(continuous, 256), "align the two trigger streams");
        switched.select(1, 48000.f, true);
        for (int block = 0; block < 4; ++block) {
            render(switched, 256);
            // At 48 kHz the fade ends 192 samples into the fourth callback.
            // A smaller processing tile finishes there; a 256-frame tile runs to its end.
            render(continuous, block == 3 && tile == 64 ? 192 : 256);
        }
        for (int block = 0; block < 7; ++block) render(switched, 127);
        switched.select(3, 48000.f, true);
        for (int block = 0; block < 4; ++block) {
            render(switched, 256);
            render(continuous, 256);
        }
        for (int frame = 0; frame < 32; ++frame)
            require(render(switched, 1) == render(continuous, 1),
                    "a parked trigger resumes at the sample after its final mixed tile");
    }
}
void repeatedSettingsKeepMotion() {
    constexpr int block = 79;
    adic::ThreeBandStyle once, repeated, steady;
    const auto apply = [](adic::ThreeBandStyle& style, bool moved) {
        return moved ? style.configure(-18.f, 9.f, 3.f, .95f, .65f, false, false, 7.2f, .6f)
                     : style.configure(-30.f, 4.f, 60.f, .35f, .3f, false, false, 0.f, 1.f);
    };
    for (auto* style : {&once, &repeated, &steady}) {
        require(style->prepare(48000.) && apply(*style, false), "prepare moving settings");
    }
    bool changed = false;
    for (int callback = 0; callback < 180; ++callback) {
        constexpr int event = 48;
        if (callback == event) require(apply(once, true), "change controls in flight");
        if (callback >= event) require(apply(repeated, true), "repeat automation target");
        std::array<float, block> left, right;
        for (int i = 0; i < block; ++i) {
            left[i] = .42f * std::sin(float(callback * block + i) * .085f);
            right[i] = .34f * std::cos(float(callback * block + i) * .17f);
        }
        auto twiceL = left, twiceR = right, steadyL = left, steadyR = right;
        require(once.processStereo(left, right) && repeated.processStereo(twiceL, twiceR) &&
                steady.processStereo(steadyL, steadyR), "render automation");
        require(left == twiceL && right == twiceR, "repeated setters must not restart ongoing ramps");
        if (callback == event)
            require(std::abs(left[0] - steadyL[0]) < 1.e-7f && std::abs(right[0] - steadyR[0]) < 1.e-7f,
                    "automation starts from the current state");
        if (callback > event) changed |= std::abs(left.back() - steadyL.back()) > .01f;
    }
    require(changed, "updated controls reach programme output");
}
void shorteningHoldKeepsTheRecentPeakDuringTheTransition() {
    adic::ThreeBandStyle moving, steady;
    adic::ThreeBandStyle::HoldWorkspace movingHistory, steadyHistory;
    using Key = adi::mix::compressor::KeySource;
    require(movingHistory.prepare(48000., 500.f) && steadyHistory.prepare(48000., 500.f),
            "prepare held detectors");
    for (auto* style : {&moving, &steady})
        require(style->prepare(48000.) && style->configure(-40.f, 20.f, 60.f, .1f, 0.f),
                "prepare a fast external detector");
    require(moving.setHold(100.f, &movingHistory) && steady.setHold(100.f, &steadyHistory),
            "set initial Hold");
    std::array<float, 64> key{};
    bool eventuallyReleased = false;
    for (int block = 0; block < 140; ++block) {
        for (std::size_t i = 0; i < key.size(); ++i) {
            const auto frame = block * 64 + static_cast<int>(i);
            key[i] = block < 32 ? .8f * std::sin(static_cast<float>(frame) * .9f) : 0.f;
        }
        std::array<float, 64> left, right;
        left.fill(.25f);
        right.fill(-.15f);
        auto comparisonL = left, comparisonR = right;
        if (block >= 32) require(moving.setHold(0.f, &movingHistory), "shorten Hold");
        require(moving.processStereo(left, right, key, key, Key::External) &&
                steady.processStereo(comparisonL, comparisonR, key, key, Key::External),
                "render held peak after key goes quiet");
        if (block == 33) {
            for (std::size_t i = 0; i < left.size(); ++i)
                require(std::abs(left[i] - comparisonL[i]) < 1.e-5f &&
                        std::abs(right[i] - comparisonR[i]) < 1.e-5f,
                        "shortening Hold keeps the recent peak during the start of the transition");
        }
        if (block > 50 && std::abs(left.back() - comparisonL.back()) > 1.e-4f)
            eventuallyReleased = true;
    }
    require(eventuallyReleased, "shortened Hold releases the key before the original window expires");
}
void detectorDecayContinuesAfterTheReadWindowCloses() {
    constexpr float rate = 48000.f;
    adic::ThreeBandStyle moving, off;
    adic::ThreeBandStyle::HoldWorkspace history;
    require(history.prepare(rate, 500.f), "prepare hold workspace");
    for (auto* style : {&moving, &off})
        require(style->prepare(rate) && style->configure(-32.f, 12.f, 50.f, .1f, 0.f),
                "prepare transient detectors");
    require(moving.setHold(122.f, &history), "set the initial held window");

    float difference = 0.f;
    for (int block = 0; block < 80; ++block) {
        if (block == 8) require(moving.setHold(0.f, &history), "close the window");
        std::array<float, 64> left, right, key{};
        for (std::size_t i = 0; i < key.size(); ++i) {
            const auto phase = static_cast<float>(block * 64 + static_cast<int>(i));
            left[i] = .22f * std::sin(.73f * phase);
            right[i] = left[i];
            if (block >= 40 && block < 44) key[i] = .8f * std::cos(.87f * phase);
        }
        auto otherL = left, otherR = right;
        require(moving.processStereo(left, right, key, key) && off.processStereo(otherL, otherR, key, key),
                "process a burst after the read window reaches zero");
        if (block >= 40)
            for (std::size_t i = 0; i < left.size(); ++i)
                difference = std::max(difference, std::abs(left[i] - otherL[i]));
    }
    require(difference > .0001f, "the decay control still follows the late burst");
}
void openingHoldCanReadTheEarlierExternalKey() {
    adic::ThreeBandStyle tracked, fresh;
    adic::ThreeBandStyle::HoldWorkspace trackedHistory, freshHistory;
    require(trackedHistory.prepare(48000., 500.f) && freshHistory.prepare(48000., 500.f),
            "prepare detector histories");
    for (auto* style : {&tracked, &fresh})
        require(style->prepare(48000.) && style->configure(-32.f, 12.f, 50.f, .1f, 0.f),
                "prepare identical key detectors");
    require(tracked.setHold(0.f, &trackedHistory), "retain raw key while Hold is closed");
    float difference = 0.f;
    for (int block = 0; block < 94; ++block) {
        if (block == 64)
            require(tracked.setHold(500.f, &trackedHistory) && fresh.setHold(500.f, &freshHistory),
                    "open both hold windows");
        std::array<float, 64> left, right, key;
        for (std::size_t i = 0; i < key.size(); ++i) {
            const auto phase = static_cast<float>(block * 64 + static_cast<int>(i));
            key[i] = (block >= 18 && block < 38 ? .72f : .008f) * std::cos(.87f * phase);
            right[i] = left[i] = .22f * std::sin(.73f * phase);
        }
        auto otherL = left, otherR = right;
        require(tracked.processStereo(left, right, key, key) && fresh.processStereo(otherL, otherR, key, key),
                "render identical programme and external keys");
        if (block < 64) require(left == otherL && right == otherR, "recording raw key is transparent");
        else for (std::size_t i = 0; i < left.size(); ++i)
            difference = std::max(difference, std::abs(left[i] - otherL[i]));
    }
    require(difference > .0001f, "the growing window can revisit the earlier external key");
}
void heldTriggerReducesTheHighBand() {
    adic::ThreeBandStyle triggered, filtered;
    for (auto* strip : {&triggered, &filtered}) {
        require(strip->prepare(48000.) && strip->configure(-30.f, 4.f, 60.f, .35f, .285f),
                "prepare an active three-band compressor");
    }
    std::array<float, 256> key;
    key.fill(1.f);
    adic::TriggerRouter router;
    router.select(3, 48000.f, true);
    double triggeredPower = 0., filteredPower = 0.;
    for (int block = 0; block < 160; ++block) {
        std::array<float, 256> l, r;
        for (std::size_t i = 0; i < l.size(); ++i)
            l[i] = r[i] = .18f * static_cast<float>(std::sin(2. * std::numbers::pi * 8000. *
                                                   (block * l.size() + i) / 48000.));
        auto audioL = l, audioR = r;
        using Source = adi::mix::compressor::KeySource;
        std::array<float, 256> pulse, mixL, mixR;
        const float *leftKey = nullptr, *rightKey = nullptr;
        router.route(leftKey, rightKey, pulse.data(), 1.f, mixL.data(), mixR.data(), 256);
        require(triggered.processStereo(l, r, pulse, pulse, Source::External)
                && filtered.processStereo(audioL, audioR, key, key, Source::External),
                "render the same gate as a trigger and as an audio sidechain");
        if (block >= 120) {
            for (std::size_t i = 0; i < l.size(); ++i) {
                triggeredPower += static_cast<double>(l[i]) * l[i];
                filteredPower += static_cast<double>(audioL[i]) * audioL[i];
            }
        }
    }
    require(filteredPower > 0. && triggeredPower < .1 * filteredPower,
            "a held note continues reducing the high band throughout its sustain");
}
void exercise(int hostRate, int factor) {
    const int rate = hostRate * factor;
    adic::ThreeBandStyle style;
    require(style.prepare(rate, factor), "prepare at host rate");
    require(style.configure(-24.f, 4.f, 36.f, .32f, .52f), "valid controls");
    constexpr int length = 1537;
    std::vector<float> source(length);
    for (int i = 0; i < length; ++i)
        source[static_cast<std::size_t>(i)] = static_cast<float>(
            .45 * std::sin(2. * std::numbers::pi * 997. * i / rate));
    auto a = source, b = source;
    require(style.processStereo(a, b), "stereo render");
    require(a == b && a != source, "equal input channels must have identical shaped outputs");
    style.reset();
    auto c = source, d = source;
    // The first quiet interval may use the initial unaveraged key. Compare splits after warm-up.
    constexpr std::size_t warm = 1024;
    require(style.processStereo(std::span(c).first(warm), std::span(d).first(warm)), "warm key history");
    for (std::size_t p = warm; p < c.size();) {
        const auto n = std::min<std::size_t>(113, c.size() - p);
        require(style.processStereo(std::span(c).subspan(p, n), std::span(d).subspan(p, n)),
                "odd callback render");
        p += n;
    }
    for (std::size_t i = 0; i < c.size(); ++i)
        require(std::abs(a[i] - c[i]) <= 1.e-6f && c[i] == d[i], "odd callback audio continuity");
    style.reset();
    auto refL = source, refR = source;
    refL[12] = refR[12] = 0.f;
    require(style.processStereo(refL, refR), "finite replacement render");
    style.reset();
    auto faultL = source, faultR = source;
    faultL[12] = std::numeric_limits<float>::quiet_NaN();
    faultR[12] = std::numeric_limits<float>::infinity();
    require(style.processStereo(faultL, faultR) && faultL == refL && faultR == refR,
            "nonfinite input recovery");
    style.reset();
    auto keyedL = source, keyedR = source;
    const std::vector<float> silentKey(length);
    require(!style.processStereo(keyedL, keyedR, std::span(silentKey).subspan(1), silentKey),
            "reject incomplete external key");
    require(style.processStereo(keyedL, keyedR, silentKey, silentKey), "silent external key render");
    style.reset();
    auto loudKeyL = source, loudKeyR = source;
    require(style.processStereo(loudKeyL, loudKeyR, source, source), "independent key render");
    require(loudKeyL != keyedL && loudKeyL == loudKeyR, "changing only the key must change both linked channels");
    style.reset();
    auto unityL = source, unityR = source;
    require(style.configure(-24.f, 1.f, 36.f, .32f, .52f), "unity dynamics");
    require(style.processStereo(unityL, unityR), "split and recombine programme");
    // With a silent key the moving boost is applied in linear gain, while the
    // keyed normaliser reads its transfer at -180 dB with float dB precision.
    constexpr float boost = 36.f * .6f;
    constexpr float staticLevel = -180.f + (36.f * 36.f / 60.f);
    const auto releasedGain = std::pow(10., (double(boost) - (double(staticLevel) + 180.)) / 20.);
    for (std::size_t i = 0; i < source.size(); ++i)
        require(std::abs(keyedL[i] - unityL[i] * releasedGain) < 3.e-7 && keyedL[i] == keyedR[i],
                "fully released external key follows the static floor calibration");
    style.reset();
    require(style.configure(-30.f, 4.f, 60.f, .35f, .285f), "manual makeup");
    auto manualL = source, manualR = source;
    require(style.processStereo(manualL, manualR, source, source), "manual keyed render");
    style.reset();
    require(style.configure(-30.f, 4.f, 60.f, .35f, .285f, true), "auto makeup");
    auto autoL = source, autoR = source;
    require(style.processStereo(autoL, autoR, source, source), "automatic keyed render");
    const auto expectedGain = std::pow(10., 8.947659 / 20.);
    for (std::size_t i = 0; i < source.size(); ++i)
        require(std::abs(autoL[i] - manualL[i] * expectedGain) < 1.e-6 &&
                autoL[i] == autoR[i], "automatic makeup preserves the band envelopes");
    style.reset();
    require(style.configure(-30.f, 4.f, 60.f, .35f, .285f), "return to manual makeup");
    auto againL = source, againR = source;
    require(style.processStereo(againL, againR, source, source) && againL == manualL && againR == manualR,
            "disabling automatic makeup restores the manual path");
    style.reset();
    require(style.configure(-30.f, 4.f, 60.f, .35f, .285f, false, true), "adaptive release");
    auto pulse = source;
    std::fill(pulse.begin() + length / 2, pulse.end(), 0.f);
    auto adaptiveL = source, adaptiveR = source;
    require(style.processStereo(adaptiveL, adaptiveR, pulse, pulse), "keyed adaptive release");
    style.reset();
    require(style.configure(-30.f, 4.f, 60.f, .35f, .285f), "fixed release");
    auto fixedL = source, fixedR = source;
    require(style.processStereo(fixedL, fixedR, pulse, pulse), "keyed fixed release");
    require(adaptiveL == adaptiveR && std::all_of(adaptiveL.begin(), adaptiveL.end(),
                [](float x) { return std::isfinite(x); }), "finite linked adaptive envelope");
    if (hostRate == 48000 && factor == 1)
        require(adaptiveL != fixedL, "adaptive release responds to a falling key");
    require(!style.configure(-12.f, std::numeric_limits<float>::quiet_NaN(), 36.f, .3f, .4f),
            "invalid configuration rejection");
    for (float invalid : {-1.f, 73.f, std::numeric_limits<float>::quiet_NaN()})
        require(!style.configure(-30.f, 4.f, 60.f, .35f, .285f, false, false, invalid),
                "reject invalid soft-knee width");
    for (float width : {24.f, 72.f, 0.f}) {
        style.reset();
        require(style.configure(-30.f, 4.f, 60.f, .35f, .285f, false, false, width),
                "set physical knee width");
        auto shapedL = source, shapedR = source;
        require(style.processStereo(shapedL, shapedR, source, source) && shapedL == shapedR,
                "render linked soft knee");
        if (width == 0.f)
            require(shapedL == manualL, "restoring zero width restores the hard-knee transfer");
        else if (hostRate == 48000 && factor == 1)
            require(shapedL != manualL, "a wide soft knee must change the transfer");
    }
    // Automatic gain is derived from the same soft transfer at full scale.
    // This stereo peak measures that gain independently of the crossover response.
    const auto wideKnee = [&](bool automatic) {
        style.reset();
        require(style.configure(-6.f, 4.f, 60.f, .35f, .285f, automatic, false, 72.f),
                "wide knee near full scale");
        auto left = source, right = source;
        require(style.processStereo(left, right, source, source), "wide knee automatic calibration");
        return *std::max_element(left.begin(), left.end());
    };
    const double above = 42. * 42. / 144.;
    const double below = 23. * 23. / 144.;
    const double upwardSlope = 1. - 1. / (1. + 3.17 * std::sqrt(3. / 99.));
    const double atFullScale = below * upwardSlope - above * .75;
    const double weightedCut = atFullScale * std::exp(-1. - .3125 * .35 * .35) * 1.4;
    const double weightedLift = (1. - std::sqrt(.35)) * .9 * .75 * 36. * .4;
    const double gain = std::pow(10., -(weightedCut + weightedLift) / 20.);
    require(std::abs(wideKnee(true) - gain * wideKnee(false)) <= 4.e-7,
            "soft full-scale transfer determines automatic makeup");
    using Mode = adi::mix::compressor::LinkMode;
    using Source = adi::mix::compressor::KeySource;
    style.reset();
    require(style.configure(-30.f, 4.f, 60.f, .35f, .285f), "programme tap");
    auto referenceL = source, referenceR = source;
    require(style.processStereo(referenceL, referenceR), "internal programme reference");
    style.reset();
    auto reroutedL = source, reroutedR = source;
    const auto cut = source.size() / 3;
    require(style.processStereo(std::span(reroutedL).first(cut), std::span(reroutedR).first(cut)),
            "warm the programme and detector together");
    require(style.processStereo(std::span(reroutedL).subspan(cut), std::span(reroutedR).subspan(cut),
                std::span(source).subspan(cut), std::span(source).subspan(cut), Source::Internal),
            "continue the same internal detector through a separate tap");
    require(reroutedL == referenceL && reroutedR == referenceR, "rewiring an identical detector retains filter history and gain");
    style.reset();
    auto silentL = source, silentR = source;
    require(style.processStereo(silentL, silentR, silentKey, silentKey, Source::Internal),
            "filtered internal key can differ from programme");
    require(silentL == silentR && silentL != referenceL, "the separately supplied key controls the internal detector");
    adic::ThreeBandStyle::HoldWorkspace hold;
    require(!style.setHold(3.f, &hold) && !style.setHold(3.f, nullptr), "hold requires prepared sample history");
    require(hold.prepare(rate, 4.f) && !style.setHold(8.f, &hold), "honour the prepared hold capacity");
    style.reset();
    require(style.setHold(3.f, &hold), "activate the prepared hold");
    auto heldL = source, heldR = source;
    require(style.processStereo(heldL, heldR) && heldL == heldR, "linked held programme");
    if (hostRate == 48000 && factor == 1)
        require(heldL != referenceL, "holding the detector changes compression");
    style.reset();
    auto replayL = source, replayR = source;
    require(style.processStereo(replayL, replayR) && replayL == heldL && replayR == heldR,
            "reset clears all three held envelopes and their history");
    require(style.setHold(0.f, nullptr), "disable hold");
    style.reset();
    replayL = replayR = source;
    require(style.processStereo(replayL, replayR) && replayL == referenceL && replayR == referenceR,
            "release the hold workspace and restore the zero-hold path");
    adic::ThreeBandStyle::AnticipationWorkspace ahead;
    require(!style.setLookahead(2.f, &ahead) && !style.setLookahead(21.f, nullptr), "lookahead rejects unprepared or unsupported settings");
    require(ahead.prepare(rate, 4.f) && style.setLookahead(2.f, &ahead), "enable prepared lookahead");
    style.reset();
    auto aheadL = source, aheadR = source;
    require(style.processStereo(aheadL, aheadR) && aheadL == aheadR, "linked lookahead follows programme");
    if (hostRate == 48000 && factor == 1)
        require(aheadL != referenceL, "lookahead shapes the moving gain within each band");
    style.reset();
    replayL = replayR = source;
    require(style.processStereo(replayL, replayR) && replayL == aheadL && replayR == aheadR,
            "reset clears lookahead peaks and both averaging windows");
    require(style.setLookahead(0.f, nullptr), "disconnect lookahead workspace");
    require(!style.configure(-30.f, 4.f, 60.f, .35f, .285f, false, false, 0.f, 2.01f),
            "reject mix above the supported range");
    require(style.configure(-30.f, 4.f, 60.f, .35f, .285f, true, false, 24.f, 0.f),
            "zero compression amount");
    style.reset();
    auto zeroMixL = source, zeroMixR = source;
    require(style.processStereo(zeroMixL, zeroMixR) && zeroMixL == unityL && zeroMixR == unityR,
            "zero mix leaves the internal three-band sum at unity");
    style.reset();
    zeroMixL = zeroMixR = source;
    require(style.processStereo(zeroMixL, zeroMixR, source, silentKey), "zero amount with a separate key");
    for (std::size_t i = 0; i < source.size(); ++i)
        require(std::abs(zeroMixL[i] - unityL[i] * std::pow(10., -36. / 20.)) < 1.e-7 &&
                zeroMixL[i] == zeroMixR[i], "zero mix retains external-key calibration");
    require(style.configure(-30.f, 4.f, 60.f, .35f, .285f), "hard knee for stereo placement");
    require(!style.setStereoLink(2.1f, Mode::Mid) && !style.setStereoLink(1.f, static_cast<Mode>(99)),
            "reject invalid stereo link or mode");
    require(style.setStereoLink(0.f, Mode::Mid), "independent stereo link");
    style.reset();
    auto independentL = source, independentR = source;
    require(style.processStereo(independentL, independentR, source, silentKey), "independent keyed processing");
    if (hostRate == 48000 && factor == 1)
        require(independentL != independentR, "separate keys drive separate channels at zero link");
    for (Mode mode : {Mode::Mid, Mode::Side, Mode::MidToSide, Mode::SideToMid}) {
        require(style.setStereoLink(2.f, mode), "full M/S isolation");
        const bool processSide = mode == Mode::Side || mode == Mode::MidToSide;
        style.reset();
        auto left = source, right = source;
        if (!processSide) for (auto& value : right) value = -value;
        require(style.processStereo(left, right), "axis-isolated render");
        for (std::size_t i = 0; i < left.size(); ++i)
            require(std::abs(left[i] - unityL[i]) < 3.e-7f && std::abs(right[i] - (processSide ? unityR[i] : -unityR[i])) < 3.e-7f,
                    "complementary axis stays at crossover unity");
    }
    require(style.setStereoLink(1.5f, Mode::Mid), "halfway mid isolation");
    const auto halfLink = [&](bool automatic) {
        style.reset();
        require(style.configure(-30.f, 4.f, 60.f, .35f, .285f, automatic), "configure partial mid makeup");
        std::array<std::vector<float>, 2> stereo{source, silentKey};
        require(style.processStereo(stereo[0], stereo[1]), "render partial mid makeup");
        return stereo;
    };
    const auto manual = halfLink(false), compensated = halfLink(true);
    for (std::size_t i = 0; i < source.size(); ++i) {
        const double mid = manual[0][i] + manual[1][i];
        const double side = manual[0][i] - manual[1][i];
        require(std::abs(compensated[0][i] + compensated[1][i] - expectedGain * mid) < 2.e-6 &&
                std::abs(compensated[0][i] - compensated[1][i] - .5 * (1. + expectedGain) * side) < 2.e-6,
                "automatic makeup follows the selected and complementary axes independently");
    }
}
}
int main() {
    try {
        midSideLinkKeepsGainAndMakeupOnTheirOwnClocks();
        changingStereoTopologySettlesPendingMakeup();
        aBriefSharedDetectorKeepsBothReleaseHistories();
        firstStereoSplitPreservesLookaheadHistory();
        stereoLinkMovesFromTheCurrentDetectorState();
        exciterResumesAfterItsLastMixedTile();
        repeatedSettingsKeepMotion();
        shorteningHoldKeepsTheRecentPeakDuringTheTransition();
        detectorDecayContinuesAfterTheReadWindowCloses();
        openingHoldCanReadTheEarlierExternalKey();
        heldTriggerReducesTheHighBand();
        for (const int rate : {44100,48000,88200,96000,176400,192000,352800,384000,705600,768000})
            for (int factor : {1, 2, 4, 8, 16, 32}) exercise(rate, factor);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
