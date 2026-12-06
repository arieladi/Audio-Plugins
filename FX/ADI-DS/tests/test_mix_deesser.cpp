// SPDX-License-Identifier: AGPL-3.0-or-later
// Authored generated signals and component contracts, no external fixtures.
#include "adi/mix/deesser/ControlMapping.hpp"
#include "adi/mix/deesser/Core.hpp"
#include "adi/mix/deesser/Processor.hpp"
#include "adi/mix/deesser/detail/InclusivePeak.hpp"
#include "adi/mix/filters/MatchedSection.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>

namespace {
bool audio = false;
int failAfter = -1;
std::size_t allocations = 0, frees = 0;
} // namespace
#if defined(__GNUC__) && !defined(__clang__)
#define ADI_TEST_NOINLINE __attribute__((noinline))
#else
#define ADI_TEST_NOINLINE
#endif
ADI_TEST_NOINLINE void *operator new(std::size_t n) {
    if (audio)
        ++allocations;
    if (failAfter == 0)
        throw std::bad_alloc();
    if (failAfter > 0)
        --failAfter;
    if (void *p = std::malloc(n ? n : 1))
        return p;
    throw std::bad_alloc();
}
ADI_TEST_NOINLINE void *operator new[](std::size_t n) { return ::operator new(n); }
ADI_TEST_NOINLINE void operator delete(void *p) noexcept {
    if (audio && p)
        ++frees;
    std::free(p);
}
ADI_TEST_NOINLINE void operator delete[](void *p) noexcept { ::operator delete(p); }
ADI_TEST_NOINLINE void operator delete(void *p, std::size_t) noexcept { ::operator delete(p); }
ADI_TEST_NOINLINE void operator delete[](void *p, std::size_t) noexcept { ::operator delete(p); }
#undef ADI_TEST_NOINLINE

