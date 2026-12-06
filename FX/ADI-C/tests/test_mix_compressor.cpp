// SPDX-License-Identifier: AGPL-3.0-or-later
// Generated signals and authored component contracts; no external assets.
#include "adi/mix/compressor/ControlMapping.hpp"
#include "adi/mix/compressor/Core.hpp"
#include "adi/mix/compressor/HoldStorage.hpp"
#include "adi/mix/compressor/detail/HoldPeak.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

namespace {
bool inAudio = false, failAllocation = false;
bool countPrepareAllocations = false;
int allocationsUntilFailure = -1;
std::size_t allocations = 0, deallocations = 0;
std::size_t prepareAllocations = 0;
} // namespace
#if defined(__GNUC__) && !defined(__clang__)
#define ADI_TEST_NOINLINE __attribute__((noinline))
#else
#define ADI_TEST_NOINLINE
#endif
ADI_TEST_NOINLINE void *operator new(std::size_t bytes) {
    if (inAudio)
        ++allocations;
    if (countPrepareAllocations)
        ++prepareAllocations;
    if (failAllocation)
        throw std::bad_alloc();
    if (allocationsUntilFailure >= 0) {
        if (allocationsUntilFailure == 0)
            throw std::bad_alloc();
        --allocationsUntilFailure;
    }
    if (void *p = std::malloc(bytes ? bytes : 1))
        return p;
    throw std::bad_alloc();
}
ADI_TEST_NOINLINE void *operator new[](std::size_t bytes) { return ::operator new(bytes); }
ADI_TEST_NOINLINE void operator delete(void *p) noexcept {
    if (inAudio && p)
        ++deallocations;
    std::free(p);
}
ADI_TEST_NOINLINE void operator delete[](void *p) noexcept { ::operator delete(p); }
ADI_TEST_NOINLINE void operator delete(void *p, std::size_t) noexcept { ::operator delete(p); }
ADI_TEST_NOINLINE void operator delete[](void *p, std::size_t) noexcept { ::operator delete(p); }
#undef ADI_TEST_NOINLINE

namespace {
namespace c = adi::mix::compressor;
constexpr std::size_t count = 4096;
int checks = 0, failures = 0;
std::uint64_t comparedSamples = 0;
void check(bool ok, const char *label) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", label);
    }
}
struct AudioCall {
    AudioCall() { inAudio = true; }
    ~AudioCall() { inAudio = false; }
};
template <class T> using Audio = std::array<std::array<T, count>, 2>;
template <class T> Audio<T> signal(bool asymmetric = true, std::size_t start = 0) {
    Audio<T> a{};
    for (std::size_t i = 0; i < count; ++i) {
        const double t = static_cast<double>(i + start);
        const float l = static_cast<float>(.55 * std::sin(t * .091) + .11 * std::cos(t * .023));
        const float r =
            asymmetric ? static_cast<float>(.24 * std::sin(t * .137) - .08 * std::cos(t * .037)) : l;
        a[0][i] = static_cast<T>(l);
        a[1][i] = static_cast<T>(r);
    }
    return a;
}
template <class T> bool equal(const Audio<T> &a, const Audio<T> &b) {
    comparedSamples += count * 2;
    return std::memcmp(a.data(), b.data(), sizeof(a)) == 0;
}
c::Settings compress() {
    c::Settings s;
    s.thresholdDb = -24;
    s.ratio = 4;
    s.attack = .12f;
    s.release = .32f;
    return s;
}
template <class T>
bool render(c::Core &core, Audio<T> &audio, const Audio<T> *key, int channels, const c::Settings &settings,
            int block = 256) {
    for (std::size_t base = 0; base < count;) {
        const int n = static_cast<int>(std::min(count - base, static_cast<std::size_t>(block)));
        T *main[]{audio[0].data() + base, audio[1].data() + base};
        const T *keys[]{key ? (*key)[0].data() + base : nullptr, key ? (*key)[1].data() + base : nullptr};
        AudioCall guard;
        const auto context = core.beginBlock(n);
        if (core.process(context, 0, n, main, key ? keys : nullptr, channels, settings) != c::Status::Ok)
            return false;
        base += static_cast<std::size_t>(n);
    }
    return true;
}
template <class T> bool render(c::Core &core, Audio<T> &audio, const c::Settings &settings, int block = 256) {
    return render(core, audio, static_cast<const Audio<T> *>(nullptr), 0, settings, block);
}
void reductionMixAtEveryRate() {
    for (double rate : {44100., 48000., 88200., 96000., 176400., 192000., 352800., 384000., 705600., 768000.}) {
        const auto input = signal<float>();
        auto once = input;
        auto twice = input;
        auto dry = input;
        auto s = compress();
        c::Core a, b, d;
        check(a.prepare({rate, 256, 2}, s) == c::Status::Ok && render(a, once, s), "normal envelope mix");
        s.reductionMix = 2;
        check(b.prepare({rate, 256, 2}, s) == c::Status::Ok && render(b, twice, s), "double envelope mix");
        s.reductionMix = 0;
        check(d.prepare({rate, 256, 2}, s) == c::Status::Ok && render(d, dry, s) && equal(dry, input),
              "zero reduction amount passes the programme sample for sample");
        double worst = 0;
        for (std::size_t ch = 0; ch < input.size(); ++ch)
            for (std::size_t i = 0; i < count; ++i) {
                const double x = input[ch][i];
                if (std::abs(x) > .01)
                    worst = std::max(worst, std::abs(twice[ch][i] - once[ch][i] * (once[ch][i] / x)));
            }
        check(worst < 3e-6, "twice the reduction in dB squares the gain");
    }
}
void controlsAndLifecycle() {
    check(c::validSettings({}), "neutral settings valid");
    auto s = compress();
    const std::array<c::Settings, 9> bad = [&] {
        std::array<c::Settings, 9> values{};
        values.fill(s);
        values[0].thresholdDb = -61;
        values[1].ratio = .5f;
        values[2].kneeDb = 73;
        values[3].rangeDb = 61;
        values[4].attack = -1;
        values[5].release = 2;
        values[6].stereoLink = std::numeric_limits<float>::quiet_NaN();
        values[7].keySource = static_cast<c::KeySource>(9);
        values[8].linkMode = static_cast<c::LinkMode>(9);
        return values;
    }();
    for (const auto &invalid : bad)
        check(!c::validSettings(invalid), "invalid setting rejected");
    check(c::ratioFromNormalized(0).value() == 1 && c::ratioFromNormalized(1).value() == 100,
          "ratio normalized endpoints");
    check(c::ratioFromNormalized(.6f).value() == 4 && c::ratioFromNormalized(.9f).value() == 10,
          "ratio mapping physical landmarks");
    check(!c::ratioFromNormalized(-.1f) && !c::manualTimes(0, 1.1f), "mapping rejects invalid units");
    const auto fast = c::manualTimes(0, 0).value(), slow = c::manualTimes(1, 1).value();
    check(fast.attackSeconds == .0001 && fast.releaseSeconds == .025 && slow.attackSeconds == .25,
          "manual timing endpoints and units");
    c::Core core;
    auto audio = signal<float>();
    float *pointers[]{audio[0].data(), audio[1].data()};
    check(!core.beginBlock(1).valid() &&
              core.process({}, 0, 1, pointers, nullptr, 0, s) == c::Status::NotPrepared,
          "unprepared processing rejected");
    for (const c::PrepareSpec &p :
         std::array<c::PrepareSpec, 4>{{{0, 256, 2}, {48000, 0, 2}, {48000, 256, 3}, {768001, 256, 2}}})
        check(core.prepare(p, s) != c::Status::Ok && !core.isPrepared(), "invalid prepare is inert");
    check(core.prepare({48000, 256, 2}, s) == c::Status::Ok && core.latencySamples() == 0,
          "valid zero latency prepare");
    check(!core.beginBlock(257).valid() && !core.beginBlock(0).valid(), "physical block bounds enforced");
    check(render(core, audio, s), "compression renders");
    const auto compressed = audio;
    audio = signal<float>();
    core.reset();
    check(render(core, audio, s) && equal(audio, compressed), "reset reproduces fresh stream");
    c::Core direct;
    check(direct.prepare({48000, 256, 2}, s) == c::Status::Ok, "fresh reference prepared");
    auto a = signal<float>(), b = a;
    check(render(core, a, s) && render(direct, b, s) && !equal(a, b), "continued stream retains envelope");
    check(core.prepare({48000, 256, 2}, s) == c::Status::Ok, "explicit reprepare succeeds");
    a = signal<float>();
    check(render(core, a, s) && equal(a, compressed), "explicit same rate reprepare clears state");
    c::Core continuity;
    check(continuity.prepare({48000, 256, 2}, s) == c::Status::Ok, "continuity reference prepared");
    auto first = signal<float>();
    check(render(continuity, first, s), "continuity primed");
    failAllocation = true;
    const auto failed = core.prepare({96000, 128, 1}, s);
    failAllocation = false;
    check(failed == c::Status::AllocationFailed && core.isPrepared(), "failed staging preserves old stream");
    a = signal<float>(true, count);
    b = a;
    check(render(core, a, s) && render(continuity, b, s) && equal(a, b),
          "failed prepare retains exact history");
    auto unsupported = s;
    unsupported.stereoLink = 2;
    unsupported.autoGain = true;
    check(core.prepare({48000, 256, 2}, unsupported) == c::Status::Ok,
          "Auto Gain and Mid/Side routing can run together");
    unsupported.autoGain = false;
    check(core.prepare({48000, 256, 1}, unsupported) == c::Status::UnsupportedConfiguration,
          "mono rejects nonlinked configuration");
}

