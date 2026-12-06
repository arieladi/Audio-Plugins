// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Engines/MovingPeakHold.hpp"
#include "Engines/KeyPath.hpp"
#include "adi/mix/gate/detail/KeyMix.hpp"
#include "adi/mix/gate/detail/Envelopes.hpp"
#include "Engines/StyleEngine.hpp"
#include "adi/mix/gate/Core.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>

namespace
{
using namespace adi::mix::gate;
constexpr int frames = 113;
using Block = std::array<std::array<float, frames>, 2>;
bool testMovingPeakHold()
{
    detail::MovingPeakHold hold;
    hold.prepare(15);
    for (unsigned window = 0; window <= 15; ++window) {
        hold.reset();
        hold.setWindow(window);
        std::array<float, 85> data{};
        for (std::size_t i = 0; i < data.size(); ++i) {
            data[i] = static_cast<float>((7 * i + i / 9) % 11);
            const auto start = i > window ? i - window : 0;
            float expected = 0;
            for (auto n = start; n <= i; ++n) expected = std::max(expected, data[n]);
            if (hold.push(data[i]) != expected) return false;
        }
    }
    hold.reset();
    hold.setWindow(1);
    for (float value : {8.f,7.f,6.f,5.f,4.f}) (void)hold.push(value);
    hold.setWindow(3);
    if (hold.push(3.f) != 6.f) return false;
    hold.reset();
    hold.setWindow(1);
    for (float value : {9.f,2.f,1.f,0.f}) (void)hold.push(value);
    hold.setWindow(5);
    return hold.push(0.f) == 0.f;
}

bool testEnvelopeArithmetic()
{
    using namespace adi::mix::gate::detail::envelopes;
    for (const float boundary : {0.f, 0x1p-26f, -0x1p-26f, .34f, -.34f})
        for (const float x : {boundary, std::nextafter(boundary, 1.f), std::nextafter(boundary, -1.f)})
            if (envelopeExp(x) != exp32(x)) return false;
    for (int n = -65536; n <= 65536; ++n) {
        const float x = static_cast<float>(n) / 16384.f;
        if (envelopeExp(x) != exp32(x)) return false;
    }
    // A hot, independent key can move the guitar release throughout this
    // interval, including rates reached by oversampling.
    for (const float rate : {1200.f, 44100.f, 768000.f, 3072000.f})
        for (int n = 0; n <= 1000; ++n) {
            const float release = .0999999866f + .00099f * static_cast<float>(n*n);
            if (1.f-expReduced(-2.3025851249694824f / (release*rate)) != simpleCoefficient(release,rate))
                return false;
        }
    return true;
}
bool testRate(double rate)
{
    StyleEngine applied, gainOnly, segmented, tapped;
    if (!applied.prepare(rate, frames) || !gainOnly.prepare(rate, frames) || !segmented.prepare(rate, frames) ||
        !tapped.prepare(rate, frames))
        return false;
    for (auto style : {Style::Clean, Style::Vocal, Style::Guitar, Style::Upward, Style::Ducking})
    {
        Settings settings;
        settings.style = style;
        settings.leftKeyMix = -1;
        settings.rightKeyMix = 1;
        settings.keySource = KeySource::External;
        settings.holdMs = 35;
        settings.kneeDb = 12;
        settings.attackSeconds = .001f;
        Block programme{}, key{}, copy{}, gains{};
        for (std::size_t i = 0; i < frames; ++i)
        {
            programme[0][i] = .15f + .1f * std::cos(static_cast<float>(i) * .2f);
            programme[1][i] = -.21f + .01f * std::sin(static_cast<float>(i) * .52f);
            key[0][i] = std::sin(static_cast<float>(i) * .71f) * .5f;
            key[1][i] = std::cos(static_cast<float>(i) * .125f) * .23f;
        }
        key[0][12] = std::numeric_limits<float>::infinity();
        key[1][28] = std::numeric_limits<float>::quiet_NaN();
        const float *k[] = {key[0].data(), key[1].data()};
        float *a[] = {copy[0].data(), copy[1].data()};
        float *g[] = {gains[0].data(), gains[1].data()};
        for (int block = 0; block < 23; ++block)
        {
            if (block == 17)
            {
                settings.linearKeyMix = true;
                settings.holdMs = 250;
                settings.thresholdDb = -10;
                settings.leftKeyLevelDb = -4;
                settings.rightKeyLevelDb = 6;
            }
            copy = programme;
            Block parts = programme;
            Block observed = programme, envelopes{};
            float *observedPlanes[]{observed[0].data(), observed[1].data()};
            float *gainPlanes[]{envelopes[0].data(), envelopes[1].data()};
            const bool observing = block % 3 != 1;
            if (!tapped.process(observedPlanes, k, frames, settings, 0, observing ? gainPlanes : nullptr))
                return false;
            if (!applied.process(a, k, frames, settings) || !gainOnly.processGains(g, k, frames, settings))
                return false;
            for (int offset : {0, 37})
            {
                const int count = offset == 0 ? 37 : frames - 37;
                float *out[] = {parts[0].data() + offset, parts[1].data() + offset};
                const float *selected[] = {k[0] + offset, k[1] + offset};
                if (!segmented.process(out, selected, count, settings, offset))
                    return false;
            }
            for (std::size_t ch = 0; ch < 2; ++ch)
                for (std::size_t i = 0; i < frames; ++i)
                    if (!std::isfinite(gains[ch][i]) || copy[ch][i] != gains[ch][i] * programme[ch][i] ||
                        copy[ch][i] != parts[ch][i] || observed[ch][i] != copy[ch][i] ||
                        (observing && envelopes[ch][i] != gains[ch][i]))
                    {
                        std::fprintf(stderr, "gain replay mismatch at %.4f Hz, style %d, block %d, channel %zu, sample %zu: %g, fragmented %g, envelope %g\n",
                                     rate, static_cast<int>(style), block, ch, i,
                                     static_cast<double>(copy[ch][i]), static_cast<double>(parts[ch][i]),
                                     static_cast<double>(gains[ch][i]));
                        return false;
                    }
        }
        applied.reset();
        gainOnly.reset();
        tapped.reset();
        segmented.reset();
        copy = programme;
        const auto original = copy;
        settings.ratio = std::numeric_limits<float>::quiet_NaN();
        if (applied.process(a, k, frames, settings) || copy != original)
            return false;
    }
    return true;
}
bool testMovingThreshold()
{
    for (const auto style : {Style::Clean, Style::Vocal, Style::Guitar, Style::Upward, Style::Ducking})
    {
        StyleEngine edit, held;
        if (!edit.prepare(48000, frames) || !held.prepare(48000, frames)) return false;
        Settings setting;
        setting.style = style;
        setting.thresholdDb = -30.f;
        setting.ratio = 4.f;
        setting.rangeDb = 24.f;
        setting.kneeDb = 0.f;
        setting.holdMs = 0.f;
        setting.attackSeconds = .001f;
        setting.releaseSeconds = .005f;
        const auto initial = setting;
        Block a{}, b{}, key{};
        key[0].fill(.1f);
        key[1].fill(.1f);
        const float *input[]{key[0].data(), key[1].data()};
        float *first[]{a[0].data(), a[1].data()};
        float *second[]{b[0].data(), b[1].data()};
        for (int block = 0; block < 300; ++block)
            if (!edit.processGains(first, input, frames, setting) ||
                !held.processGains(second, input, frames, setting) || a != b) return false;
        setting.thresholdDb = -5.f;
        if (!edit.processGains(first, input, frames, setting) ||
            !held.processGains(second, input, frames, initial) || a[0][0] != b[0][0]) return false;
        for (int block = 0; block < 300; ++block)
            if (!edit.processGains(first, input, frames, setting) ||
                !held.processGains(second, input, frames, initial)) return false;
        if (std::abs(a[0].back() - b[0].back()) < .05f) return false;
        // A processor reset discards the previous target and its unfinished ramp.
        held.reset();
        edit.reset();
        if (!edit.processGains(first, input, frames, initial) ||
            !held.processGains(second, input, frames, initial) || a != b) return false;
    }
    return true;
}

// A host edit starts from the control value already in use, even when a
// transient arrives on the first sample of the edited block.
bool testGentleRatioStartup()
{
    for (const auto style : {Style::Clean, Style::Vocal})
    {
        StyleEngine engine;
        Settings settings;
        settings.style = style;
        settings.thresholdDb = -30.f;
        settings.ratio = 1.f;
        settings.rangeDb = 48.f;
        settings.kneeDb = 0.f;
        Block silent{}, gains{};
        const float* keys[]{silent[0].data(), silent[1].data()};
        float* dest[]{gains[0].data(), gains[1].data()};
        if (!engine.prepare(48000, frames) || !engine.processGains(dest, keys, frames, settings))
            return false;
        for (const auto& channel : gains)
            for (const auto value : channel)
                if (std::abs(value - 1.f) > 0.000001f)
                    return false;
    }
    return true;
}

bool testShapeEditStartsAtCurrentValue()
{
    for (const auto style : {Style::Clean, Style::Vocal, Style::Guitar, Style::Ducking, Style::Upward})
        for (const bool changeRange : {false, true})
        {
            Settings initial;
            initial.style = style;
            initial.thresholdDb = -24.f;
            initial.ratio = 1.5f;
            initial.rangeDb = changeRange ? 3.f : 36.f;
            initial.holdMs = 0.f;
            initial.kneeDb = 0.f;
            initial.attackSeconds = 0.f;
            initial.releaseSeconds = .005f;
            Settings changed = initial;
            if (changeRange) changed.rangeDb = 24.f;
            else changed.ratio = style == Style::Upward ? 2.7f : 5.f;

            StyleEngine edit, held;
            if (!edit.prepare(48000, frames) || !held.prepare(48000, frames)) return false;
            Block key{}, a{}, b{};
            const float sample = style == Style::Upward || style == Style::Ducking ? .9f : .004f;
            key[0].fill(sample);
            key[1].fill(sample);
            const float* inputs[]{key[0].data(), key[1].data()};
            float* edited[]{a[0].data(), a[1].data()};
            float* reference[]{b[0].data(), b[1].data()};
            for (int block = 0; block < 1400; ++block)
            {
                constexpr int at = 200;
                if (!edit.processGains(edited, inputs, frames, block < at ? initial : changed)
                    || !held.processGains(reference, inputs, frames, initial)) return false;
                if (block == at && a[0][0] != b[0][0]) return false;
            }
            if (std::abs(a[0].back() - b[0].back()) < .01f) return false;
        }
    return true;
}

// Vocal applies the same ramp to the gate curve and its detector floor.
// A control change must begin at the preceding sample's setting.
bool testVocalThresholdAndKneeEdits()
{
    for (const bool changeKnee : {false, true}) {
        StyleEngine edited, unchanged;
        if (!edited.prepare(96000, frames) || !unchanged.prepare(96000, frames)) return false;
        Settings initial;
        initial.style = Style::Vocal;
        initial.thresholdDb = -24.f;
        initial.ratio = changeKnee ? 1.8f : 1.1f;
        initial.rangeDb = 60.f;
        initial.kneeDb = 0.f;
        initial.holdMs = 0.f;
        initial.attackSeconds = .001f;
        initial.releaseSeconds = .01f;
        Settings target = initial;
        if (changeKnee) target.kneeDb = 24.f;
        else target.thresholdDb = -8.f;
        Block key{}, a{}, b{};
        key[0].fill(.009f);
        key[1].fill(.009f);
        const float* keys[]{key[0].data(), key[1].data()};
        float* changing[]{a[0].data(), a[1].data()};
        float* held[]{b[0].data(), b[1].data()};
        for (int block = 0; block < 500; ++block) {
            constexpr int editBlock = 200;
            if (!edited.processGains(changing, keys, frames, block < editBlock ? initial : target) ||
                !unchanged.processGains(held, keys, frames, initial)) return false;
            if (block == editBlock && a[0][0] != b[0][0]) return false;
        }
        if (std::abs(a[0].back() - b[0].back()) < 1e-5f) return false;
    }
    return true;
}

bool testTimeEditStartsAtCurrentValue()
{
    for (const auto style : {Style::Guitar, Style::Ducking})
        for (const bool changeAttack : {false, true})
        {
            StyleEngine edit, held;
            if (!edit.prepare(48000, frames) || !held.prepare(48000, frames))
                return false;
            Settings initial;
            initial.style = style;
            initial.thresholdDb = -23.f;
            initial.ratio = 8.f;
            initial.holdMs = 0;
            initial.attackSeconds = .001f;
            initial.releaseSeconds = .025f;
            auto changed = initial;
            if (changeAttack) changed.attackSeconds = .21f;
            else changed.releaseSeconds = .7f;
            Block key{}, a{}, b{};
            float *first[] = {a[0].data(), a[1].data()};
            float *second[] = {b[0].data(), b[1].data()};
            const float *input[] = {key[0].data(), key[1].data()};
            bool audibleChange = false;
            for (int block = 0; block < 1200; ++block)
            {
                constexpr int editBlock = 110;
                for (int i = 0; i < frames; ++i)
                {
                    const bool pulse = ((block * frames + i) % 38730) < 6500;
                    key[0][i] = pulse ? .14f : .0005f;
                    key[1][i] = pulse ? -.11f : .002f;
                }
                if (!edit.processGains(first, input, frames, block < editBlock ? initial : changed) ||
                    !held.processGains(second, input, frames, initial))
                    return false;
                if (block == editBlock && (a[0][0] != b[0][0] || a[1][0] != b[1][0])) {
                    std::fprintf(stderr, "Time edit first sample style %d attack %d: %.9g / %.9g\n",
                                 static_cast<int>(style), changeAttack, a[0][0], b[0][0]);
                    return false;
                }
                if (block > editBlock && std::abs(a[0].back() - b[0].back()) > .0001f)
                    audibleChange = true;
            }
            if (!audibleChange) {
                std::fprintf(stderr, "Inactive time edit fixture style %d attack %d\n", static_cast<int>(style), changeAttack);
                return false;
            }
        }
    return true;
}

bool testUpwardTimeEditBeforeLift()
{
    for (const bool independent : {false, true})
        for (const bool changeAttack : {false, true}) {
            StyleEngine edited, recalled;
            if (!edited.prepare(48000, frames) || !recalled.prepare(48000, frames))
                return false;
            Settings start;
            start.style = Style::Upward;
            start.thresholdDb = -20.f;
            start.ratio = 8.f;
            start.rangeDb = 20.f;
            start.attackSeconds = .004f;
            start.releaseSeconds = .02f;
            if (independent) {
                start.leftKeyMix = -1.f;
                start.rightKeyMix = 1.f;
            }
            auto target = start;
            if (changeAttack) target.attackSeconds = .12f;
            else target.releaseSeconds = .37f;
            Block key{}, a{}, b{};
            float *first[] = {a[0].data(), a[1].data()};
            float *second[] = {b[0].data(), b[1].data()};
            const float *input[] = {key[0].data(), key[1].data()};
            float greatestLift = 1.f;
            for (int block = 0; block < 120; ++block) {
                key[0].fill(block < 24 ? .001f : .35f);
                key[1].fill(block < 24 ? 0.f : -.61f);
                if (!edited.processGains(first, input, frames, block < 17 ? start : target) ||
                    !recalled.processGains(second, input, frames, target) || a != b)
                    return false;
                greatestLift = std::max(greatestLift, a[1].back());
            }
            if (greatestLift < 1.5f) return false;
        }
    return true;
}
bool testInterruptedTimeAutomation()
{
    for (const auto style : {Style::Clean, Style::Vocal, Style::Guitar, Style::Upward, Style::Ducking})
    {
        StyleEngine whole, pieces;
        if (!whole.prepare(48000, frames) || !pieces.prepare(48000, frames))
            return false;
        Settings setting;
        setting.style = style;
        setting.thresholdDb = -20.f;
        setting.ratio = 4.f;
        Block key{}, a{}, b{};
        const float *input[] = { key[0].data(), key[1].data() };
        float *output[] = { a[0].data(), a[1].data() };
        for (int block = 0; block < 90; ++block)
        {
            if (block == 5) setting.attackSeconds = .07f;
            if (block == 13) setting.releaseSeconds = .65f;
            if (block == 17) setting.attackSeconds = .002f;
            if (block == 11) { setting.holdMs = 137.f; setting.rangeDb = 7.f; }
            if (block == 15) setting.ratio = 8.f;
            if (block == 19) setting.holdMs = 27.f;
            if (block == 25) { setting.rangeDb = 37.f; setting.ratio = 2.f; }
            if (block == 22) setting.thresholdDb = -13.f;
            if (block == 28) setting.releaseSeconds = .05f;
            for (int i = 0; i < frames; ++i)
            {
                key[0][i] = block % 7 < 3 ? .4f : .014f;
                key[1][i] = block % 5 < 2 ? -.13f : -.027f;
            }
            if (!whole.processGains(output, input, frames, setting))
                return false;
            const int firstCount = 7 + block % 31;
            float *first[] = { b[0].data(), b[1].data() };
            float *second[] = { b[0].data() + firstCount, b[1].data() + firstCount };
            const float *secondKey[] = { input[0] + firstCount, input[1] + firstCount };
            if (!pieces.processGains(first, input, firstCount, setting) ||
                !pieces.processGains(second, secondKey, frames - firstCount, setting, firstCount) || a != b)
                return false;
        }
    }
    return true;
}

bool testCharacteristics() {
    Settings s;
    s.thresholdDb = -30.f;
    s.ratio = 4.f;
    s.rangeDb = 18.f;
    for (const auto style :
         {Style::Classic, Style::Clean, Style::Vocal, Style::Guitar, Style::Upward, Style::Ducking}) {
        s.style = style;
        const float quiet = targetGainDb(s, -90.f, false);
        const float loud = targetGainDb(s, 0.f, false);
        if (style == Style::Upward || style == Style::Ducking) {
            if (quiet != 0.f || loud != (style == Style::Upward ? 18.f : -18.f))
                return false;
        } else if (std::abs(quiet + 18.f) > .4f || std::abs(loud) > .001f)
            return false;
        const auto down = targetGainDb(s, -35.f, false);
        const auto held = targetGainDb(s, -35.f, true);
        if (style == Style::Classic || style == Style::Clean || style == Style::Vocal) {
            if (!(down < held && std::abs(held) < .001f))
                return false;
        } else if (held != down)
            return false;
    }
    return true;
}
bool linkedEnvelopeTransitions() {
    for (auto style : {Style::Clean, Style::Vocal, Style::Guitar, Style::Upward, Style::Ducking}) {
        StyleEngine shared, independent;
        if (!shared.prepare(48000, frames) || !independent.prepare(48000, frames)) return false;
        Settings common;
        common.style = style;
        common.holdMs = 60.f;
        Settings split = common;
        split.leftKeyMix = -1;
        split.rightKeyMix = 1;
        Block key{}, a{}, b{};
        float *outA[]{a[0].data(), a[1].data()}, *outB[]{b[0].data(), b[1].data()};
        const float *in[]{key[0].data(), key[1].data()};
        for (int block = 0; block < 100; ++block) {
            for (int n = 0; n < frames; ++n) {
                const auto t = static_cast<float>(block * frames + n);
                key[0][n] = .6f * std::sin(.031f * t) * float((block % 13) < 7);
                key[1][n] = block < 30 ? key[0][n] : .28f * std::cos(.087f * t);
            }
            // Equal mono keys produce equal histories in the independently evaluated
            // lanes. Switch to stereo, then relink without losing those histories.
            if (block == 30) common = split;
            if (block == 65) {
                split.leftKeyMix = split.rightKeyMix = 0;
                common = split;
            }
            if (!shared.processGains(outA, in, frames, common) ||
                !independent.processGains(outB, in, frames, split) || a != b) return false;
        }
    }
    return true;
}
bool testSettledCharacteristic() {
    constexpr int blockFrames = 61;
    constexpr double rate = 2400.;
    Settings s;
    s.rangeDb = 18.f;
    s.thresholdDb = -30.f;
    s.ratio = 3.f;
    s.kneeDb = 6.f;
    s.releaseSeconds = .05f;
    s.attackSeconds = .003f;
    s.keySource = KeySource::External;
    for (const auto style :
         {Style::Classic, Style::Clean, Style::Vocal, Style::Guitar, Style::Upward, Style::Ducking})
        for (const auto detectorDb : {-39.f, -32.f, -20.f}) {
            s.style = style;
            const float keyValue = std::pow(10.f, detectorDb / 20.f);
            std::array<float, blockFrames> keyLeft{}, keyRight{}, left{}, right{};
            keyLeft.fill(keyValue);
            keyRight.fill(keyValue);
            const float *key[]{keyLeft.data(), keyRight.data()};
            float *dest[]{left.data(), right.data()};
            Core classic;
            StyleEngine other;
            if (style == Style::Classic) {
                if (classic.prepare(
                        {rate, blockFrames, 2, ProcessingContract::CompleteRequests, PreparationPolicy::Plugin},
                        s) != Status::Ok)
                    return false;
            } else if (!other.prepare(rate, blockFrames))
                return false;
            for (int i = 0; i < 1600; ++i)
                if (style == Style::Classic) {
                    left.fill(1.f);
                    right.fill(1.f);
                    if (classic.processRequest(blockFrames, dest, key, 2, s) != Status::Ok)
                        return false;
                } else if (!other.processGains(dest, key, blockFrames, s))
                    return false;
            const auto expected = targetGainDb(s, detectorDb, false);
            const auto settled = 20.f * std::log10(left.back());
            if (std::abs(expected - settled) > .025f) {
                std::fprintf(stderr, "static graph style %d input %.2f: %.4f vs settled %.4f\n",
                             static_cast<int>(style), detectorDb, expected, settled);
                return false;
            }
        }
    return true;
}
bool testKeyPath() {
    using namespace adi::mix::gate;
    KeyPath path;
    if (!path.prepare(48000)) return false;
    float mid{}, side{}, left{}, right{};
    KeyPath::encode(.5f, -.25f, mid, side);
    KeyPath::decode(mid, side, left, right);
    if (mid != .125f || side != -.375f || left != .5f || right != -.25f) return false;

    KeyPathControls controls;
    controls.expert = true;
    controls.leftMix = -1;
    controls.rightMix = 0;
    if (!path.configure(controls)) return false;
    std::array<float, 512> l{}, r{}, monL{}, monR{};
    l[0] = .5f;
    r[0] = -.25f;
    float* key[]{l.data(), r.data()};
    float* monitor[]{monL.data(), monR.data()};
    path.process(key, key, monitor, 1);
    if (l[0] != .5f || r[0] != -.25f || monL[0] != .5f || monR[0] != .125f) return false;
    controls.highPassHz = 500;
    controls.lowPassHz = 4500;
    if (!path.configure(controls)) return false;
    path.process(key, key, monitor, static_cast<int>(l.size()));
    if (!(std::abs(l[0]) < .001f && std::abs(l[12]) > .001f && std::abs(l.back()) < .0001f)) return false;
    auto full = l;
    l = {};
    r = {};
    l[0] = .5f; r[0] = -.25f;
    path.reset();
    const float* first[]{l.data(), r.data()};
    path.process(first, key, nullptr, 37);
    float* rest[]{l.data() + 37, r.data() + 37};
    path.process(rest, rest, nullptr, static_cast<int>(l.size()) - 37);
    if (full != l) return false;
    controls.highPassHz = std::numeric_limits<double>::quiet_NaN();
    if (path.configure(controls)) return false;
    return true;
}
} // namespace
int main()
{
    if (!testVocalThresholdAndKneeEdits()) { std::puts("FAIL Vocal control continuity"); return 18; }
    if (!testGentleRatioStartup()) { std::puts("FAIL unity ratio on startup"); return 8; }
    if (!testShapeEditStartsAtCurrentValue()) { std::puts("FAIL shape edit initial value"); return 13; }
    if (!testUpwardTimeEditBeforeLift()) { std::puts("FAIL upward time edit before lift"); return 12; }
    if (!testTimeEditStartsAtCurrentValue()) { std::puts("FAIL initial time edit"); return 11; }
    if (!testInterruptedTimeAutomation()) { std::puts("FAIL interrupted time automation"); return 10; }
    if (!testMovingPeakHold()) { std::puts("FAIL moving peak hold"); return 17; }
    if (!testMovingThreshold()) { std::puts("FAIL automated threshold"); return 9; }
    if (!testEnvelopeArithmetic()) { std::puts("FAIL envelope arithmetic"); return 8; }
    if (!linkedEnvelopeTransitions()) { std::puts("FAIL linked envelope history"); return 7; }
    for (const auto rate : {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000})
        if (!testRate(rate))
        {
            std::fprintf(stderr, "FAIL styles at %d\n", rate);
            return 1;
        }
    if (!testRate(1234.5678) || !testRate(3072000)) return 2;
    if (!testCharacteristics() || !testSettledCharacteristic()) {
        std::puts("FAIL characteristic");
        return 4;
    }
    const auto centered = detail::KeyMix::from(0.f, true);
    const auto biased = detail::KeyMix::from(.5f, true);
    if (centered.apply(.5f, .25f) != .375f || biased.apply(0.f, 1.f) != .75f ||
        detail::KeyMix::from(0.f, false).apply(.5f, .25f) != .5f) return 6;
    if (!testKeyPath()) { std::puts("FAIL conditioned key"); return 3; }
    std::puts("PASS five styles at ten base rates, gain envelopes, fragmented blocks, automation, and "
              "nonfinite isolation");
}