namespace {
namespace d = adi::mix::deesser;
constexpr std::size_t count = 8192;
template <class T> using Audio = std::array<std::array<T, count>, 2>;
int checks = 0, failures = 0;
std::uint64_t samples = 0;
void check(bool ok, const char *name) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", name);
    }
}
template <class T> Audio<T> signal(std::size_t start = 0) {
    Audio<T> result{};
    for (std::size_t i = 0; i < count; ++i) {
        const double t = static_cast<double>(i + start);
        const double envelope = (i / 1024) % 2 == 0 ? .08 : .6;
        result[0][i] =
            static_cast<T>(static_cast<float>(envelope * std::sin(t * .763) + .017 * std::cos(t * .079)));
        result[1][i] = static_cast<T>(
            static_cast<float>(envelope * .7 * std::sin(t * .917) - .023 * std::cos(t * .113)));
    }
    return result;
}
template <class T> bool equal(const Audio<T> &a, const Audio<T> &b) {
    samples += count * 2;
    return std::memcmp(a.data(), b.data(), sizeof(a)) == 0;
}
template <class T>
bool run(d::Core &core, Audio<T> &main, const Audio<T> *key, const d::Settings &s, std::size_t block = 256,
         bool split = false) {
    bool ok = true;
    for (std::size_t base = 0; base < count; base += block) {
        const auto n = static_cast<std::int32_t>(std::min(block, count - base));
        T *planes[]{main[0].data() + base, main[1].data() + base};
        const T *keys[]{key ? (*key)[0].data() + base : nullptr, key ? (*key)[1].data() + base : nullptr};
        audio = true;
        const auto context = core.beginBlock(n);
        if (split && n > 3) {
            ok = ok && core.process(context, 0, 3, planes, keys, key ? 2 : 0, s) == d::Status::Ok;
            ok = ok && core.process(context, 3, n - 3, planes, keys, key ? 2 : 0, s) == d::Status::Ok;
        } else
            ok = ok && core.process(context, 0, n, planes, keys, key ? 2 : 0, s) == d::Status::Ok;
        audio = false;
    }
    return ok;
}
void mappings() {
    check(d::thresholdFromNormalized(.5f) == -30, "threshold physical mapping");
    check(d::thresholdFromNormalized(0) == -180 && d::thresholdFromNormalized(.01f) == -135 &&
              d::thresholdFromNormalized(.02f) == -90 && d::thresholdFromNormalized(.2f) == -48 &&
              d::thresholdFromNormalized(1) == 0,
          "full piecewise threshold and finite endpoints");
    check(d::rangeFromNormalized(.5f) == 12, "range physical mapping");
    check(d::panFromNormalized(0) == -1 && d::panFromNormalized(.5f) == 0 && d::panFromNormalized(1) == 1,
          "pan endpoints");
    check(d::gainFromNormalized(0) == 0 && std::abs(*d::gainFromNormalized(.5f) - 1) < 1e-6f,
          "gain mute and unity");
    const float low = .1f * .1f * 2.07940936088562f;
    check(std::abs(*d::gainFromNormalized(.1f) - low) < 1e-8f, "quadratic low gain tail");
    check(std::abs(*d::frequencyFromNormalized(0) - 2000) < .01f &&
              std::abs(*d::frequencyFromNormalized(1) - 20000) < .01f,
          "frequency range");
    check(!d::thresholdFromNormalized(-1) && !d::rangeFromNormalized(2) &&
              !d::gainFromNormalized(std::numeric_limits<float>::infinity()) &&
              !d::frequencyFromNormalized(std::numeric_limits<float>::quiet_NaN()) &&
              !d::panFromNormalized(2),
          "invalid mappings refuse");
}
void scalarAdmission() {
    constexpr float epsilon = std::numeric_limits<float>::epsilon();
    auto threshold = d::ScalarControlState::threshold();
    auto range = d::ScalarControlState::range();
    auto level = d::ScalarControlState::level();
    auto pan = d::ScalarControlState::pan();
    check(threshold.rawValue() == .4f && threshold.physicalValue() == -36 && range.rawValue() == 6 &&
              range.physicalValue() == 6 && range.normalizedValue() == .25f && level.rawValue() == 0 &&
              level.physicalValue() == 1 && pan.rawValue() == 0 && pan.physicalValue() == 0,
          "individual scalar factories retain exact raw defaults");
    check(threshold.admitNormalized(.4f + epsilon) == d::Admission::Unchanged &&
              threshold.rawValue() == .4f &&
              threshold.admitNormalized(.4f + 2 * epsilon) == d::Admission::Changed,
          "threshold raw epsilon boundary is strict");
    check(threshold.admitNormalized(.7f) == d::Admission::Changed &&
              threshold.admitNormalized(.7f + epsilon) == d::Admission::Unchanged &&
              threshold.rawValue() == .7f &&
              threshold.admitNormalized(.7f + 2 * epsilon) == d::Admission::Changed,
          "deadband compares current admitted target, not factory default");
    check(range.admitNormalized(0) == d::Admission::Changed &&
              range.admitNormalized(epsilon / 24) == d::Admission::Unchanged && range.rawValue() == 0 &&
              range.admitNormalized(epsilon / 12) == d::Admission::Changed && range.rawValue() == 2 * epsilon,
          "range admission operates in raw dB, not unit space");
    check(
        level.admitNormalized(.5f + epsilon * .5f) == d::Admission::Unchanged && level.physicalValue() == 1 &&
            level.admitNormalized(.5f + epsilon) == d::Admission::Changed && level.physicalValue() > 1 &&
            pan.admitNormalized(.5f + epsilon * .5f) == d::Admission::Unchanged && pan.physicalValue() == 0 &&
            pan.admitNormalized(.5f + epsilon) == d::Admission::Changed && pan.rawValue() == 2 * epsilon,
        "bipolar raw deadband preserves fresh level and pan");
    const auto retained = threshold.rawValue();
    check(threshold.admitNormalized(-1) == d::Admission::Invalid &&
              threshold.admitNormalized(std::numeric_limits<float>::infinity()) == d::Admission::Invalid &&
              threshold.admitNormalized(std::numeric_limits<float>::quiet_NaN()) == d::Admission::Invalid &&
              threshold.rawValue() == retained,
          "invalid admission preserves current scalar target");
    threshold.reset();
    range.reset();
    level.reset();
    pan.reset();
    check(threshold.rawValue() == .4f && range.rawValue() == 6 && level.rawValue() == 0 &&
              pan.rawValue() == 0,
          "explicit scalar reset restores individual defaults");
    bool monotonic = true;
    float previous = -180;
    for (int i = 0; i <= 4096; ++i) {
        const float value = static_cast<float>(i) / 4096;
        const auto db = d::thresholdFromNormalized(value);
        monotonic = monotonic && db && std::isfinite(*db) && *db >= previous && *db <= 0;
        if (db)
            previous = *db;
    }
    check(monotonic, "complete threshold curve is finite and monotone across all pieces");
    bool edges = true;
    for (const float knot : {.02f, .1f, .2f}) {
        const float below = *d::thresholdFromNormalized(std::nextafter(knot, 0.0f));
        const float at = *d::thresholdFromNormalized(knot);
        const float above = *d::thresholdFromNormalized(std::nextafter(knot, 1.0f));
        edges = edges && below <= at && at <= above && above - below < .0001f;
    }
    check(edges, "adjacent floats preserve continuity at every threshold knot");
    for (auto control : {d::ScalarControlState::threshold(), d::ScalarControlState::range(),
                         d::ScalarControlState::level(), d::ScalarControlState::pan()}) {
        const auto before = allocations;
        audio = true;
        const auto zero = control.admitNormalized(0);
        const auto one = control.admitNormalized(1);
        const float value = control.physicalValue();
        audio = false;
        check(zero == d::Admission::Changed && one == d::Admission::Changed && std::isfinite(value) &&
                  control.normalizedValue() == 1 && allocations == before,
              "scalar endpoints require no allocation");
    }
}
void endpoints() {
    for (const auto mode : {d::Mode::Allround, d::Mode::SingleVocal}) {
        for (const auto &point : {std::array<float, 2>{-180, 12},
                                  {-135, 12},
                                  {-90, 12},
                                  {0, 12},
                                  {-30, 0},
                                  {-180, 0},
                                  {-std::numeric_limits<float>::epsilon(), 24}}) {
            d::Settings s;
            s.mode = mode;
            s.stereoLink = .25f;
            s.thresholdDb = point[0];
            s.rangeDb = point[1];
            d::Core a, b;
            check(a.prepare({}, s) == d::Status::Ok && b.prepare({}, s) == d::Status::Ok,
                  "threshold and range endpoints prepare");
            const auto original = signal<float>();
            auto unityGraph = original;
            for (std::size_t i = 0; i < count; ++i) {
                const float side = (original[1][i] - original[0][i]) * .5f;
                const float mid = side + original[0][i];
                unityGraph[0][i] = mid - side;
                unityGraph[1][i] = side + mid;
            }
            auto x = original, y = original;
            check(run(a, x, static_cast<const Audio<float> *>(nullptr), s) &&
                      run(b, y, static_cast<const Audio<float> *>(nullptr), s, 137, true) && equal(x, y),
                  "endpoint full output is block and segment invariant");
            bool finite = true;
            for (const auto &plane : x)
                for (const float value : plane)
                    finite = finite && std::isfinite(value);
            const bool neutral =
                s.rangeDb == 0 || std::abs(s.thresholdDb) <= std::numeric_limits<float>::epsilon();
            check(finite && (!neutral || equal(x, unityGraph)),
                  "endpoint gains remain finite and zero scale preserves unity M/S reconstruction");
            check(a.restore(s) == d::Status::Ok && b.restore(s) == d::Status::Ok,
                  "endpoint identical restore retains stream");
            x = signal<float>(count);
            y = x;
            check(run(a, x, static_cast<const Audio<float> *>(nullptr), s) &&
                      run(b, y, static_cast<const Audio<float> *>(nullptr), s) && equal(x, y),
                  "endpoint history continues after identical restore");
        }
        d::Settings s;
        s.mode = mode;
        s.monitor = d::Monitor::Sidechain;
        auto zero = s;
        zero.thresholdDb = 0;
        zero.rangeDb = 0;
        d::Core a, b;
        auto x = signal<float>(), y = x;
        check(a.prepare({}, s) == d::Status::Ok && b.prepare({}, zero) == d::Status::Ok &&
                  run(a, x, static_cast<const Audio<float> *>(nullptr), s) &&
                  run(b, y, static_cast<const Audio<float> *>(nullptr), zero) && equal(x, y),
              "neutral endpoints preserve filtered sidechain monitor graph");
    }
}
void stereoClassifierPreservesEverySectionBoundary() {
    using adi::mix::filters::Coefficients;
    using adi::mix::filters::DfiSection;
    const auto kernel = DfiSection::selectStereoClassifier();
    if (kernel == nullptr) return;
    std::array<std::array<DfiSection, 4>, 2> sections, reference;
    constexpr std::size_t frames = 37;
    bool equal = true;
    for (int block = 0; block < 20; ++block) {
        std::array<std::array<float, frames>, 2> input;
        for (std::size_t ch = 0; ch < input.size(); ++ch) {
            for (std::size_t band = 0; band < sections[ch].size(); ++band) {
                const auto index = static_cast<double>(ch + band + static_cast<std::size_t>(block));
                const Coefficients coefficients{.31 + .005 * index, .12, .21, -.42, .06};
                equal = equal && sections[ch][band].setCoefficients(coefficients)
                              && reference[ch][band].setCoefficients(coefficients);
            }
            for (std::size_t i = 0; i < frames; ++i)
                input[ch][i] = static_cast<float>(std::sin((static_cast<double>(i) + block * 37.) * (.19 + .3 * static_cast<double>(ch))));
        }
        if (block == 2) input[0][3] = std::numeric_limits<float>::quiet_NaN();
        if (block == 8) input[1][12] = -std::numeric_limits<float>::infinity();
        std::array<std::array<float, 4>, frames> output;
        kernel(sections[0].data(), sections[1].data(), input[0].data(), input[1].data(), output.data(), frames);
        for (std::size_t ch = 0; ch < 2; ++ch)
            for (std::size_t i = 0; i < frames; ++i)
                for (std::size_t band = 0; band < 2; ++band) {
                    const auto a = 2 * band;
                    const float value = reference[ch][a + 1].process(reference[ch][a].process(input[ch][i]));
                    equal = equal && output[i][2 * ch + band] == value;
                }
    }
    check(equal, "stereo classifier preserves each float boundary on odd blocks and coefficient changes");
}