void validationAndAliases() {
    auto s = compress();
    s.keySource = c::KeySource::External;
    c::Core core, reference, foreign;
    check(core.prepare({48000, 256, 2}, s) == c::Status::Ok &&
              reference.prepare({48000, 256, 2}, s) == c::Status::Ok &&
              foreign.prepare({48000, 256, 2}, s) == c::Status::Ok,
          "validation cores prepared");
    auto audio = signal<float>(), untouched = audio;
    float *main[]{audio[0].data(), audio[1].data()};
    const float *key[]{audio[1].data(), audio[0].data()};
    const auto context = core.beginBlock(256), wrong = foreign.beginBlock(256);
    auto invalid = s;
    invalid.ratio = 0;
    const float *partial[]{audio[0].data(), nullptr};
    const float *overlap[]{audio[0].data() + 1};
    float *samePlane[]{audio[0].data(), audio[0].data()};
    check(!core.beginBlock(32).valid(), "cannot replace incomplete physical block");
    check(core.process(wrong, 0, 256, main, key, 2, s) == c::Status::InvalidBlock,
          "foreign context rejected");
    check(core.process(context, 1, 255, main, key, 2, s) == c::Status::InvalidBlock,
          "noncontiguous segment rejected");
    check(core.process(context, 0, 256, main, key, 2, invalid) == c::Status::InvalidSettings,
          "invalid controls rejected");
    check(core.process(context, 0, 256, main, partial, 2, s) == c::Status::InvalidBuffers,
          "partial key bus rejected");
    check(core.process(context, 0, 256, main, overlap, 1, s) == c::Status::InvalidBuffers,
          "partial alias rejected");
    check(core.process(context, 0, 256, samePlane, key, 2, s) == c::Status::InvalidBuffers,
          "overlapping main planes rejected");
    check(core.process(context, 0, 256, main, key, 3, s) == c::Status::UnsupportedLayout,
          "unsupported key layout rejected");
    auto route = s;
    route.stereoLink = .5f;
    check(core.process(context, 0, 256, main, key, 2, route) == c::Status::UnsupportedConfiguration,
          "routing change requires stopped prepare");
    check(equal(audio, untouched), "all refusals leave complete audio unchanged");
    const auto input = audio;
    auto expected = audio;
    float *expectedMain[]{expected[0].data(), expected[1].data()};
    const float *expectedKey[]{input[1].data(), input[0].data()};
    const auto referenceContext = reference.beginBlock(256);
    {
        AudioCall guard;
        check(core.process(context, 0, 256, main, key, 2, s) == c::Status::Ok &&
                  reference.process(referenceContext, 0, 256, expectedMain, expectedKey, 2, s) ==
                      c::Status::Ok,
              "corrected retry and crossed exact aliases process");
    }
    check(equal(audio, expected), "crossed key aliases read both planes before writes");
    const auto stale = core.beginBlock(256);
    core.reset();
    check(core.process(stale, 0, 256, main, key, 2, s) == c::Status::InvalidBlock,
          "reset invalidates old context");
}

template <class T> void splitsAndControls() {
    auto s = compress();
    s.kneeDb = 31;
    s.autoRelease = true;
    c::Core full, split;
    check(full.prepare({48000, static_cast<int>(count), 2}, s) == c::Status::Ok &&
              split.prepare({48000, static_cast<int>(count), 2}, s) == c::Status::Ok,
          "split cores prepared");
    auto a = signal<T>(), b = a;
    check(render(full, a, s, static_cast<int>(count)) && render(split, b, s, 37) && equal(a, b),
          "arbitrary callback splits preserve complete output");
    full.reset();
    split.reset();
    a = signal<T>();
    b = a;
    T *am[]{a[0].data(), a[1].data()};
    const std::array<int, 6> edges{0, 19, 513, 1777, 3001, static_cast<int>(count)};
    const auto physical = full.beginBlock(static_cast<int>(count));
    bool all = true;
    for (std::size_t i = 0; i + 1 < edges.size(); ++i) {
        auto current = s;
        if (i == 1) {
            current.thresholdDb = -36;
            current.ratio = 100;
        }
        if (i == 2) {
            current.rangeDb = 9;
            current.kneeDb = 72;
            current.autoGain = true;
        }
        if (i == 3) {
            current.attack = .72f;
            current.release = .91f;
            current.autoRelease = false;
        }
        const int n = edges[i + 1] - edges[i];
        T *bm[]{b[0].data() + edges[i], b[1].data() + edges[i]};
        AudioCall guard;
        const auto separate = split.beginBlock(n);
        all = all && full.process(physical, edges[i], n, am, nullptr, 0, current) == c::Status::Ok &&
              split.process(separate, 0, n, bm, nullptr, 0, current) == c::Status::Ok;
    }
    check(all && equal(a, b), "within block controls and restored settings preserve exact segment timing");
}