void pairedSectionsPreserveIndividualStates() {
    using adi::mix::filters::Coefficients;
    using adi::mix::filters::DfiSection;
    const Coefficients low{.2, .15, .12, -.51, .15};
    const Coefficients high{.91, -.34, .14, -.30, .08};
    DfiSection first, second, firstReference, secondReference;
    bool equal = true;
    for (int block = 0; block < 20; ++block) {
        const auto& a = block < 10 ? low : high;
        const auto& b = block < 10 ? high : low;
        equal = equal && first.setCoefficients(a) && second.setCoefficients(b)
                      && firstReference.setCoefficients(a) && secondReference.setCoefficients(b);
        std::array<float, 37> left{}, right{};
        for (std::size_t i = 0; i < left.size(); ++i) {
            const auto n = static_cast<double>(i) + static_cast<double>(block)*37.;
            left[i] = static_cast<float>(std::cos(n*.37));
            right[i] = static_cast<float>(std::sin(n*.093));
        }
        if (block == 2) left[4] = std::numeric_limits<float>::quiet_NaN();
        if (block == 7) right[13] = -std::numeric_limits<float>::infinity();
        auto referenceLeft = left;
        auto referenceRight = right;
        firstReference.processInPlace(referenceLeft);
        secondReference.processInPlace(referenceRight);
        first.processPair(second, std::span(left).first(13), std::span(right).first(13));
        first.processPair(second, std::span(left).subspan(13), std::span(right).subspan(13));
        equal = equal && left == referenceLeft && right == referenceRight;
    }
    check(equal, "paired filter sections preserve float stage boundaries and individual histories");
}
void queue() {
    for (const std::uint32_t window : {0u, 1u, 7u, 240u}) {
        d::detail::InclusivePeak peak;
        peak.prepare(window);
        std::array<float, 2048> values{};
        for (std::size_t i = 0; i < values.size(); ++i)
            values[i] = static_cast<float>((i * 59 + 17) % 163) / 163.0f;
        bool ok = true;
        for (std::size_t i = 0; i < values.size(); ++i) {
            float expected = 0;
            const auto first = i > window ? i - window : 0;
            for (auto j = first; j <= i; ++j)
                expected = std::max(expected, values[j]);
            audio = true;
            const float actual = peak.push(values[i]);
            audio = false;
            ok = ok && actual == expected;
        }
        check(ok, "inclusive bounded queue matches direct maximum");
        peak.reset();
        check(peak.push(0) == 0, "queue reset discards retained maxima");
    }
}
void splitsAndPrecision() {
    for (const auto mode : {d::Mode::Allround, d::Mode::SingleVocal})
        for (const double rate : {44100.0, 48000.0, 96000.0}) {
            d::Settings s;
            s.mode = mode;
            s.stereoLink = .25f;
            d::Core a, b, c, wide;
            check(a.prepare({rate, 1024, 2}, s) == d::Status::Ok &&
                      b.prepare({rate, 1024, 2}, s) == d::Status::Ok &&
                      c.prepare({rate, 1024, 2}, s) == d::Status::Ok &&
                      wide.prepare({rate, 1024, 2}, s) == d::Status::Ok,
                  "prepare both modes/rates");
            auto x = signal<float>(), y = x, z = x;
            auto w = signal<double>();
            check(run(a, x, static_cast<const Audio<float> *>(nullptr), s, 1024) &&
                      run(b, y, static_cast<const Audio<float> *>(nullptr), s, 257) &&
                      run(c, z, static_cast<const Audio<float> *>(nullptr), s, 1024, true) &&
                      run(wide, w, static_cast<const Audio<double> *>(nullptr), s, 64),
                  "all callback partitions accepted");
            check(equal(x, y) && equal(x, z), "full output block/segment invariance");
            bool same = true;
            for (std::size_t ch = 0; ch < 2; ++ch)
                for (std::size_t i = 0; i < count; ++i)
                    same = same && w[ch][i] == static_cast<double>(x[ch][i]);
            samples += count * 2;
            check(same, "double IO is same float engine");
        }
}
void aliasesAndRoutes() {
    for (const auto mode : {d::Mode::Allround, d::Mode::SingleVocal}) {
        d::Settings s;
        s.mode = mode;
        s.keySource = d::KeySource::External;
        s.stereoLink = .25f;
        d::Core a, b;
        check(a.prepare({}, s) == d::Status::Ok && b.prepare({}, s) == d::Status::Ok,
              "external alias prepare");
        auto x = signal<float>(), y = x, key = x;
        std::swap(key[0], key[1]);
        check(run(a, x, &key, s), "independent crossed key oracle");
        bool ok = true;
        for (std::size_t base = 0; base < count; base += 256) {
            float *p[]{y[0].data() + base, y[1].data() + base};
            const float *k[]{p[1], p[0]};
            audio = true;
            const auto context = b.beginBlock(256);
            ok = ok && b.process(context, 0, 256, p, k, 2, s) == d::Status::Ok;
            audio = false;
        }
        check(ok && equal(x, y), "cross main/key aliases preserve original samples");
        d::Core absent, silence;
        check(absent.prepare({}, s) == d::Status::Ok && silence.prepare({}, s) == d::Status::Ok,
              "silent key prepare");
        x = signal<float>();
        y = x;
        Audio<float> zero{};
        check(run(absent, x, static_cast<const Audio<float> *>(nullptr), s) && run(silence, y, &zero, s) &&
                  equal(x, y),
              "absent key is explicit silence with active graph");
    }
    for (const auto monitor : {d::Monitor::Normal, d::Monitor::Sidechain, d::Monitor::Removed}) {
        d::Settings s;
        s.monitor = monitor;
        s.stereoLink = .25f;
        d::Core a, b;
        auto changed = s;
        changed.outputGain = 2;
        check(a.prepare({}, s) == d::Status::Ok && b.prepare({}, changed) == d::Status::Ok,
              "monitor prepare");
        auto x = signal<float>(), y = x;
        check(run(a, x, static_cast<const Audio<float> *>(nullptr), s) &&
                  run(b, y, static_cast<const Audio<float> *>(nullptr), changed),
              "monitor processing");
        if (monitor == d::Monitor::Normal)
            for (auto &plane : x)
                for (auto &v : plane)
                    v *= 2;
        check(equal(x, y), "only normal monitor follows output gain");
    }
    d::Settings s;
    s.stereoLink = .25f;
    d::Core wet, removed;
    auto r = s;
    r.monitor = d::Monitor::Removed;
    check(wet.prepare({}, s) == d::Status::Ok && removed.prepare({}, r) == d::Status::Ok,
          "removed graph prepare");
    auto original = signal<float>(), x = original, y = original;
    check(run(wet, x, static_cast<const Audio<float> *>(nullptr), s) &&
              run(removed, y, static_cast<const Audio<float> *>(nullptr), r),
          "removed graph processing");
    for (std::size_t ch = 0; ch < 2; ++ch)
        for (std::size_t i = 0; i < count; ++i)
            original[ch][i] -= x[ch][i];
    check(equal(original, y), "removed equals input minus normal wet before output level");
}
void refusalAndLifecycle() {
    d::Core a, b, foreign;
    d::Settings s;
    s.mode = d::Mode::SingleVocal;
    s.stereoLink = .25f;
    check(a.prepare({}, s) == d::Status::Ok && b.prepare({}, s) == d::Status::Ok &&
              foreign.prepare({}, s) == d::Status::Ok,
          "lifecycle prepare");
    auto x = signal<float>(), y = x;
    check(run(a, x, static_cast<const Audio<float> *>(nullptr), s) &&
              run(b, y, static_cast<const Audio<float> *>(nullptr), s),
          "lifecycle warm");
    for (int fail = 0; fail < 7; ++fail) {
        failAfter = fail;
        const auto status = a.prepare({}, s);
        failAfter = -1;
        check(status == d::Status::AllocationFailed && a.isPrepared(),
              "every fresh prepare allocation failure preserves stream");
        failAfter = fail;
        const auto again = a.reprepare({48000, 1024, 2});
        failAfter = -1;
        check(again == d::Status::AllocationFailed && a.isPrepared(),
              "every reprepare allocation failure preserves stream");
    }
    check(a.restore(s) == d::Status::Ok, "identical restore admitted");
    x = signal<float>(count);
    y = x;
    check(run(a, x, static_cast<const Audio<float> *>(nullptr), s) &&
              run(b, y, static_cast<const Audio<float> *>(nullptr), s) && equal(x, y),
          "failed prepare and identical restore retain all continuation");
    a.reset();
    check(b.reprepare({48000, 1024, 2}) == d::Status::Ok, "same rate reprepare admitted");
    x = signal<float>(2 * count);
    y = x;
    check(run(a, x, static_cast<const Audio<float> *>(nullptr), s) &&
              run(b, y, static_cast<const Audio<float> *>(nullptr), s) && equal(x, y),
          "reset/reprepare share retained classifier lifetime");
    check(a.reprepare({44100, 512, 2}) == d::Status::UnsupportedConfiguration &&
              a.prepare({32000, 512, 2}, s) == d::Status::InvalidSpec &&
              a.prepare({48000, 512, 1}, s) == d::Status::UnsupportedLayout,
          "unsupported lifecycle does not mutate");
    auto settings = s;
    settings.quality = d::Quality::Times2;
    check(a.prepare({}, settings) == d::Status::UnsupportedConfiguration, "quality rejected");
    settings = s;
    settings.band = d::Band::Split;
    check(a.prepare({}, settings) == d::Status::UnsupportedConfiguration, "Split rejected");
    settings = s;
    settings.stereoLink = .75f;
    d::Core selective;
    check(selective.prepare({}, settings) == d::Status::Ok, "Single Vocal supports selective Mid/Side linking");
    settings = s;
    settings.rangeDb = -1;
    check(a.prepare({}, settings) == d::Status::InvalidSettings, "negative range rejected");
    settings = s;
    settings.thresholdDb = std::numeric_limits<float>::quiet_NaN();
    check(a.restore(settings) == d::Status::InvalidSettings, "nonfinite settings rejected");
    settings.thresholdDb = -181;
    check(a.restore(settings) == d::Status::InvalidSettings, "threshold below finite floor rejected");
    settings.thresholdDb = 1;
    check(a.restore(settings) == d::Status::InvalidSettings, "positive threshold rejected");

    a.reset();
    b.reset();
    x = signal<float>();
    y = x;
    float *p[]{x[0].data(), x[1].data()};
    float *q[]{y[0].data(), y[1].data()};
    const auto context = a.beginBlock(256), control = b.beginBlock(256), other = foreign.beginBlock(256);
    check(context.valid() && !a.beginBlock(256).valid(), "incomplete physical block prevents begin");
    audio = true;
    auto status = a.process(other, 0, 256, p, nullptr, 0, s);
    audio = false;
    check(status == d::Status::InvalidBlock, "foreign context rejected");
    settings = s;
    settings.thresholdDb = -36;
    audio = true;
    status = a.process(context, 0, 128, p, nullptr, 0, settings);
    audio = false;
    check(status == d::Status::UnsupportedConfiguration && equal(x, y),
          "moving setting refused before audio/cursor");
    const float *partial[]{p[0] + 1, p[1]};
    audio = true;
    status = a.process(context, 0, 128, p, partial, 2, s);
    audio = false;
    check(status == d::Status::InvalidBuffers && equal(x, y), "partial overlap refused atomically");
    const float *missing[]{p[0], nullptr};
    check(a.process(context, 0, 128, p, missing, 2, s) == d::Status::InvalidBuffers &&
              a.process(context, 0, 128, p, partial, 1, s) == d::Status::UnsupportedLayout,
          "null plane and mono key refusal");
    float *duplicate[]{p[0], p[0]};
    check(a.process(context, 0, 128, duplicate, nullptr, 0, s) == d::Status::InvalidBuffers && equal(x, y),
          "overlapping main planes refuse before write");
    check(a.process(context, 0, 128, p, nullptr, 0, s) == d::Status::Ok, "corrected segment retry");
    settings = s;
    settings.inputGain = .5f;
    check(a.process(context, 128, 128, p, nullptr, 0, settings) == d::Status::UnsupportedConfiguration &&
              a.process(context, 128, 128, p, nullptr, 0, s) == d::Status::Ok &&
              b.process(control, 0, 256, q, nullptr, 0, s) == d::Status::Ok && equal(x, y),
          "within-block rejection retains exact continuation");
    a.reset();
    check(a.process(context, 0, 256, p, nullptr, 0, s) == d::Status::InvalidBlock,
          "reset invalidates context");
}
void selectiveAndFilters() {
    {
        d::Core core;
        d::Settings s;
        auto x = signal<float>();
        for (std::size_t i = 0; i < count; ++i)
            x[1][i] = -x[0][i];
        const auto original = x;
        check(core.prepare({}, s) == d::Status::Ok &&
                  run(core, x, static_cast<const Audio<float> *>(nullptr), s) && equal(x, original),
              "fully linked Mid detector cancels antiphase key exactly");
    }
    for (const auto mode : {d::LinkMode::Mid, d::LinkMode::Side})
        for (const float link : {0.0f, .25f, .5f, .75f, 1.0f}) {
            d::Settings s;
            s.linkMode = mode;
            s.stereoLink = link;
            d::Core a, b;
            check(a.prepare({}, s) == d::Status::Ok && b.prepare({}, s) == d::Status::Ok,
                  "Allround link endpoints prepare");
            auto x = signal<float>(), y = x;
            check(run(a, x, static_cast<const Audio<float> *>(nullptr), s) &&
                      run(b, y, static_cast<const Audio<float> *>(nullptr), s, 137, true) && equal(x, y),
                  "selective link partitions invariant");
        }
    {
        auto highFrequency = signal<float>();
        for (std::size_t i = 0; i < count; ++i) {
            const float sample = i % 2 == 0 ? .5f : -.5f;
            highFrequency[0][i] = highFrequency[1][i] = sample;
        }
        auto closed = highFrequency, open = highFrequency;
        d::Settings s;
        s.monitor = d::Monitor::Sidechain;
        s.highPassHz = 2000;
        s.lowPassHz = 19999;
        d::Core belowStop, atStop;
        bool ok = belowStop.prepare({}, s) == d::Status::Ok &&
                  run(belowStop, closed, static_cast<const Audio<float>*>(nullptr), s);
        s.lowPassHz = 20000;
        ok = ok && atStop.prepare({}, s) == d::Status::Ok &&
             run(atStop, open, static_cast<const Audio<float>*>(nullptr), s);
        check(ok && std::abs(open[0].back()) > .49f && std::abs(closed[0].back()) < .4f,
              "upper key frequency stop opens the high end of the audition");
    }
    for (const auto &pair : {std::array<float, 2>{2000, 7500}, {3000, 7500}, {2000, 14000}, {3000, 14000}}) {
        d::Settings s;
        s.monitor = d::Monitor::Sidechain;
        s.highPassHz = pair[0];
        s.lowPassHz = pair[1];
        d::Core a, b;
        auto v = s;
        v.mode = d::Mode::SingleVocal;
        check(a.prepare({}, s) == d::Status::Ok && b.prepare({}, v) == d::Status::Ok,
              "fixed coupled filter prepare");
        auto x = signal<float>(), y = x;
        check(run(a, x, static_cast<const Audio<float> *>(nullptr), s) &&
                  run(b, y, static_cast<const Audio<float> *>(nullptr), v) && equal(x, y),
              "sidechain monitor independent of classifier");
    }
    d::Core a, b;
    d::Settings s;
    check(a.prepare({48000.0001, 512, 2}, s) == d::Status::Ok &&
              b.prepare({48000.0002, 512, 2}, s) == d::Status::Ok,
          "equal float rounded rates prepare");
    auto x = signal<float>(), y = x;
    check(run(a, x, static_cast<const Audio<float> *>(nullptr), s) &&
              run(b, y, static_cast<const Audio<float> *>(nullptr), s) && equal(x, y),
          "equal float rounded rate coefficient contract");
}
template<class T> void nonfiniteRecovery() {
    for (const auto source : {d::KeySource::Internal,d::KeySource::External})
        for (const auto monitor : {d::Monitor::Normal,d::Monitor::Sidechain}) {
            d::Settings s;s.keySource=source;s.monitor=monitor;
            d::Core dirty,zeroed;
            check(dirty.prepare({},s)==d::Status::Ok&&zeroed.prepare({},s)==d::Status::Ok,"nonfinite DS fixtures prepare");
            bool ok=true,exact=true;
            for(int block=0;block<128;++block) {
                std::array<std::array<T,256>,2> a{},key{};
                for(std::size_t ch=0;ch<2;++ch) for(std::size_t i=0;i<256;++i) {
                    a[ch][i]=static_cast<T>(.02*std::sin(static_cast<double>(block*256)+static_cast<double>(i)*.7));
                    key[ch][i]=static_cast<T>(.1*std::cos(static_cast<double>(i)*.13));
                }
                auto b=a,expectedKey=key;
                if(block==0) {
                    a[0][17]=std::numeric_limits<T>::quiet_NaN();b[0][17]=0;
                    a[1][33]=std::numeric_limits<T>::infinity();b[1][33]=0;
                    key[0][9]=-std::numeric_limits<T>::infinity();expectedKey[0][9]=0;
                    key[1][70]=std::numeric_limits<T>::quiet_NaN();expectedKey[1][70]=0;
                }
                const auto savedKey=key;
                T* x[]{a[0].data(),a[1].data()};T* y[]{b[0].data(),b[1].data()};
                const T* k[]{key[0].data(),key[1].data()};const T* z[]{expectedKey[0].data(),expectedKey[1].data()};
                audio=true;
                const auto cx=dirty.beginBlock(256),cy=zeroed.beginBlock(256);
                ok=(dirty.process(cx,0,17,x,k,2,s)==d::Status::Ok)&&ok;
                ok=(dirty.process(cx,17,239,x,k,2,s)==d::Status::Ok)&&ok;
                ok=(zeroed.process(cy,0,256,y,z,2,s)==d::Status::Ok)&&ok;
                audio=false;
                exact=(a==b)&&std::memcmp(&key,&savedKey,sizeof(key))==0&&exact;
            }
            check(ok&&exact,"DS bad programme/key samples equal explicit zeros, recover without reset and leave const keys unchanged");
        }
}
void highRates() {
    for(double rate : {176400.,192000.,384000.,768000.}) {
        d::Core core;d::Settings s;
        auto a=signal<float>();
        check(core.prepare({rate,512,2},s)==d::Status::Ok&&run(core,a,static_cast<const Audio<float>*>(nullptr),s),"DS accepts DAW high rates and processes finite programme");
    }
}
void monoExternalKey() {
    constexpr int frames = 127;
    d::Options options;
    options.settings.keySource = d::KeySource::External;
    options.settings.monitor = d::Monitor::Sidechain;
    d::Processor mono, stereo;
    check(mono.prepare({48000, frames, 2}, options) == d::Status::Ok
          && stereo.prepare({48000, frames, 2}, options) == d::Status::Ok, "mono key preparation");
    std::array<float,frames> key{};
    for (std::size_t i=0; i<key.size(); ++i)
        key[i] = static_cast<float>(.5 * std::sin(static_cast<double>(i) * .9));
    std::array<float,frames> l{}, r{}, expectedL{}, expectedR{};
    float* a[]{l.data(), r.data()};
    float* b[]{expectedL.data(), expectedR.data()};
    const float* one[]{key.data()};
    const float* two[]{key.data(), key.data()};
    check(mono.process(a,one,1,frames,options)==d::Status::Ok &&
          stereo.process(b,two,2,frames,options)==d::Status::Ok && l==expectedL && r==expectedR &&
          std::any_of(l.begin(),l.end(),[](float v){return std::abs(v)>.001f;}),
          "one mono key plane drives both channels and equals a duplicated stereo key");
}
void movingKeyCuts() {
    constexpr int frames = 127;
    d::Options options;
    options.settings.monitor = d::Monitor::Sidechain;
    d::Processor unchanged, edited;
    check(unchanged.prepare({48000, frames, 2}, options) == d::Status::Ok
          && edited.prepare({48000, frames, 2}, options) == d::Status::Ok, "key-band automation preparation");
    auto next = options;
    double settledDifference = 0;
    for (int block = 0; block < 120; ++block) {
        if (block == 4)
            next.settings.highPassHz = 2250.0f;
        std::array<float,frames> first{}, second{};
        for (std::size_t i = 0; i < first.size(); ++i) {
            const double n = static_cast<double>(frames * block) + static_cast<double>(i);
            first[i] = static_cast<float>(.45 * std::sin(n * .264) + .16 * std::sin(n * 1.31));
            second[i] = static_cast<float>(.27 * std::cos(n * .35));
        }
        auto controlL = first, controlR = second;
        float* control[]{controlL.data(),controlR.data()};
        float* changed[]{first.data(),second.data()};
        audio = true;
        const auto statusA = unchanged.process(control,nullptr,0,frames,options);
        const auto statusB = edited.process(changed,nullptr,0,frames,next);
        audio = false;
        check(statusA == d::Status::Ok && statusB == d::Status::Ok, "key-band movement remains valid");
        if (block == 4)
            check(std::equal(first.begin(), first.begin()+4, controlL.begin()) &&
                  std::equal(second.begin(), second.begin()+4, controlR.begin()),
                  "key-band motion begins at the preceding coefficients");
        if (block >= 115)
            for (std::size_t i = 0; i < first.size(); ++i)
                settledDifference += std::abs(first[i] - controlL[i]);
    }
    check(settledDifference > 1.0, "the moved key band reaches a distinct settled response");
}

void narrowKeyAutomation() {
    constexpr int frames = 64;
    constexpr std::array<float, 8> pattern{.25f, -.125f, .5f, .3125f, -.375f, .0625f, -.5f, .1875f};
    constexpr std::array<int, 4> probeBlocks{64, 67, 79, 96};
    constexpr std::array<float, 4> expected{-.28511912f, -.31478524f, -.28352827f, .16823396f};
    d::Options options;
    options.settings.monitor = d::Monitor::Sidechain;
    options.settings.highPassHz = 2000;
    options.settings.lowPassHz = 15000;
    d::Processor processor;
    check(processor.prepare({48000., frames, 2}, options) == d::Status::Ok, "wide to narrow detector preparation");
    std::size_t probe = 0;
    bool valid = true;
    for (int block = 0; block <= probeBlocks.back(); ++block) {
        if (block == probeBlocks.front())
            options.settings.highPassHz = 9600;
        std::array<float, frames> left{}, right{};
        for (std::size_t i = 0; i < left.size(); ++i)
            left[i] = right[i] = pattern[i % pattern.size()];
        float* channels[]{left.data(), right.data()};
        valid = valid && processor.process(channels, nullptr, 0, frames, options) == d::Status::Ok;
        if (block == probeBlocks[probe]) {
            valid = valid && std::abs(left[37] - expected[probe]) < 3.e-6f && left == right;
            ++probe;
        }
    }
    check(valid && probe == expected.size(), "narrowing an open detector band follows its independent shape ramps");
}