void keyAndLink() {
    auto s = compress();
    s.keySource = c::KeySource::External;
    auto key = signal<float>();
    for (auto &value : key[0])
        value = 0;
    for (const float link : {.9979f, .998f, .999f, 1.f}) {
        s.stereoLink = link;
        for (const auto mode : {c::LinkMode::Mid, c::LinkMode::Side}) {
            s.linkMode = mode;
            c::Core core;
            auto programme = signal<float>(false);
            const bool ok = core.prepare({48000, 256, 2}, s) == c::Status::Ok &&
                            render(core, programme, &key, 2, s);
            check(ok && (programme[0] == programme[1]) == (link >= .998f),
                  "near full link both programme channels use the first detector gain");
        }
    }
    for (const float link : {0.0f, .5f, 1.0f, 1.5f, 2.0f}) {
        for (const auto mode :
             {c::LinkMode::Mid, c::LinkMode::Side, c::LinkMode::MidToSide, c::LinkMode::SideToMid}) {
            s.stereoLink = link;
            s.linkMode = mode;
            c::Core a, b;
            bool ok = a.prepare({48000, 256, 2}, s) == c::Status::Ok &&
                      b.prepare({48000, 256, 2}, s) == c::Status::Ok;
            auto x = signal<float>(), y = x;
            ok = ok && render(a, x, &key, 2, s, 256) && render(b, y, &key, 2, s, 29) && equal(x, y);
            check(ok, "all fixed link modes retain block partition invariance");
        }
    }
    // A silent detector isolates the level compensation from the envelope.
    auto silent = key;
    for (auto &channel : silent) std::fill(channel.begin(), channel.end(), 0.f);
    s.autoGain = true;
    s.stereoLink = 1.f;
    c::Core calibrated;
    auto dryReference = signal<float>(), lifted = dryReference;
    check(calibrated.prepare({48000, 256, 2}, s) == c::Status::Ok &&
          render(calibrated, lifted, &silent, 2, s), "full-link makeup calibration");
    const auto peakIt = std::max_element(dryReference[0].begin(), dryReference[0].end());
    const auto peakIndex = static_cast<std::size_t>(peakIt - dryReference[0].begin());
    const float compensation = lifted[0][peakIndex] / *peakIt;
    check(compensation > 1.f, "test signal has a positive automatic makeup");
    for (const float link : {1.5f, 2.f}) {
        s.stereoLink = link;
        for (const auto mode :
             {c::LinkMode::Mid, c::LinkMode::Side, c::LinkMode::MidToSide, c::LinkMode::SideToMid}) {
            s.linkMode = mode;
            c::Core processor;
            auto actual = dryReference;
            bool matches = processor.prepare({48000, 256, 2}, s) == c::Status::Ok &&
                           render(processor, actual, &silent, 2, s);
            const float other = 1.f + (compensation - 1.f) * (2.f - link);
            const bool side = mode == c::LinkMode::Side || mode == c::LinkMode::MidToSide;
            for (std::size_t i = 0; i < dryReference[0].size(); ++i) {
                const float mid = ((dryReference[0][i] + dryReference[1][i]) * .5f) * (side ? other : compensation);
                const float difference = ((dryReference[0][i] - dryReference[1][i]) * .5f) * (side ? compensation : other);
                matches &= std::abs(actual[0][i] - (mid + difference)) < 2.e-6f &&
                           std::abs(actual[1][i] - (mid - difference)) < 2.e-6f;
            }
            check(matches, "M/S makeup follows the wet target and progressively releases the other component");
        }
    }
    s.autoGain = false;
    s.stereoLink = 1;
    s.linkMode = c::LinkMode::Mid;
    c::Core mono, stereo;
    check(mono.prepare({48000, 256, 1}, s) == c::Status::Ok &&
              stereo.prepare({48000, 256, 2}, s) == c::Status::Ok,
          "mono and stereo linked cores prepared");
    auto one = signal<float>(false), two = one;
    check(render(mono, one, &key, 2, s) && render(stereo, two, &key, 2, s) && one[0] == two[0] &&
              one[1] == signal<float>(false)[1],
          "mono main uses right stereo key and leaves absent main plane untouched");
    mono.reset();
    stereo.reset();
    one = signal<float>(false);
    two = one;
    auto duplicate = signal<float>();
    duplicate[1] = duplicate[0];
    check(render(mono, one, &duplicate, 1, s) && render(stereo, two, &duplicate, 2, s) && one[0] == two[0],
          "mono key duplication equals explicit duplicated stereo key");
    c::Core missing;
    check(missing.prepare({48000, 256, 2}, s) == c::Status::Ok, "external missing prepared");
    auto dry = signal<float>(), original = dry;
    check(render(missing, dry, s) && equal(dry, original),
          "absent external bus is zero key not programme fallback");
    auto loud = signal<float>();
    check(render(missing, loud, &key, 2, s), "right-only key produces active reduction");
    auto release = signal<float>();
    check(render(missing, release, s) && !equal(release, original),
          "key disconnection retains release history");
    s.rangeDb = 0;
    auto release2 = signal<float>();
    check(render(missing, release2, s) && !equal(release2, original),
          "zero range releases existing envelope");
    for (const float link : {0.0f, .5f}) {
        auto independent = compress();
        independent.keySource = c::KeySource::External;
        independent.stereoLink = link;
        c::Core core;
        bool ok = core.prepare({48000, 256, 2}, independent) == c::Status::Ok;
        auto prime = signal<float>();
        ok = ok && render(core, prime, &key, 2, independent);
        auto equalProgramme = signal<float>(false);
        ok = ok && render(core, equalProgramme, independent);
        check(ok && equalProgramme[0] != equalProgramme[1],
              "partially linked histories stay distinct when current silent detectors match");
    }
}

void precisionAndStaticLaws() {
    for (const double rate : {44100., 48000., 96000., 176400., 192000., 384000., 768000.}) {
        auto s = compress();
        s.autoGain = true;
        s.kneeDb = 24;
        c::Core f, d;
        bool ok =
            f.prepare({rate, 256, 2}, s) == c::Status::Ok && d.prepare({rate, 256, 2}, s) == c::Status::Ok;
        auto a = signal<float>();
        auto b = signal<double>();
        ok = ok && render(f, a, s) && render(d, b, s);
        for (std::size_t ch = 0; ch < 2; ++ch)
            for (std::size_t i = 0; i < count; ++i)
                ok = ok && static_cast<double>(a[ch][i]) == b[ch][i] && std::isfinite(a[ch][i]);
        comparedSamples += count * 2;
        check(ok, "double ports widen exactly the float engine at supported rates");
    }
    {
        auto s = compress();
        s.keySource = c::KeySource::External;
        c::Core f, d;
        bool ok =
            f.prepare({48000, 256, 2}, s) == c::Status::Ok && d.prepare({48000, 256, 2}, s) == c::Status::Ok;
        Audio<double> x{};
        Audio<float> rounded{};
        for (std::size_t ch = 0; ch < 2; ++ch)
            for (std::size_t i = 0; i < count; ++i) {
                x[ch][i] = std::sin(static_cast<double>(i + ch) * .133) * .371;
                rounded[ch][i] = static_cast<float>(x[ch][i]);
            }
        const auto keyDouble = x;
        const auto keyFloat = rounded;
        ok = ok && render(f, rounded, &keyFloat, 2, s) && render(d, x, &keyDouble, 2, s);
        for (std::size_t ch = 0; ch < 2; ++ch)
            for (std::size_t i = 0; i < count; ++i)
                ok = ok && x[ch][i] == static_cast<double>(rounded[ch][i]);
        comparedSamples += count * 2;
        check(ok, "ordinary double programme and key round on entry then widen output");
    }
    {
        const auto s = compress();
        c::Core a, b;
        check(a.prepare({48000.0001, 256, 2}, s) == c::Status::Ok &&
                  b.prepare({48000.0002, 256, 2}, s) == c::Status::Ok,
              "fractional rates that round to one processing rate prepare");
        auto x = signal<float>(), y = x;
        check(render(a, x, s) && render(b, y, s) && equal(x, y),
              "equal float rounded sample rates have equal coefficients and output");
    }
    auto s = compress();
    s.ratio = 1;
    c::Core unity;
    check(unity.prepare({48000, 256, 2}, s) == c::Status::Ok, "unity ratio prepared");
    auto a = signal<float>(), original = a;
    check(render(unity, a, s) && equal(a, original), "fresh ratio one is exact unity");
    unity.reset();
    a[0].fill(-0.0f);
    a[1].fill(std::numeric_limits<float>::denorm_min());
    original = a;
    check(render(unity, a, s) && equal(a, original),
          "neutral path preserves signed zero and subnormal programme");
    s.ratio = 4;
    s.thresholdDb = -20;
    s.attack = 0;
    s.release = 0;
    c::Core steady;
    check(steady.prepare({48000, 256, 2}, s) == c::Status::Ok, "steady law prepared");
    Audio<float> dc{};
    dc[0].fill(.1f);
    dc[1].fill(1);
    bool ok = true;
    for (int block = 0; block < 32; ++block) {
        dc[0].fill(.1f);
        dc[1].fill(1);
        ok = ok && render(steady, dc, s);
    }
    const double expected = std::pow(10.0, -15.0 / 20.0);
    check(ok && std::abs(dc[1].back() - expected) < 2e-6 && std::abs(dc[0].back() - expected * .1) < 2e-7,
          "linked steady DC follows analytic threshold ratio law");
}
void makeupAutomation() {
    struct Timing { double rate; int downward, midpoint, reversal; };
    constexpr Timing timings[]{
        {44100, 6600, 3072, 6608}, {48000, 7184, 3584, 7192}, {96000, 14369, 7168, 14384},
    };
    constexpr float level = .01f;
    const double base = std::pow(10.0, 13.5 / std::exp(1.0) / 20.0);
    const double target = std::pow(10.0, 18.0 / std::exp(1.0) / 20.0);
    const auto near = [](double actual, double expected) { return std::abs(actual - expected) < 3e-6; };

    for (const auto &timing : timings) {
        c::Core core;
        c::Settings settings;
        settings.thresholdDb = -18;
        settings.ratio = 4;
        settings.attack = 0;
        settings.autoGain = true;
        const auto read = [&](int frames) {
            std::array<float, 127> audio{};
            while (frames > 0) {
                const int n = std::min(frames, static_cast<int>(audio.size()));
                std::fill_n(audio.begin(), n, level);
                float *main[]{audio.data()};
                {
                    AudioCall guard;
                    const auto block = core.beginBlock(n);
                    if (core.process(block, 0, n, main, nullptr, 0, settings) != c::Status::Ok)
                        return std::numeric_limits<double>::quiet_NaN();
                }
                if (n == frames) return static_cast<double>(audio[static_cast<std::size_t>(n - 1)]) / level;
                frames -= n;
            }
            return std::numeric_limits<double>::quiet_NaN();
        };
        check(core.prepare({timing.rate, 256, 1}, settings) == c::Status::Ok && near(read(1), base),
              "Clean starts directly at its prepared make-up");
        settings.thresholdDb = -24;
        const double first = read(1);
        const double last = read(timing.downward - 1);
        check(near(first, base) && near(last, target - (target - base) / timing.downward) && near(read(1), target),
              "a lowering Threshold ramps its linear make-up across split callbacks");

        settings.thresholdDb = -18;
        const double reverse = read(1);
        const double reverseLast = read(timing.downward - 1);
        check(near(reverse, target) && near(reverseLast, base + (target - base) / timing.downward) && near(read(1), base),
              "a raising Threshold ramps in the other direction with the same duration");

        settings.thresholdDb = -24;
        read(timing.midpoint);
        const double mid = base + (target - base) * timing.midpoint / timing.downward;
        settings.thresholdDb = -18;
        const double held = read(1);
        const double heldLast = read(timing.reversal - 1);
        check(near(held, mid) && near(heldLast, base + (mid - base) / timing.reversal) && near(read(1), base),
              "a mid-ramp reversal starts at the interpolated gain and gets its own duration");

        settings.thresholdDb = -24;
        read(100);
        core.reset();
        check(near(read(1), target), "reset finishes the ramp at its authored destination");
        settings.autoGain = false;
        check(read(1) == 1.0, "explicit Auto Gain Off switches immediately");
        settings.autoGain = true;
        check(near(read(1), target), "explicit Auto Gain On switches immediately");
        settings.thresholdDb = -18;
        read(100);
        check(core.prepare({timing.rate, 256, 1}, settings) == c::Status::Ok && near(read(1), base),
              "explicit preparation starts fresh at the destination");
    }
}