void switchingToVocalKeepsInterpolatorHistory() {
    constexpr int frames = 257;
    for (double rate : {44100., 768000.}) {
        for (auto quality : {d::Quality::Times2, d::Quality::Times4}) {
            d::Options options;
            options.settings.quality = quality;
            options.settings.mode = d::Mode::Allround;
            options.settings.thresholdDb = -42;
            options.settings.stereoLink = .42f;
            d::Processor longBlocks, shortBlocks;
            bool valid = longBlocks.prepare({rate, frames, 2}, options) == d::Status::Ok &&
                         shortBlocks.prepare({rate, frames, 2}, options) == d::Status::Ok;
            for (int block = 0; valid && block < 64; ++block) {
                options.settings.mode = block % 8 < 5 ? d::Mode::Allround : d::Mode::SingleVocal;
                std::array<float,frames> left{}, right{};
                for (int i = 0; i < frames; ++i) {
                    const auto j = static_cast<std::size_t>(i);
                    const double t = static_cast<double>(block * frames + i) / rate;
                    left[j] = static_cast<float>(.65 * std::sin(t * 51841) + .2 * std::cos(t * 20173));
                    right[j] = static_cast<float>(.49 * std::sin(t * 39107) + .15 * std::cos(t * 8329));
                }
                auto expectedL = left, expectedR = right;
                float* planes[]{left.data(), right.data()};
                audio = true;
                valid = longBlocks.process(planes, nullptr, 0, frames, options) == d::Status::Ok;
                for (int i = 0; i < frames; i += 3) {
                    float* tail[]{expectedL.data() + i, expectedR.data() + i};
                    valid = valid && shortBlocks.process(tail, nullptr, 0, std::min(frames-i, 3), options) == d::Status::Ok;
                }
                audio = false;
                valid = valid && left == expectedL && right == expectedR;
            }
            check(valid, "switching the detector preserves raw-key interpolation across callback sizes");
        }
    }
}