void measuredGainEnvelope() {
    constexpr double rate = 48000;
    constexpr double attackSeconds = .25;
    constexpr double releaseSeconds = .0025;
    constexpr double targetDb = 15;
    constexpr float quiet = .001f;
    c::Settings settings;
    settings.thresholdDb = -20;
    settings.ratio = 4;
    settings.attack = 1;
    settings.release = 0;

    c::Core core;
    const auto readGainDb = [&](float level, int frames) {
        std::array<float, 256> samples{};
        while (frames > 0) {
            const int n = std::min(frames, static_cast<int>(samples.size()));
            std::fill_n(samples.begin(), n, level);
            float *main[]{samples.data()};
            {
                AudioCall guard;
                const auto context = core.beginBlock(n);
                if (core.process(context, 0, n, main, nullptr, 0, settings) != c::Status::Ok)
                    return std::numeric_limits<double>::quiet_NaN();
            }
            if (frames == n)
                return 20 * std::log10(static_cast<double>(samples[static_cast<std::size_t>(n - 1)]) / level);
            frames -= n;
        }
        return std::numeric_limits<double>::quiet_NaN();
    };

    check(core.prepare({rate, 256, 1}, settings) == c::Status::Ok, "analytic envelope fixture prepares");
    const double halfway = targetDb * (1 - std::sqrt(.1));
    check(std::abs(readGainDb(1, 6000) + halfway) < .002 &&
              std::abs(readGainDb(1, 6000) + 13.5) < .002,
          "hard knee Clean attack reaches half-time and 90 percent at 250 ms");

    // The slower detector has been driven for exactly one attack period. Its
    // remaining exponential is a geometric sum during the fast release.
    const double slowAtRelease = targetDb * (1 - std::pow(.1, attackSeconds / (100 * attackSeconds + 2)));
    const double fast = std::pow(.1, 1 / (rate * releaseSeconds));
    const double slow = std::pow(.1, 1 / (rate * (releaseSeconds + .2)));
    const double slowAfter120 = std::pow(slow, 120);
    const double remaining = 1.35 + (1 - fast) * slowAtRelease * slow * (.1 - slowAfter120) / (fast - slow);
    check(std::abs(readGainDb(quiet, 120) + remaining) < .002,
          "Clean release reaches its analytic reduction after 2.5 ms");

    check(std::abs(readGainDb(quiet, 96000)) < .0001 &&
              std::abs(readGainDb(1, 6000) + halfway) < .002,
          "the core settles to unity on quiet input and attacks again on a new signal");

    settings.attack = 0;
    settings.autoGain = true;
    check(core.prepare({rate, 256, 1}, settings) == c::Status::Ok, "static make-up fixture prepares");
    check(std::abs(readGainDb(quiet, 256) - targetDb / std::exp(1.0)) < .002,
          "Clean Auto Gain applies the independently calculated make-up below threshold");
}

template <class Sample>
void nonFiniteInput() {
    for (const bool external : {false, true}) {
        auto s = compress();
        if (external)
            s.keySource = c::KeySource::External;
        c::Core subject, zeros;
        bool prepared = subject.prepare({48000, 256, 2}, s) == c::Status::Ok;
        prepared &= zeros.prepare({48000, 256, 2}, s) == c::Status::Ok;
        check(prepared, "bad-sample fixtures prepare");
        if (!prepared)
            continue;
        auto a = signal<Sample>(), b = a;
        auto key = signal<Sample>(true, 100), cleanKey = key;
        a[0][255] = std::numeric_limits<Sample>::quiet_NaN();
        a[1][256] = -std::numeric_limits<Sample>::infinity();
        b[0][255] = b[1][256] = Sample{};
        if (external) {
            key[1][510] = std::numeric_limits<Sample>::quiet_NaN();
            key[0][511] = std::numeric_limits<Sample>::infinity();
            cleanKey[1][510] = cleanKey[0][511] = Sample{};
        }
        const auto run = [&](c::Core &core, Audio<Sample> &audio, const Audio<Sample> &keySignal) {
            return external ? render(core, audio, &keySignal, 2, s) : render(core, audio, s);
        };
        const bool accepted = run(subject, a, key);
        const bool referenceAccepted = run(zeros, b, cleanKey);
        check(accepted && referenceAccepted && equal(a, b), external ?
              "external compressor key and programme replace each NaN or infinity with zero" :
              "internal compressor key and programme replace each NaN or infinity with zero");
        a = b = signal<Sample>(true, count);
        key = cleanKey = signal<Sample>(true, count + 100);
        const bool resumed = run(subject, a, key);
        const bool referenceResumed = run(zeros, b, cleanKey);
        check(resumed && referenceResumed && equal(a, b),
              "later compressor blocks keep the same detector and gain history without resetting");
    }
}

void holdWindow() {
    c::detail::HoldPeak peak;
    peak.prepare(2);
    check(peak.push(5) == 5 && peak.push(0) == 5 && peak.push(0) == 5 && peak.push(0) == 0,
          "Hold maximum retains the inclusive endpoint and expires on the following sample");
    peak.reset();
    check(peak.push(5) == 5 && peak.push(1) == 5 && peak.push(5) == 5 && peak.push(0) == 5 &&
              peak.push(0) == 5 && peak.push(0) == 0,
          "an equal new peak renews its own inclusive endpoint");
    peak.push(100);
    peak.reset();
    check(peak.push(0) == 0, "Hold reset clears every retained maximum");
    for (const std::uint32_t window : {0U, 1U, 2U, 31U, 257U}) {
        peak.prepare(window);
        std::vector<float> input(count);
        std::uint32_t seed = 12345;
        for (std::size_t j = 0; j < count; ++j) {
            seed = seed * 1664525U + 1013904223U;
            input[j] = j < 500    ? static_cast<float>(500 - j)
                       : j < 1000 ? static_cast<float>(j - 500)
                       : j < 1500 ? 12.0f
                                  : static_cast<float>(seed & 255U);
        }
        bool ok = true;
        for (std::size_t j = 0; j < count; ++j) {
            const auto start = j > window ? j - window : 0;
            const float expected = *std::max_element(input.begin() + static_cast<std::ptrdiff_t>(start),
                                                     input.begin() + static_cast<std::ptrdiff_t>(j + 1));
            AudioCall guard;
            ok = (peak.push(input[j]) == expected) && ok;
        }
        comparedSamples += count;
        check(ok, "prepared Hold queue matches an independent inclusive interval maximum through wraps");
    }
    check(c::holdMsFromNormalized(0).value() == 0 && c::holdMsFromNormalized(1).value() == 500 &&
              c::holdMsFromNormalized(.5f).value() == 40 && c::holdMsFromNormalized(.8f).value() == 200,
          "Hold normalized mapping endpoints and physical landmarks");
    check(!c::holdMsFromNormalized(-1) && !c::holdMsFromNormalized(1.1f) &&
              !c::holdMsFromNormalized(std::numeric_limits<float>::quiet_NaN()),
          "Hold normalized mapping refuses invalid controls");
}