void splitPreservesAudioAlreadyInCompensationDelay() {
    constexpr int frames = 127;
    constexpr int total = frames * 120;
    d::Options options;
    options.settings.band = d::Band::Split;
    options.settings.quality = d::Quality::BaseRate;
    options.settings.rangeDb = 0;
    options.lookaheadEnabled = false;
    d::Processor processor;
    bool valid = processor.prepare({48000, frames, 2}, options) == d::Status::Ok;
    const int splitSamples = processor.latencyFor(options);
    options.lookaheadEnabled = true;
    const int lookaheadSamples = processor.latencyFor(options) - splitSamples;
    std::array<float, total> originalLeft{}, originalRight{};
    for (int i = 0; i < total; ++i) {
        const auto n = static_cast<std::size_t>(i);
        originalLeft[n] = static_cast<float>(.31 * std::sin(.47 * i) + .17 * std::cos(.072 * i));
        originalRight[n] = static_cast<float>(.37 * std::cos(.63 * i) - .13 * std::sin(.122 * i));
    }
    // Include reversals before either delay has drained, across irregular splits.
    auto enabled = [](int at) { return at >= 3560 && (at < 3801 || (at >= 3919 && at < 8000)); };
    for (int start = 0; start < total;) {
        options.lookaheadEnabled = enabled(start);
        int count = 1;
        while (count < frames && start + count < total && enabled(start + count) == options.lookaheadEnabled) ++count;
        std::array<float, frames> left{}, right{};
        std::copy_n(originalLeft.data() + start, count, left.data());
        std::copy_n(originalRight.data() + start, count, right.data());
        float* planes[]{left.data(), right.data()};
        audio = true;
        valid = valid && processor.process(planes, nullptr, 0, count, options) == d::Status::Ok;
        audio = false;
        for (int i = 0; i < count; ++i) {
            const int splitInputTime = start + i - splitSamples;
            const int sourceTime = splitInputTime - (enabled(splitInputTime) ? lookaheadSamples : 0);
            const auto n = static_cast<std::size_t>(i);
            valid = valid && std::abs(left[n] - (sourceTime < 0 ? 0.f : originalLeft[static_cast<std::size_t>(sourceTime)])) < 1.e-6f
                          && std::abs(right[n] - (sourceTime < 0 ? 0.f : originalRight[static_cast<std::size_t>(sourceTime)])) < 1.e-6f;
        }
        start += count;
    }
    check(valid, "split compensation preserves samples already delayed before a lookahead switch");
}