void fixedHold() {
    auto s = compress();
    c::Core bypassed, active;
    prepareAllocations = 0;
    countPrepareAllocations = true;
    const auto bypassedStatus = bypassed.prepare({48000, 256, 2}, s);
    countPrepareAllocations = false;
    check(bypassedStatus == c::Status::Ok && prepareAllocations == 1,
          "zero Hold prepares only Impl without hidden queue or metadata allocation");
    s.holdMs = 10;
    prepareAllocations = 0;
    countPrepareAllocations = true;
    const auto activeStatus = active.prepare({48000, 256, 2}, s);
    countPrepareAllocations = false;
    check(activeStatus == c::Status::Ok && prepareAllocations == 2,
          "active Hold prepares exactly Impl and bounded queue storage");
    for (const float invalid :
         {-1.0f, 501.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        s.holdMs = invalid;
        check(!c::validSettings(s), "invalid physical Hold refused");
    }
    s.holdMs = 10;
    for (int kind = 0; kind < 5; ++kind) {
        auto unsupported = s;
        if (kind == 0)
            unsupported.keySource = c::KeySource::External;
        if (kind == 1)
            unsupported.stereoLink = .5f;
        if (kind == 2)
            unsupported.autoRelease = true;
        if (kind == 3)
            unsupported.autoGain = true;
        c::Core core;
        check(core.prepare({48000, 256, kind == 4 ? 1 : 2}, unsupported) ==
                      c::Status::UnsupportedConfiguration &&
                  !core.isPrepared(),
              "positive Hold refuses unadmitted route and Auto combinations");
    }
    for (const float hold : {1.0f, 10.0f, 100.00001525878906f, 500.0f}) {
        s.holdMs = hold;
        c::Core a, b;
        auto x = signal<float>(false), y = x;
        check(a.prepare({48000, 256, 2}, s) == c::Status::Ok &&
                  b.prepare({48000, 256, 2}, s) == c::Status::Ok && render(a, x, s, 256) &&
                  render(b, y, s, 17) && equal(x, y),
              "fixed Hold retains identical output across physical callback partitions");
        const auto fresh = x;
        x = signal<float>(false);
        a.reset();
        check(render(a, x, s) && equal(x, fresh), "reset clears Hold maximum and post-envelope histories");
        x = signal<float>(false);
        check(a.prepare({48000, 256, 2}, s) == c::Status::Ok && render(a, x, s) && equal(x, fresh),
              "stopped reprepare reproduces a fresh fixed Hold stream");
    }
    s.holdMs = 10;
    c::Core a, b;
    check(a.prepare({48000, 256, 2}, s) == c::Status::Ok && b.prepare({48000, 256, 2}, s) == c::Status::Ok,
          "fixed Hold refusal references prepared");
    auto x = signal<float>(false), y = x;
    float *xp[]{x[0].data(), x[1].data()}, *yp[]{y[0].data(), y[1].data()};
    const auto ca = a.beginBlock(256), cb = b.beginBlock(256);
    auto changed = s;
    changed.holdMs = 20;
    {
        AudioCall guard;
        check(a.process(ca, 0, 256, xp, nullptr, 0, changed) == c::Status::UnsupportedConfiguration &&
                  equal(x, y),
              "running Hold change refuses the complete segment without audio mutation");
        check(a.process(ca, 0, 97, xp, nullptr, 0, s) == c::Status::Ok &&
                  a.process(ca, 97, 159, xp, nullptr, 0, s) == c::Status::Ok &&
                  b.process(cb, 0, 256, yp, nullptr, 0, s) == c::Status::Ok && equal(x, y),
              "refused Hold update advances no history or cursor and segmented continuation is exact");
    }
    allocationsUntilFailure = 1; // Impl succeeds, the prepared Hold queue then fails.
    const auto failed = a.prepare({96000, 256, 2}, s);
    allocationsUntilFailure = -1;
    check(failed == c::Status::AllocationFailed && a.isPrepared(),
          "failed prepared Hold queue allocation leaves the running stream admitted");
    x = signal<float>(false, count);
    y = x;
    check(render(a, x, s) && render(b, y, s) && equal(x, y),
          "failed Hold prepare preserves queue and post-envelope continuation");
    auto newEpoch = s;
    newEpoch.holdMs = 37;
    x = signal<float>(false);
    y = x;
    check(a.prepare({96000, 256, 2}, newEpoch) == c::Status::Ok &&
              b.prepare({96000, 256, 2}, newEpoch) == c::Status::Ok && render(a, x, newEpoch) &&
              render(b, y, newEpoch) && equal(x, y),
          "changed rate and Hold clear old maximum post-envelope and coefficient-cache epochs");
    auto zero = compress(), tiny = zero;
    zero.keySource = tiny.keySource = c::KeySource::External;
    zero.stereoLink = tiny.stereoLink = .5f;
    zero.autoRelease = tiny.autoRelease = true;
    tiny.holdMs = std::numeric_limits<float>::epsilon() * .5f;
    c::Core dry, nearZero;
    x = signal<float>();
    y = x;
    const auto key = signal<float>();
    check(dry.prepare({48000, 256, 2}, zero) == c::Status::Ok &&
              nearZero.prepare({48000, 256, 2}, tiny) == c::Status::Ok && render(dry, x, &key, 2, zero) &&
              render(nearZero, y, &key, 2, tiny) && equal(x, y),
          "constant near-zero Hold uses the exact old path and retains old route admissions");
    s.holdMs = 500;
    c::Core maximum;
    x = signal<float>(false);
    check(maximum.prepare({384000, 256, 2}, s) == c::Status::Ok && render(maximum, x, s),
          "maximum rate and Hold prepare bounded storage and render without callback allocation");
}

template <class Sample>
void holdInvalidInput() {
    auto s = compress();
    s.holdMs = 10;
    c::Core subject, zeros;
    bool prepared = subject.prepare({48000, 256, 2}, s) == c::Status::Ok;
    prepared &= zeros.prepare({48000, 256, 2}, s) == c::Status::Ok;
    check(prepared, "active Hold bad-sample fixtures prepare");
    if (!prepared)
        return;
    auto a = signal<Sample>(false), b = a;
    // Inside the Hold window, on a block edge and immediately after it.
    for (const std::size_t at : {std::size_t{40}, std::size_t{255}, std::size_t{256}, std::size_t{700}}) {
        a[at & 1U][at] = (at & 2U) != 0 ? std::numeric_limits<Sample>::quiet_NaN()
                                   : -std::numeric_limits<Sample>::infinity();
        b[at & 1U][at] = Sample{};
    }
    const bool accepted = render(subject, a, s);
    const bool referenceAccepted = render(zeros, b, s);
    check(accepted && referenceAccepted && equal(a, b),
          "active Hold replaces each NaN or infinity with zero in key and programme");
    a = b = signal<Sample>(false, count);
    const bool resumed = render(subject, a, s, 37);
    const bool referenceResumed = render(zeros, b, s, 37);
    check(resumed && referenceResumed && equal(a, b),
          "active Hold maximum and post-envelope continue unchanged after invalid samples");
}

void holdReset() {
    auto s = compress();
    s.holdMs = 10;
    c::Core a, b;
    check(a.prepare({48000, 256, 2}, s) == c::Status::Ok && b.prepare({48000, 256, 2}, s) == c::Status::Ok,
          "Hold reset references prepared");
    auto x = signal<float>(false), y = x;
    check(render(a, x, s) && render(b, y, s) && equal(x, y), "Hold reset references share primed history");
    x = signal<float>(false, count);
    y = x;
    float *xp[]{x[0].data(), x[1].data()}, *yp[]{y[0].data(), y[1].data()};
    const auto ca = a.beginBlock(256), cb = b.beginBlock(256);
    {
        AudioCall guard;
        check(a.process(ca, 0, 97, xp, nullptr, 0, s) == c::Status::Ok, "Hold block starts before a reset");
    }
    std::array<c::Settings, 5> refused{};
    refused.fill(s);
    refused[0].autoGain = true;
    refused[1].autoRelease = true;
    refused[2].holdMs = 20;
    refused[3].keySource = c::KeySource::External;
    refused[4].stereoLink = .5f;
    bool allRefused = true;
    {
        AudioCall guard;
        for (const auto &bad : refused)
            allRefused = a.reset(bad) == c::Status::UnsupportedConfiguration && allRefused;
        auto invalid = s;
        invalid.holdMs = std::numeric_limits<float>::quiet_NaN();
        allRefused = a.reset(invalid) == c::Status::InvalidSettings && allRefused;
    }
    check(allRefused, "mid-block reset refuses settings active Hold does not admit");
    {
        AudioCall guard;
        check(a.process(ca, 97, 159, xp, nullptr, 0, s) == c::Status::Ok &&
                  b.process(cb, 0, 256, yp, nullptr, 0, s) == c::Status::Ok,
              "refused reset keeps the running block context");
    }
    bool continued = true;
    for (std::size_t base = 256; base < count; base += 256) {
        float *xs[]{x[0].data() + base, x[1].data() + base}, *ys[]{y[0].data() + base, y[1].data() + base};
        const auto n = static_cast<std::int32_t>(std::min<std::size_t>(256, count - base));
        AudioCall guard;
        const auto cx = a.beginBlock(n), cy = b.beginBlock(n);
        continued = a.process(cx, 0, n, xs, nullptr, 0, s) == c::Status::Ok && continued;
        continued = b.process(cy, 0, n, ys, nullptr, 0, s) == c::Status::Ok && continued;
    }
    check(continued && equal(x, y), "refused reset leaves Hold history and continuation exact");

    auto edited = s;
    edited.thresholdDb = -18;
    edited.ratio = 6;
    edited.release = .5f;
    x = signal<float>(false);
    const auto mid = a.beginBlock(256);
    float *mp[]{x[0].data(), x[1].data()};
    c::Status accepted = c::Status::InvalidBlock, stale = c::Status::Ok;
    {
        AudioCall guard;
        const bool started = a.process(mid, 0, 64, mp, nullptr, 0, s) == c::Status::Ok;
        accepted = started ? a.reset(edited) : c::Status::InvalidBlock;
        stale = a.process(mid, 64, 192, mp, nullptr, 0, edited);
    }
    check(accepted == c::Status::Ok && stale == c::Status::InvalidBlock,
          "accepted mid-block Hold reset invalidates the running block context");
    c::Core fresh;
    x = signal<float>(false);
    y = x;
    check(fresh.prepare({48000, 256, 2}, edited) == c::Status::Ok && render(a, x, edited, 113) &&
              render(fresh, y, edited, 113) && equal(x, y),
          "accepted Hold reset matches a freshly prepared stream at the new controls");
}
void linkEditRoutesDetectorMakeup() {
    c::Core engine;
    c::Settings settings;
    settings.ratio = 1.f;
    settings.stereoLink = 0.f;
    settings.detectorMakeup = 4.f;
    check(engine.prepare({48000., 1, 2}, settings) == c::Status::Ok, "prepare link makeup routing");
    float left = 0.f, right = 0.f;
    float *main[]{&left, &right};
    const auto frame = [&] {
        left = .25f;
        right = -.125f;
        return engine.process(engine.beginBlock(1), 0, 1, main, nullptr, 0, settings) == c::Status::Ok;
    };
    bool accepted = frame();
    for (const float target : {2.f, 1.5f, 0.f}) {
        settings.stereoLink = target;
        accepted = engine.retargetRouting(settings) == c::Status::Ok && frame() && accepted;
        const float keep = std::min(1.f, 2.f - target);
        const float sideGain = 1.f / (1.f + (.25f - 1.f) * keep);
        const float mid = .0625f * 4.f, side = .1875f * sideGain;
        check(accepted && std::abs(left - (mid + side)) < 1.e-6f && std::abs(right - (mid - side)) < 1.e-6f,
              "a link edit routes the makeup matrix at the event frame");
    }
}
void stereoDetectorHistorySurvivesALinkedInterval() {
    constexpr int frames = 10000, linked = 3000, apart = 6000;
    const auto render = [](bool swap) {
        c::Core core;
        c::Settings settings;
        settings.stereoLink = 0.f;
        settings.keySource = c::KeySource::External;
        settings.thresholdDb = -32.f;
        settings.ratio = 6.f;
        const auto initialized = core.prepare({48000., 1, 2}, settings);
        bool ok = initialized == c::Status::Ok;
        std::array<float, frames - apart - 1000> restored{};
        for (int i = 0; i < frames; ++i) {
            if (i == linked || i == apart) {
                settings.stereoLink = i == linked ? 1.f : 0.f;
                ok &= core.retargetRouting(settings) == c::Status::Ok;
            }
            float left = .35f, right = .35f;
            const float loud = i < linked ? .64f : .07f, quiet = .01f;
            float* main[]{&left, &right};
            const float* key[]{swap ? &quiet : &loud, swap ? &loud : &quiet};
            ok &= core.process(core.beginBlock(1), 0, 1, main, key, 2, settings) == c::Status::Ok;
            if (i >= apart + 1000) restored[static_cast<std::size_t>(i-apart-1000)] = swap ? left : right;
        }
        check(ok, "render independently keyed channels through a linked interval");
        return restored;
    };
    check(render(false) == render(true), "returning to independent detection preserves each channel's release history");
}

void holdKeepsAppliedReduction() {
    c::Core core;
    c::Settings settings;
    settings.stereoLink = 0.f;
    settings.keySource = c::KeySource::External;
    bool accepted = core.prepare({48000., 1, 2}, settings) == c::Status::Ok
                 && core.prepareVariableHold() == c::Status::Ok;
    settings.holdMs = 40.f;
    accepted = core.retargetRouting(settings) == c::Status::Ok && accepted;
    float amount = 1.f;
    c::Core::Detector detector{};
    detector.state = &amount;
    detector.linkAfterDetection = true;
    detector.gain = [](void*, float, std::size_t) noexcept { return .25f; };
    detector.reduction = [](void*, float, std::size_t) noexcept -> double { return 12.; };
    detector.nextMix = [](void* state, std::size_t) noexcept { return *static_cast<float*>(state); };
    const float k = .5f;
    const float* key[]{&k, &k};
    const auto next = [&] {
        float l = 1.f, r = 1.f;
        float* programme[]{&l, &r};
        accepted = core.processWithDetector(core.beginBlock(1), 1, programme, key, settings, detector)
                     == c::Status::Ok && accepted;
        return l;
    };
    const float strong = next();
    amount = 0.f;
    bool held = true;
    for (int i = 0; i < 1600; ++i)
        held = next() == strong && held;
    check(accepted && strong < .26f && held, "a reduction mix edit preserves the applied gain inside the Hold window");
}

void rapidHoldGrowthKeepsPreviouslyObservedPeaks() {
    c::Core core;
    c::Settings settings;
    settings.stereoLink = 0.f;
    settings.keySource = c::KeySource::External;
    bool accepted = core.prepare({48000., 1, 2}, settings) == c::Status::Ok
                 && core.prepareVariableHold() == c::Status::Ok;
    settings.holdMs = 1.f;
    accepted = core.retargetRouting(settings) == c::Status::Ok && accepted;
    c::Core::Detector detector{};
    detector.gain = [](void*,float,std::size_t) noexcept { return 1.f; };
    detector.reduction = [](void*,float sample,std::size_t) noexcept -> double { return sample * 12.f; };
    detector.state = &settings;
    std::array<float,2> last{};
    for (int frame = 0; frame <= 1001; ++frame) {
        if (frame == 1000) {
            settings.holdMs = 500.f;
            accepted = core.retargetRouting(settings) == c::Status::Ok && accepted;
        }
        float l = 1.f, r = 1.f;
        const float kl = frame == 941 ? 1.f : 0.f, kr = frame == 929 ? 1.f : 0.f;
        float* programme[]{&l,&r};
        const float* key[]{&kl,&kr};
        accepted = core.processWithDetector(core.beginBlock(1), 1, programme, key, settings, detector)
                    == c::Status::Ok && accepted;
        last = {l,r};
    }
    // The read position moves from frame 952 to 929. The right peak is at the
    // newly selected boundary. The earlier left peak lies between the two reads.
    check(accepted && last[0] == 1.f && last[1] < .26f,
          "a rapidly growing Hold reads the new boundary without reviving skipped peaks");
}

void reopeningHoldReusesTheParkedWindow() {
    c::Core core;
    c::Settings settings;
    settings.stereoLink = 0.f;
    settings.keySource = c::KeySource::External;
    bool accepted = core.prepare({48000., 1, 2}, settings) == c::Status::Ok
                 && core.prepareVariableHold() == c::Status::Ok;
    settings.holdMs = 500.f;
    accepted = core.retargetRouting(settings) == c::Status::Ok && accepted;
    c::Core::Detector detector{};
    detector.state = &settings;
    detector.gain = [](void*, float, std::size_t) noexcept { return 1.f; };
    detector.reduction = [](void*, float key, std::size_t) noexcept -> double { return key * 12.; };
    const auto render = [&](int frame) {
        const float leftKey = 0.f, rightKey = (frame >= 1800 && frame < 1948) ? 1.f : 0.f;
        const float* key[]{&leftKey, &rightKey};
        float left = 1.f, right = 1.f;
        float* programme[]{&left, &right};
        accepted = core.processWithDetector(core.beginBlock(1), 1, programme, key, settings, detector)
                     == c::Status::Ok && accepted;
        return std::array{left, right};
    };
    for (int frame = 0; frame < 3500; ++frame) {
        if (frame == 1000) {
            settings.holdMs = 0.f;
            accepted = core.retargetRouting(settings) == c::Status::Ok && accepted;
        }
        const auto output = render(frame);
        if (frame == 3499) check(output[0] == 1.f && output[1] == 1.f, "closed Hold follows the current key");
    }
    settings.holdMs = 500.f;
    accepted = core.retargetRouting(settings) == c::Status::Ok && accepted;
    render(3500);
    const auto reopened = render(3501);
    check(accepted && reopened[0] == 1.f && reopened[1] < .26f,
          "reopening Hold can select a reduction from the last active window");
}

void anUnrecordedHoldBoundaryAppliesNoReduction() {
    c::HoldStorage storage;
    check(storage.prepare(48000., 10.f), "prepare a short reduction history");
    storage.activate(&storage, 1);
    using History = c::HoldStorage::Prehistory;
    storage.pushReduction<History::Zero>(0, 12.f, 0, 0);
    storage.pushReduction<History::Zero>(0, 0.f, 0, 0);
    const auto before = storage.pushReduction<History::Zero>(0, 0.f, 1, 8);
    const auto first = storage.pushReduction<History::Zero>(0, 0.f, 1, 3);
    check(before == 0.f && first == 12.f,
          "an expanding reduction window distinguishes prehistory from its first recorded boundary");
}

void cleanReductionMixRamps() {
    c::Core core;
    c::Settings settings;
    settings.keySource = c::KeySource::External;
    settings.thresholdDb = -30.f;
    settings.ratio = 10.f;
    bool accepted = core.prepare({48000., 1, 2}, settings) == c::Status::Ok;
    const float k = .8f;
    const float* key[]{&k, &k};
    const auto next = [&] {
        float l = 1.f, r = 1.f;
        float* programme[]{&l, &r};
        accepted = core.process(core.beginBlock(1), 0, 1, programme, key, 2, settings) == c::Status::Ok && accepted;
        return l;
    };
    for (int i = 0; i < 4800; ++i) (void)next();
    const float prior = next();
    settings.reductionMix = 0.f;
    const float first = next();
    for (int i = 1; i < 480; ++i) (void)next();
    const float midpoint = next();
    for (int i = 481; i < 960; ++i) (void)next();
    check(accepted && prior < .8f && std::abs(first - prior) < .001f
          && prior < midpoint && midpoint < 1.f && next() == 1.f,
          "a Clean reduction mix edit starts at the playing gain and reaches its new setting continuously");
}

void linkGainBeforeMix() {
    for (const float mix : {.4f, 1.f, 1.7f}) {
        c::Core core;
        c::Settings settings;
        settings.keySource = c::KeySource::External;
        settings.stereoLink = .5f;
        settings.reductionMix = mix;
        check(core.prepare({48000., 1, 2}, settings) == c::Status::Ok, "prepare raw gain linking");
        float left = 1.f, right = 1.f;
        const float loudKey = .125f, quietKey = .875f;
        float *programme[]{&left, &right};
        const float *key[]{&loudKey, &quietKey};
        c::Core::Detector lane{};
        lane.state = &core;
        lane.linkAfterDetection = true;
        lane.linkDomain = c::Core::Detector::LinkDomain::RawGain;
        lane.gain = [](void *, float sample, std::size_t) noexcept { return sample; };
        const auto block = core.beginBlock(1);
        check(core.processWithDetector(block, 1, programme, key, settings, lane) == c::Status::Ok, "process raw link");
        check(std::abs(left - std::pow(loudKey, mix)) < 1.e-6f && std::abs(right - std::pow(.5f, mix)) < 1.e-6f,
              "link the linear detector gains before applying the reduction mix");
    }

    for (const bool moving : {false, true}) {
        c::Core core;
        c::Settings settings;
        settings.keySource = c::KeySource::External;
        settings.stereoLink = 1.f;
        settings.reductionMix = .4f;
        check(core.prepare({48000., 1, 2}, settings) == c::Status::Ok, "prepare shared detector gain");
        float left = 1.f, right = 1.f;
        const float a = .125f, b = .875f;
        float *programme[]{&left, &right};
        const float *key[]{&a, &b};
        std::array<unsigned, 2> mixReads{};
        c::Core::Detector lane{};
        lane.state = &mixReads;
        lane.linkAfterDetection = true;
        lane.linkDomain = c::Core::Detector::LinkDomain::RawGain;
        lane.gain = [](void *, float sample, std::size_t) noexcept { return sample; };
        if (moving) {
            lane.nextMix = [](void *state, std::size_t channel) noexcept {
                ++(*static_cast<std::array<unsigned, 2> *>(state))[channel];
                return channel == 0 ? .4f : 1.7f;
            };
        }
        std::array<float, 2> shaperInputs{};
        const c::Core::GainShaper observe{&shaperInputs, [](void *state, float gain, std::size_t channel) noexcept {
            (*static_cast<std::array<float, 2> *>(state))[channel] = gain;
            return gain;
        }};
        const auto block = core.beginBlock(1);
        check(core.processWithShaper(block, 1, programme, key, settings, lane, observe) == c::Status::Ok, "process shared gain");
        check(std::abs(shaperInputs[0] - std::pow(a, .4f)) < 1.e-6f
              && std::abs(shaperInputs[1] - std::pow(a, moving ? 1.7f : .4f)) < 1.e-6f && left == right,
              "fully linked detector gain preserves independent moving mix values");
        check(mixReads[0] == static_cast<unsigned>(moving) && mixReads[1] == static_cast<unsigned>(moving),
              "each moving mix advances once per channel");
    }
}
void signedStereoDetectors() {
    for (const auto mode : {c::LinkMode::Mid, c::LinkMode::Side, c::LinkMode::MidToSide, c::LinkMode::SideToMid}) {
        for (const float link : {0.f, .5f, 1.f, 1.5f, 2.f}) {
            c::Core engine;
            c::Settings s;
            s.keySource = c::KeySource::External;
            s.stereoLink = link;
            s.linkMode = mode;
            check(engine.prepare({48000., 1, 2}, s) == c::Status::Ok, "prepare signed stereo detector");
            float kl = .5f, kr = -.25f, left = .75f, right = .25f;
            std::array<float, 2> observed{};
            float *programme[]{&left, &right};
            const float *detector[]{&kl, &kr};
            c::Core::Detector lane{};
            lane.state = &observed;
            lane.linkAfterDetection = true;
            lane.gain = [](void *state, float sample, std::size_t channel) noexcept {
                (*static_cast<std::array<float, 2> *>(state))[channel] = sample;
                return .5f + .25f * sample;
            };
            auto ctx = engine.beginBlock(1);
            check(engine.processWithDetector(ctx, 1, programme, detector, s, lane) == c::Status::Ok,
                  "process signed stereo detector");
            if (link > 1.f) {
                const bool focusSide = mode == c::LinkMode::Side || mode == c::LinkMode::SideToMid;
                const float mid = (kl + kr) * .5f;
                const float side = (kl - kr) * .5f;
                const float keep = 2.f - link;
                kl = (focusSide ? keep * mid : mid) + (focusSide ? side : keep * side);
                kr = (focusSide ? keep * mid : mid) - (focusSide ? side : keep * side);
            }
            check(observed[0] == kl && observed[1] == kr, "independent signed key inputs");
            float gl = .5f + .25f * kl, gr = .5f + .25f * kr;
            const float shared = std::min(gl, gr);
            if (link <= 1.f) {
                check(left == .75f * (gl + (shared - gl) * link) &&
                      right == .25f * (gr + (shared - gr) * link), "linear linking of the two gains");
            } else {
                const bool side = mode == c::LinkMode::Side || mode == c::LinkMode::MidToSide;
                const float complement = shared + (1.f - shared) * (link - 1.f);
                const float m = .5f * (side ? complement : shared);
                const float d = .25f * (side ? shared : complement);
                check(left == m + d && right == m - d, "programme component uses selected gain");
            }
        }
    }
}

void movingStereoDetector() {
    c::Core engine;
    c::Settings settings;
    settings.keySource = c::KeySource::External;
    settings.stereoLink = 0.f;
    check(engine.prepare({48000., 1, 2}, settings) == c::Status::Ok, "prepare moving stereo detector");
    std::array<float, 2> observed{};
    c::Core::Detector detector{};
    detector.state = &observed;
    detector.linkAfterDetection = true;
    detector.gain = [](void *state, float sample, std::size_t channel) noexcept {
        (*static_cast<std::array<float, 2> *>(state))[channel] = sample;
        return 1.f;
    };
    detector.reduction = [](void *, float sample, std::size_t) noexcept -> double {
        return sample < 0.f ? 18. : 0.;
    };
    float l = 1.f, r = 1.f, kl = .75f, kr = -.25f;
    float *programme[]{&l, &r};
    const float *key[]{&kl, &kr};
    const auto frame = [&] {
        l = r = 1.f;
        return engine.processWithDetector(engine.beginBlock(1), 1, programme, key, settings, detector)
            == c::Status::Ok;
    };
    bool accepted = frame();
    settings.stereoLink = 2.f;
    accepted = engine.retargetRouting(settings) == c::Status::Ok && accepted;
    for (int sample = 0; sample <= 240; ++sample)
        accepted = frame() && accepted;
    check(accepted && std::abs(observed[0] - .625f) < 1.e-6f && std::abs(observed[1] + .125f) < 1.e-6f,
          "signed key focus advances independently when a link edit crosses the centre");

    settings.stereoLink = 0.f;
    check(engine.prepare({48000., 1, 2}, settings) == c::Status::Ok
          && engine.prepareVariableHold() == c::Status::Ok, "prepare independent moving Hold");
    settings.holdMs = 200.f;
    accepted = engine.retargetRouting(settings) == c::Status::Ok && frame();
    const float held = r;
    kl = kr = 0.f;
    settings.stereoLink = 2.f;
    accepted = engine.retargetRouting(settings) == c::Status::Ok && frame() && accepted;
    settings.stereoLink = 0.f;
    accepted = engine.retargetRouting(settings) == c::Status::Ok && frame() && accepted;
    check(accepted && held < .13f && r == held && l > .99f,
          "retargeting independent detectors keeps a peak held only in the right channel");
}
} // namespace