void linkRoutingTravelsWithTheDelayedKey() {
    constexpr int frames = 127, total = 50 * frames;
    constexpr int delay = 480;  // 15 ms maximum less 5 ms detector advance at 48 kHz.
    d::Options options;
    options.settings.stereoLink = .75f;
    options.settings.monitor = d::Monitor::Sidechain;
    options.settings.lookaheadMs = 5;
    options.lookaheadEnabled = false;
    d::Processor direct, delayed;
    bool valid = direct.prepare({48000, frames, 2}, options) == d::Status::Ok;
    options.lookaheadEnabled = true;
    valid = valid && delayed.prepare({48000, frames, 2}, options) == d::Status::Ok;
    std::array<std::array<float, total>, 2> reference{};
    for (int start = 0; start < total; start += frames) {
        options.settings.linkMode = start >= frames * 13 && start < frames * 20 ? d::LinkMode::Side : d::LinkMode::Mid;
        std::array<std::array<float, frames>, 2> first{}, second{};
        for (int i = 0; i < frames; ++i) {
            first[0][static_cast<std::size_t>(i)] = static_cast<float>(.3 * std::cos(.7 * (start + i)));
            first[1][static_cast<std::size_t>(i)] = static_cast<float>(.4 * std::sin(.9 * (start + i)));
        }
        second = first;
        float* p[]{first[0].data(),first[1].data()};
        float* q[]{second[0].data(),second[1].data()};
        options.lookaheadEnabled = false;
        valid = valid && direct.process(p, nullptr, 0, frames, options) == d::Status::Ok;
        options.lookaheadEnabled = true;
        valid = valid && delayed.process(q, nullptr, 0, frames, options) == d::Status::Ok;
        for (std::size_t c = 0; c < 2; ++c) {
            std::copy_n(p[c], frames, reference[c].begin() + start);
            for (int i = 0; i < frames; ++i) {
                const int at = start + i - delay;
                const float expected = at < 0 ? 0.f : reference[c][static_cast<std::size_t>(at)];
                valid = valid && std::abs(q[c][i] - expected) <= 1e-6f;
            }
        }
    }
    check(valid, "stereo-link automation travels with the sidechain through lookahead");
}

void returningFromKeyAuditionRefillsProgrammeDelay() {
    constexpr int frames = 127;
    constexpr int selectKey = frames * 80;
    constexpr int selectProgramme = frames * 110;
    d::Options options;
    options.lookaheadEnabled = true;
    options.settings.rangeDb = 0;
    options.settings.keySource = d::KeySource::External;
    d::Processor processor;
    bool valid = processor.prepare({48000, frames, 2}, options) == d::Status::Ok;
    const int latency = processor.latencySamples();
    for (int start = 0; start < selectProgramme + 13 * frames; start += frames) {
        options.settings.monitor = start >= selectKey && start < selectProgramme
            ? d::Monitor::Sidechain : d::Monitor::Normal;
        std::array<float, frames> left{}, right{};
        left.fill(.25f);
        right.fill(-.375f);
        float* planes[]{left.data(), right.data()};
        audio = true;
        valid = valid && processor.process(planes, nullptr, 0, frames, options) == d::Status::Ok;
        audio = false;
        for (int i = 0; i < frames; ++i) {
            const int sinceReturn = start + i - selectProgramme;
            if (sinceReturn < 0) continue;
            const float weight = sinceReturn < latency ? 0.f : std::min(1.f, static_cast<float>(sinceReturn) / 960.f);
            const auto n = static_cast<std::size_t>(i);
            valid = valid && std::abs(left[n] - .25f * weight) < 1.e-6f
                          && std::abs(right[n] + .375f * weight) < 1.e-6f;
        }
    }
    check(valid, "returning from sustained key audition refills the programme lookahead");
}

void splitAuditionReturnRefillsItsOwnDelay() {
    constexpr int frames = 127, selectKey = 26 * frames, resume = 63 * frames;
    for (const int rate : {44100, 48000}) {
        d::Options options;
        options.settings.band = d::Band::Split;
        options.settings.rangeDb = 0;
        options.settings.keySource = d::KeySource::External;
        options.lookaheadEnabled = true;
        d::Processor processor;
        bool valid = processor.prepare({static_cast<double>(rate), frames, 2}, options) == d::Status::Ok;
        auto splitOnly = options;
        splitOnly.lookaheadEnabled = false;
        const int refill = processor.latencyFor(splitOnly);
        const float fadeLength = .02f * static_cast<float>(rate);
        for (int start = 0; start < resume + 12 * frames; start += frames) {
            options.settings.monitor = start >= selectKey && start < resume ? d::Monitor::Sidechain : d::Monitor::Normal;
            std::array<float, frames> left{}, right{};
            left.fill(.25f);
            right.fill(-.375f);
            float* planes[]{left.data(), right.data()};
            audio = true;
            valid = valid && processor.process(planes, nullptr, 0, frames, options) == d::Status::Ok;
            audio = false;
            for (int i = 0; i < frames; ++i) {
                const int elapsed = start + i - resume;
                if (elapsed < 0) continue;
                const float weight = std::min(1.f, static_cast<float>(elapsed) / fadeLength);
                const float gain = elapsed < refill ? weight * (1.f - weight) : weight;
                const auto n = static_cast<std::size_t>(i);
                valid = valid && std::abs(left[n] - .25f * gain) < 1.e-6f
                              && std::abs(right[n] + .375f * gain) < 1.e-6f;
            }
        }
        check(valid, "Split refills independently when programme returns during startup");
    }
}