int main() {
    stereoDetectorHistorySurvivesALinkedInterval();
    holdKeepsAppliedReduction();
    rapidHoldGrowthKeepsPreviouslyObservedPeaks();
    reopeningHoldReusesTheParkedWindow();
    anUnrecordedHoldBoundaryAppliesNoReduction();
    cleanReductionMixRamps();
    movingStereoDetector();
    linkEditRoutesDetectorMakeup();
    signedStereoDetectors();
    linkGainBeforeMix();
    reductionMixAtEveryRate();
    controlsAndLifecycle();
    validationAndAliases();
    splitsAndControls<float>();
    splitsAndControls<double>();
    keyAndLink();
    precisionAndStaticLaws();
    makeupAutomation();
    measuredGainEnvelope();
    nonFiniteInput<float>();
    nonFiniteInput<double>();
    holdWindow();
    fixedHold();
    holdInvalidInput<float>();
    holdInvalidInput<double>();
    holdReset();
    check(allocations == 0 && deallocations == 0, "audio callbacks allocate and deallocate nothing");
    std::printf("Mix compressor: %d checks, %d failures; %llu compared samples; audio allocations %zu/%zu\n",
                checks, failures, static_cast<unsigned long long>(comparedSamples), allocations,
                deallocations);
    return failures ? 1 : 0;
}