void overlappingAuditionSelectionsPreserveTheProgrammeFade() {
    constexpr int frames = 127;
    constexpr int first = frames * 3, second = first + frames * 2;
    d::Options options;
    options.settings.keySource = d::KeySource::External;
    options.settings.rangeDb = 0;
    d::Processor processor;
    bool valid = processor.prepare({48000, frames, 2}, options) == d::Status::Ok;
    for (int start = 0; start < 15 * frames; start += frames) {
        if (start == first) options.settings.monitor = d::Monitor::Sidechain;
        if (start == second) options.settings.monitor = d::Monitor::Removed;
        std::array<float, frames> left{}, right{};
        left.fill(.25f);
        right.fill(.375f);
        float* planes[]{left.data(), right.data()};
        audio = true;
        valid = valid && processor.process(planes, nullptr, 0, frames, options) == d::Status::Ok;
        audio = false;
        for (int i = 0; i < frames; ++i) {
            const auto n = static_cast<std::size_t>(i);
            const float remaining = 1.f - std::clamp(static_cast<float>(start + i - first) / 960.f, 0.f, 1.f);
            valid = valid && std::abs(left[n] - .25f * remaining) < 1.e-6f
                          && std::abs(right[n] - .375f * remaining) < 1.e-6f;
        }
    }
    check(valid, "switching audition sources does not restart the programme fade");
}

void auditionSwitchesRampInSignalTime() {
    constexpr int frames = 127;
    constexpr int fade = 960;
    for (const auto monitor : {d::Monitor::Removed, d::Monitor::Sidechain}) {
        d::Options options;
        options.settings.keySource = d::KeySource::External;
        options.lookaheadEnabled = false;
        d::Processor processor;
        bool valid = processor.prepare({48000, frames, 2}, options) == d::Status::Ok;
        constexpr int first = 2 * frames, second = first + 3 * frames;
        const float atSecond = 1.f - static_cast<float>(second - first) / fade;
        for (int start = 0; start < 13 * frames; start += frames) {
            options.settings.monitor = start >= first && start < second ? monitor : d::Monitor::Normal;
            std::array<float,frames> left{}, right{}, quiet{};
            left.fill(.25f);
            right.fill(-.375f);
            const float* key[]{quiet.data(), quiet.data()};
            float* planes[]{left.data(), right.data()};
            audio = true;
            valid = valid && processor.process(planes, key, 2, frames, options) == d::Status::Ok;
            audio = false;
            for (int i = 0; i < frames; ++i) {
                const int at = start + i;
                float wet = 1.f;
                if (at >= first && at < second) wet -= static_cast<float>(at - first) / fade;
                if (at >= second) wet = std::min(1.f, atSecond + (1.f - atSecond) * static_cast<float>(at - second) / fade);
                const auto n = static_cast<std::size_t>(i);
                valid = valid && std::abs(left[n] - .25f * wet) < 1e-6f
                              && std::abs(right[n] + .375f * wet) < 1e-6f;
            }
        }
        check(valid, "audition ramps in signal time and can reverse from its current level");
    }
}

void productRatesAndTaps() {
    for (double rate : {44100., 48000., 88200., 96000., 176400., 192000., 352800., 384000., 705600., 768000.}) {
        d::Options options;
        options.settings.mode = d::Mode::SingleVocal;
        options.settings.highPassHz = 7000;
        options.settings.lowPassHz = 14000;
        constexpr int frames = 127;
        d::Processor metered, hidden;
        check(metered.prepare({rate, frames, 2}, options) == d::Status::Ok
              && hidden.prepare({rate, frames, 2}, options) == d::Status::Ok, "product prepares all quality banks");
        for (const auto band : {d::Band::Wide, d::Band::Split})
            for (const auto quality : {d::Quality::BaseRate, d::Quality::Times2, d::Quality::Times4}) {
                options.settings.band = band;
                options.settings.quality = quality;
                options.lookaheadEnabled = true;
                options.settings.lookaheadMs = 7.25f;
                options.settings.stereoLink = .75f;
                options.settings.linkMode = d::LinkMode::Side;
                options.settings.keySource = d::KeySource::External;
                std::array<float,frames> left{}, right{}, keyLeft{}, keyRight{}, keyTrace{}, gainTrace{};
                const float* key[]{keyLeft.data(),keyRight.data()};
                bool same = true;
                const int totalFrames = metered.latencyFor(options) + 2 * frames;
                for (int start = 0; start < totalFrames; start += frames) {
                    for (std::size_t i = 0; i < left.size(); ++i) {
                        const double n = static_cast<double>(start) + static_cast<double>(i);
                        left[i] = static_cast<float>(.37 * std::sin(n * .49));
                        right[i] = static_cast<float>(.2 * std::cos(n * .59));
                        keyLeft[i] = static_cast<float>(.65 * std::sin(n * .7));
                        keyRight[i] = -keyLeft[i];
                    }
                    auto expectedLeft = left, expectedRight = right;
                    float* actual[]{left.data(),right.data()};
                    float* expected[]{expectedLeft.data(),expectedRight.data()};
                    audio = true;
                    const auto a=metered.process(actual,key,2,frames,options,{keyTrace.data(),gainTrace.data()});
                    const auto b=hidden.process(expected,key,2,frames,options);
                    audio = false;
                    same = same && a == d::Status::Ok && b == d::Status::Ok && left == expectedLeft && right == expectedRight
                        && std::all_of(keyTrace.begin(), keyTrace.end(), [](float x){return std::isfinite(x) && x>=0;})
                        && std::all_of(gainTrace.begin(), gainTrace.end(), [](float x){return std::isfinite(x) && x>=0;});
                }
                check(same && metered.latencySamples() == metered.latencyFor(options), "all rates and modes preserve sound with optional detector taps");
            }
    }
}
} // namespace
int main() {
    stereoClassifierPreservesEverySectionBoundary();
    splitAuditionReturnRefillsItsOwnDelay();
    splitPreservesAudioAlreadyInCompensationDelay();
    auditionSwitchesRampInSignalTime();
    linkRoutingTravelsWithTheDelayedKey();
    returningFromKeyAuditionRefillsProgrammeDelay();
    overlappingAuditionSelectionsPreserveTheProgrammeFade();
    switchingToVocalKeepsInterpolatorHistory();
    productRatesAndTaps();
    movingKeyCuts();
    narrowKeyAutomation();
    monoExternalKey();
    nonfiniteRecovery<float>();nonfiniteRecovery<double>();highRates();
    mappings();
    scalarAdmission();
    endpoints();
    pairedSectionsPreserveIndividualStates();
    queue();
    splitsAndPrecision();
    aliasesAndRoutes();
    refusalAndLifecycle();
    selectiveAndFilters();
    check(allocations == 0 && frees == 0, "processing has no allocation or deallocation");
    std::printf(
        "DS component: %d checks, %d failures; %llu compared samples; callback allocations %zu frees %zu\n",
        checks, failures, static_cast<unsigned long long>(samples), allocations, frees);
    return failures ? 1 : 0;
}
