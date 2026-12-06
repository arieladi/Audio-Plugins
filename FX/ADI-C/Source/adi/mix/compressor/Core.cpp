// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/mix/filters/ProcessingRate.hpp"
#include "Core.hpp"
#include "ControlMapping.hpp"
#include "adi/mix/filters/FiniteInput.hpp"
#include "adi/mix/filters/FlushDenormals.hpp"
#include "detail/HoldPeak.hpp"
#include "detail/EnvelopeCurve.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <limits>
#include <new>
#include <type_traits>

namespace adi::mix::compressor {
namespace {
constexpr std::size_t tableSize = 8193;
constexpr double gridIntervals = 8191.0;
constexpr float epsilon = std::numeric_limits<float>::epsilon();
std::atomic<std::uint64_t> nextEpoch{1};

bool unit(float x) noexcept { return std::isfinite(x) && x >= 0.0f && x <= 1.0f; }

double coefficient(double samples) noexcept {
    return samples <= static_cast<double>(epsilon)
               ? 1.0
               : 1.0 - std::exp(static_cast<double>(-2.3025851249694824f) /
                                static_cast<double>(static_cast<float>(samples)));
}

struct CoefficientCache {
    struct Entry {
        float samples = -1;
        double value = 1;
    };
    std::array<Entry, 4> entries{};
    std::size_t cursor = 0;
    double get(double next) noexcept {
        const float rounded = static_cast<float>(next);
        for (const auto &entry : entries)
            if (entry.samples == rounded)
                return entry.value;
        const double value = coefficient(next);
        entries[cursor] = {rounded, value};
        cursor = (cursor + 1) & 3U;
        return value;
    }
};

float logAmplitude(float x) noexcept {
    const auto bits = std::bit_cast<std::uint32_t>(std::max(x, std::numeric_limits<float>::min()));
    float exponent = static_cast<float>(static_cast<int>(bits >> 23U) - 126);
    const float mantissa = std::bit_cast<float>((bits & 0x807fffffU) | 0x3f000000U);
    float r = mantissa - 1.0f;
    if (mantissa < 0.7071067690849304f) {
        exponent -= 1.0f;
        r += mantissa;
    }
    float y = 0.07037683576345444f;
    for (const float c :
         {-0.11514610052108765f, 0.11676998436450958f, -0.12420140951871872f, 0.14249323308467865f,
          -0.16668057441711426f, 0.2000071406364441f, -0.24999994039535522f, 0.3333333134651184f})
        y = y * r + c;
    y = ((y * r) * r) * r;
    y += exponent * -0.00021219444170128554f;
    y -= (r * r) * 0.5f;
    y += r;
    return y + exponent * 0.693359375f;
}

float amplitudeFromLog(float x) noexcept {
    x = std::clamp(x, -88.37625885009766f, 88.37625885009766f);
    const int n = static_cast<int>(std::floor(x * 1.4426950216293335f + 0.5f));
    const float nf = static_cast<float>(n);
    float r = x - nf * 0.693359375f;
    r -= nf * -0.00021219444170128554f;
    float y = 0.00019875691214110702f;
    for (const float c :
         {0.001398199936375022f, 0.008333452045917511f, 0.04166579619050026f, 0.1666666567325592f, 0.5f})
        y = y * r + c;
    y = y * (r * r) + r;
    y += 1.0f;
    return y * std::bit_cast<float>(static_cast<std::uint32_t>(n + 127) << 23U);
}

template <std::size_t N>
float piece(float v, const std::array<float, N> &x, const std::array<float, N> &y) noexcept {
    for (std::size_t i = 1; i < N; ++i)
        if (v <= x[i])
            return ((v - x[i - 1]) / (x[i] - x[i - 1])) * (y[i] - y[i - 1]) + y[i - 1];
    return 1.0f;
}

bool sameRouting(const Settings &a, const Settings &b) noexcept {
    return a.keySource == b.keySource && a.stereoLink == b.stereoLink && a.linkMode == b.linkMode &&
           a.holdMs == b.holdMs;
}

bool holdSupported(const Settings &s, std::int32_t channels) noexcept {
    return s.holdMs <= epsilon || (channels == 2 && s.keySource == KeySource::Internal &&
                                   s.stereoLink == 1.0f && !s.autoRelease && !s.autoGain);
}

struct Span {
    std::uintptr_t begin = 0, end = 0;
};
template <class T> bool span(const T *p, std::int32_t frames, Span &s) noexcept {
    if (p == nullptr)
        return false;
    s.begin = reinterpret_cast<std::uintptr_t>(p);
    const auto bytes = static_cast<std::uintptr_t>(frames) * sizeof(T);
    if (bytes > std::numeric_limits<std::uintptr_t>::max() - s.begin)
        return false;
    s.end = s.begin + bytes;
    return true;
}
bool overlaps(const Span &a, const Span &b) noexcept { return a.begin < b.end && b.begin < a.end; }
} // namespace

bool validSettings(const Settings &s) noexcept {
    return std::isfinite(s.thresholdDb) && s.thresholdDb >= -60.0f && s.thresholdDb <= 0.0f &&
           std::isfinite(s.ratio) && s.ratio >= 1.0f && s.ratio <= 100.0f && std::isfinite(s.kneeDb) &&
           s.kneeDb >= 0.0f && s.kneeDb <= 72.0f && std::isfinite(s.rangeDb) && s.rangeDb >= 0.0f &&
           s.rangeDb <= 60.0f && s.reductionMix >= 0.0f && s.reductionMix <= 2.0f &&
           unit(s.attack) && unit(s.release) && std::isfinite(s.holdMs) &&
           s.holdMs >= 0.0f && s.holdMs <= 500.0f && std::isfinite(s.stereoLink) && s.stereoLink >= 0.0f &&
           s.stereoLink <= 2.0f && std::isfinite(s.detectorMakeup) && s.detectorMakeup >= 0.f &&
           (s.keySource == KeySource::Internal || s.keySource == KeySource::External) &&
           (s.linkMode == LinkMode::Mid || s.linkMode == LinkMode::Side ||
            s.linkMode == LinkMode::MidToSide || s.linkMode == LinkMode::SideToMid);
}

std::optional<ManualTimes> manualTimes(float attack, float release) noexcept {
    if (!unit(attack) || !unit(release))
        return std::nullopt;
    const double an = attack;
    const double a = static_cast<float>(an * an * an);
    const double r =
        static_cast<float>(std::tan(static_cast<double>(release * release) * 1.2) * 0.38877956936820496);
    const double seconds = 0.0001 + 0.2499 * a;
    const double coupling =
        (0.9 * std::sqrt((std::clamp(seconds, 0.0002, 0.25) - 0.0002) / (0.25 - 0.0002))) * 0.09;
    return ManualTimes{seconds, std::max(0.0025, 0.025 + 1.975 * r - coupling)};
}

std::optional<float> ratioFromNormalized(float n) noexcept {
    if (!unit(n))
        return std::nullopt;
    constexpr std::array<float, 11> x1{0, .1f, .2f, .3f, .4f, .5f, .6f, .7f, .8f, .9f, 1};
    constexpr std::array<float, 11> y1{0,
                                       static_cast<float>(0.1 / 99.0),
                                       static_cast<float>(0.25 / 99.0),
                                       static_cast<float>(0.5 / 99.0),
                                       static_cast<float>(1.0 / 99.0),
                                       static_cast<float>(1.75 / 99.0),
                                       static_cast<float>(3.0 / 99.0),
                                       static_cast<float>(5.0 / 99.0),
                                       static_cast<float>(7.0 / 99.0),
                                       static_cast<float>(9.0 / 99.0),
                                       1};
    constexpr std::array<float, 7> x2{0, .1f, .25f, .5f, .7f, .9f, 1};
    constexpr std::array<float, 7> y2{0, .002f, .05f, .16f, .36f, .91f, 1};
    float v = n <= 0.0f ? 0.0f : piece(n, x1, y1);
    constexpr float pivot = static_cast<float>(1.0 / 11.0);
    if (v > pivot) {
        float q = (v - pivot) * 1.100000023841858f;
        q = q > 0.0f ? piece(q, x2, y2) : 0.0f;
        v = q * (1.0f - pivot) + pivot;
    }
    return v * 99.0f + 1.0f;
}

std::optional<float> holdMsFromNormalized(float n) noexcept {
    if (!unit(n))
        return std::nullopt;
    constexpr std::array<float, 7> x{0, .2f, .3f, .5f, .6f, .8f, 1};
    constexpr std::array<float, 7> y{0, .01f, .02f, .08f, .16f, .4f, 1};
    return (n <= 0.0f ? 0.0f : piece(n, x, y)) * 500.0f;
}

namespace {
struct MakeupRamp {
    float target = 1.0f;
    float start = 1.0f;
    float step = 0.0f;
    std::int32_t length = 0;
    std::int32_t elapsed = 0;

    [[nodiscard]] std::int32_t remaining() const noexcept { return length - elapsed; }

    void snap(float value) noexcept {
        target = value;
        elapsed = length = 0;
    }

    void retarget(float value, float sampleRate, float fullRange = 1000.f) noexcept {
        if (std::abs(value - target) <= epsilon)
            return;
        // Rebase an interrupted edit at its current linear gain. The 20ÃƒÆ’Ã‚Â¢ÃƒÂ¢Ã¢â‚¬Å¡Ã‚Â¬ÃƒÂ¢Ã¢â€šÂ¬Ã…â€œ150 ms
        // transition is shorter for larger changes in make-up.
        if (remaining() == 0) {
            start = target;
        } else {
            const float advanced = static_cast<float>(elapsed) * step;
            start += advanced;
        }
        const float change = value - start;
        const float scale = std::max(0.3f - std::abs(change) / fullRange, 0.0f);
        const float durationMs = (130.0f * scale) * (scale * (100.0f / 9.0f)) + 20.0f;
        length = static_cast<std::int32_t>((durationMs * sampleRate) * .001f);
        elapsed = 0;
        step = change / static_cast<float>(length);
        target = value;
    }

    void anchor() noexcept {
        tileFrame = elapsed;
        tileValue = start + static_cast<float>(elapsed) * step;
    }
    float nextFromTile() noexcept {
        if (remaining() == 0) return target;
        return static_cast<float>(tileValue + static_cast<double>(elapsed++ - tileFrame) * step);
    }
    std::int32_t tileFrame = 0;
    float tileValue = 0.f;

    float next() noexcept {
        // Use one absolute ramp position so slicing host blocks does not
        // accumulate rounding error or alter when the destination is reached.
        const double offset = static_cast<double>(elapsed++) * static_cast<double>(step);
        return static_cast<float>(static_cast<double>(start) + offset);
    }
};
// These curves depend only on the transfer law. Construct them once during
// preparation and share them across channels, instances and oversampling banks.
struct EnvelopeTables {
    std::array<double, tableSize> attackTable{}, kneeTable{}, releaseTable{};
    double kneeAt100 = 0, kneeSlope = 0;

    EnvelopeTables() noexcept {
        const detail::EnvelopeCurve kneeCurve(.093f, .287f, .52f, .822f), releaseCurve(0, .372f, .492f, .304f);
        const auto kneeValue = [&kneeCurve](double x) {
            const double d = std::max(0.0, x + 11.0);
            return (kneeCurve.value(d * (1.0 / 48.0)) * d) * static_cast<double>(.83f);
        };
        double a = -25.0, k = -20.0, r = 0;
        for (std::size_t i = 0; i < tableSize - 2; ++i) {
            attackTable[i] = std::exp(a);
            kneeTable[i] = kneeValue(k);
            releaseTable[i] = releaseCurve.value(r);
            a += 25.0 / gridIntervals;
            k += 120.0 / gridIntervals;
            r += 4.0 / gridIntervals;
        }
        attackTable[8191] = attackTable[8192] = 1;
        kneeTable[8191] = kneeTable[8192] = kneeValue(100);
        releaseTable[8191] = releaseTable[8192] = releaseCurve.value(4);
        kneeAt100 = kneeLookup(100);
        kneeSlope = kneeAt100 - kneeLookup(99);
    }

    static double lookup(const std::array<double, tableSize> &table, double p) noexcept {
        const auto j = static_cast<std::uint32_t>(p) & 8191U;
        return (table[j + 1] - table[j]) * (p - static_cast<double>(j)) + table[j];
    }
    double kneeLookup(double x) const noexcept {
        return lookup(kneeTable, x * (1.0 / (120.0 / gridIntervals)) - (-20.0 * gridIntervals / 120.0));
    }
};

const EnvelopeTables& sharedEnvelopeTables() noexcept {
    static const EnvelopeTables tables;
    return tables;
}

} // namespace

struct Core::Impl {
    PrepareSpec spec;
    Settings routing, controls;
    const EnvelopeTables& tables = sharedEnvelopeTables();
    std::array<double, 2> envelope{}, slow{};
    CoefficientCache coefficientCache;
    struct HeldLane {
        detail::HoldPeak peak;
        double envelope = 0.;
        float samples = -1.f, coefficient = 1.f;
        float lastOutputDb = 0.f, lastOutputGain = 1.f;
        void clear() noexcept {
            peak.reset();
            envelope = 0.;
            samples = -1.f;
            coefficient = 1.f;
            lastOutputDb = 0.f;
            lastOutputGain = 1.f;
        }
    };
    std::array<HeldLane, 2> heldLanes;
    std::unique_ptr<HoldStorage> localHold;
    HoldStorage *variableHold = nullptr;
    MakeupRamp holdRamp, linkRamp, retainedKeyRamp;
    std::uint64_t holdGeneration = 0;
    std::uint32_t variableWindow = 0, retainedWindow = 0, bankHoldCapacity = 0;
    std::int64_t holdNextAnchor = 0;
    bool unlinkHold = false;
    float maximumVariableHold = 0.f;
    float holdScale = 0, lastHoldLength = 0;
    bool holdActive = false;
    bool independentDetectorHistory = false;
    double attackSamples = 0, slowUp = 0, slowDown = 0, releaseDown = 0;
    double ratioScale = 0;
    MakeupRamp makeup, mixRamp;
    bool controlsInitialized = false;
    std::uint64_t epoch = 0, sequence = 0;
    std::int32_t blockFrames = 0, cursor = 0;

    explicit Impl(const PrepareSpec &p, const Settings &s) : spec(p), routing(s), controls(s) {
        // The processing-rate domain is float, even though the owner accepts a
        // double host rate. This also makes fractional-rate behavior explicit.
        spec.sampleRate = static_cast<double>(static_cast<float>(p.sampleRate));
        holdActive = s.holdMs > epsilon;
        if (holdActive) {
            const float sampleProduct = static_cast<float>(spec.sampleRate) * s.holdMs;
            const auto window = static_cast<std::uint32_t>(static_cast<double>(sampleProduct) * .001);
            heldLanes[0].peak.prepare(window);
            holdScale = s.holdMs * .0001f;
        }
        update(s);
        clear();
    }

    void clear() noexcept {
        envelope = {};
        slow = {};
        independentDetectorHistory = false;
        coefficientCache = {};
        makeup.snap(makeup.target);
        mixRamp.snap(controls.reductionMix);
        for (auto &lane : heldLanes) lane.clear();
        linkRamp.snap(routing.stereoLink);
        retainedKeyRamp.snap(1.f - std::max(0.f, routing.stereoLink - 1.f));
        holdRamp.snap(routing.holdMs);
        setHoldLength(routing.holdMs);
        retainedWindow = variableWindow;
        holdActive = routing.holdMs > epsilon;
        unlinkHold = false;
        blockFrames = cursor = 0;
        sequence = 0;
        epoch = nextEpoch.fetch_add(1, std::memory_order_relaxed);
        if (epoch == 0)
            epoch = nextEpoch.fetch_add(1, std::memory_order_relaxed);
        holdGeneration = epoch;
    }
    double spline(double x) const noexcept {
        if (x <= -20)
            return 0;
        if (x >= 100)
            return (x - 100) * tables.kneeSlope + tables.kneeAt100;
        return tables.kneeLookup(x);
    }
    double knee(double x, float width) const noexcept {
        if (width < epsilon)
            return x;
        if (std::abs(width - 24.0f) <= epsilon)
            return spline(x);
        const float half = width * .5f, xf = static_cast<float>(x);
        double quadratic = xf;
        if (xf >= -half && xf <= half) {
            const float t = (half + xf) / width;
            quadratic = (t * t) * half;
        }
        float f = width * .013888888992369175f;
        if (f < .3333333432674408f) {
            f *= 3;
            const double z = spline(x / static_cast<double>(f)) * static_cast<double>(f);
            return (z - quadratic) * static_cast<float>(static_cast<double>(f) * f) + quadratic;
        }
        const double z = spline(x);
        f = (f - .3333333432674408f) * 1.5f;
        return static_cast<double>(f) * (quadratic - z) + z;
    }
    void update(const Settings &s) noexcept {
        if (!controlsInitialized || sequence == 0)
            mixRamp.snap(s.reductionMix);
        else if (s.reductionMix != controls.reductionMix)
            mixRamp.retarget(s.reductionMix, static_cast<float>(spec.sampleRate), 2.f);
        if (!controlsInitialized || s.attack != controls.attack || s.release != controls.release) {
            const auto times = manualTimes(s.attack, s.release).value();
            attackSamples = times.attackSeconds * spec.sampleRate;
            const double releaseSamples = times.releaseSeconds * spec.sampleRate;
            slowUp = coefficient(100.0 * attackSamples + 2.0 * spec.sampleRate);
            slowDown = coefficient(releaseSamples + .2 * spec.sampleRate);
            releaseDown = coefficient(releaseSamples);
        }
        if (!controlsInitialized || s.ratio != controls.ratio)
            ratioScale = 1.0 - 1.0 / static_cast<double>(s.ratio);
        const bool makeupChanged = !controlsInitialized || s.autoGain != controls.autoGain ||
                                   s.thresholdDb != controls.thresholdDb || s.ratio != controls.ratio ||
                                   s.kneeDb != controls.kneeDb || s.rangeDb != controls.rangeDb ||
                                   s.attack != controls.attack;
        if (s.detectorMakeup > 0.f) {
            if (!controlsInitialized || controls.detectorMakeup == 0.f || s.autoGain != controls.autoGain ||
                s.detectorMakeupSource != controls.detectorMakeupSource)
                makeup.snap(s.detectorMakeup);
            else if (s.detectorMakeup != controls.detectorMakeup)
                makeup.retarget(s.detectorMakeup, static_cast<float>(spec.sampleRate));
        } else if (!s.autoGain)
            makeup.snap(1.0f);
        else if (makeupChanged || controls.detectorMakeup > 0.f) {
            const float z = static_cast<float>(knee(static_cast<double>(0.0f - s.thresholdDb), s.kneeDb));
            const float reduction = std::clamp(
                static_cast<float>(static_cast<double>(z) * (1.0 - 1.0 / static_cast<double>(s.ratio))), 0.0f,
                s.rangeDb);
            const float exponent = -1.0f - (s.attack * s.attack) * 5.0f;
            const float db =
                static_cast<float>(static_cast<double>(reduction) * std::exp(static_cast<double>(exponent)));
            const auto target = static_cast<float>(std::exp(static_cast<double>(db) * .1151292546497023));
            if (!controlsInitialized || !controls.autoGain || controls.detectorMakeup > 0.f)
                makeup.snap(target);
            else
                makeup.retarget(target, static_cast<float>(spec.sampleRate));
        }
        controls = s;
        controlsInitialized = true;
    }
    template <bool HoldEnabled> float gain(float detector, std::size_t channel, float amount) noexcept {
        const float db = std::max(-180.0f, logAmplitude(std::max(detector, 1e-10f)) * 8.68588924407959f);
        double shaped =
            knee(static_cast<double>(db) - static_cast<double>(controls.thresholdDb), controls.kneeDb);
        if (controls.ratio < 100.0f)
            shaped *= ratioScale;
        const double target = std::clamp(static_cast<float>(shaped), 0.0f, controls.rangeDb);
        double down = slowDown, release = releaseDown;
        auto &y = envelope[channel];
        auto &u = slow[channel];
        if (controls.autoRelease) {
            const double v = EnvelopeTables::lookup(tables.releaseTable, (y * (1.0 / 48.0)) * (1.0 / (4.0 / gridIntervals)));
            const double duration = ((v * .4) + .05) * ((static_cast<double>(controls.release) * 1.5) + .25);
            const double samples = duration * spec.sampleRate;
            down = coefficientCache.get(samples + .2 * spec.sampleRate);
            release = coefficientCache.get(samples);
        }
        u += (target > u ? slowUp : down) * (target - u);
        const double m = std::max(u, target);
        double c = release;
        if (m > y) {
            const double e =
                EnvelopeTables::lookup(tables.attackTable, std::max(-25.0, y - m) * (gridIntervals / 25.0) + gridIntervals);
            c = coefficientCache.get(attackSamples + (.05 * spec.sampleRate - .2 * attackSamples) * e);
        }
        y += c * (m - y);
        if constexpr (HoldEnabled)
            return holdGain(y, channel, amount);
        return envelopeGain(y, amount);
    }
    float holdGain(double rawReduction, std::size_t channel, float amount) noexcept {
        auto &lane = heldLanes[channel];
        // A Mix edit affects new reductions. The window retains the gains applied to older samples.
        const float applied = amount == 1.f ? static_cast<float>(rawReduction) : static_cast<float>(rawReduction * amount);
        const float held = variableHold
            ? variableHold->pushReduction<HoldStorage::Prehistory::Zero>(channel, applied, retainedWindow, variableWindow)
            : lane.peak.push(applied);
        const double difference = static_cast<double>(held) - lane.envelope;
        if (difference < 0.) {
            const float samples = (held * holdScale) * static_cast<float>(spec.sampleRate);
            if (samples != lane.samples) {
                const float exponent = samples > 0.f ? -2.3025851249694824f / samples : -88.0f;
                lane.coefficient = 1.f - amplitudeFromLog(exponent);
                lane.samples = samples;
            }
            lane.envelope += static_cast<double>(lane.coefficient) * difference;
        } else {
            lane.envelope += difference;
        }
        const float outputDb = static_cast<float>(lane.envelope);
        if (outputDb != lane.lastOutputDb) {
            lane.lastOutputDb = outputDb;
            lane.lastOutputGain = envelopeGain(outputDb, 1.f);
        }
        return lane.lastOutputGain;
    }
    bool admitsHold(const Settings &s) const noexcept {
        return maximumVariableHold > 0.f ? s.holdMs <= maximumVariableHold : holdSupported(s, spec.mainChannels);
    }
    void setHoldLength(float ms, bool isMoving = false) noexcept {
        lastHoldLength = ms;
        variableWindow = isMoving ? static_cast<std::uint32_t>(static_cast<float>(spec.sampleRate * .001) * ms)
                                  : static_cast<std::uint32_t>(static_cast<double>(static_cast<float>(spec.sampleRate) * ms) * .001);
        holdScale = ms * .0001f;
    }
    void changeHold(float ms) noexcept {
        if (!variableHold || !sequence) holdRamp.snap(ms);
        else holdRamp.retarget(ms, static_cast<float>(spec.sampleRate), 500.f);
        const bool enable = ms > epsilon || holdRamp.remaining() > 0;
        // A closed window parks its stream. Reopening can revisit the reductions
        // still in that stream. A transport reset or a bank change invalidates it.
        if (!holdRamp.remaining()) {
            setHoldLength(ms);
            if (!sequence) retainedWindow = variableWindow;
        }
        if (!variableHold)
            for (auto &lane : heldLanes) lane.peak.setWindow(variableWindow);
        holdActive = enable;
    }
    static float envelopeGain(double reduction, float amount) noexcept {
        const float db = amount == 1.f ? static_cast<float>(reduction) : static_cast<float>(reduction * amount);
        return amplitudeFromLog(-db * .115129254758358f);
    }

    struct TappedDetector : Detector { StereoTap uncompensated; };
    struct IndependentDetector : Detector {};
    struct FilteredKeyDetector : Detector {};
    template<class D> struct ShapedGain {
        D detector;
        GainShaper shaper;
    };
    template<class Gain> static constexpr bool independentDetector = std::is_same_v<Gain, IndependentDetector>
        || std::is_same_v<Gain, ShapedGain<IndependentDetector>>;
    template<class Gain> static constexpr bool filteredKeyDetector = std::is_same_v<Gain, FilteredKeyDetector>
        || std::is_same_v<Gain, ShapedGain<FilteredKeyDetector>>;
    template<class D> static D& detectorFor(D& detector) noexcept { return detector; }
    template<class D> static D& detectorFor(ShapedGain<D>& shaped) noexcept { return shaped.detector; }
    template <bool LinkMoving, bool Moving, bool HoldEnabled, class T, class Gain>
    void renderRange(std::int32_t first, std::int32_t end, T *const *main, const T *const *key,
                std::int32_t keyChannels, const Settings &s, Gain selectedGain) noexcept {
        const bool stereo = spec.mainChannels == 2;
        const auto complementaryMakeup = [&](float total, float link) noexcept {
            const float weight = 2.f - link;
            if (s.detectorMakeup > 1.f && total > 1.f)
                return 1.f / (1.f + (1.f / total - 1.f) * weight);
            return 1.f + (total - 1.f) * weight;
        };
        const bool routeMakeup = s.detectorMakeup > 0.f;
        const float fixedComplement = !Moving && (!LinkMoving || routeMakeup) && s.stereoLink > 1.f
                ? complementaryMakeup(makeup.target, s.stereoLink) : 1.f;
        float sampleMix = s.reductionMix;
        auto evaluate = [&](float detector, std::size_t channel) {
            if constexpr (std::is_same_v<Gain, std::nullptr_t> || std::is_same_v<Gain, ShapedGain<std::nullptr_t>>)
                return gain<HoldEnabled>(detector, channel, sampleMix);
            else {
                auto &custom = detectorFor(selectedGain);
                if constexpr (HoldEnabled)
                    return holdGain(custom.reduction(custom.state, detector, channel), channel,
                                    custom.nextMix ? custom.nextMix(custom.state, channel) : sampleMix);
                else {
                    if constexpr (Moving)
                        if (custom.useSharedMix && custom.reduction)
                            return envelopeGain(custom.reduction(custom.state, detector, channel), sampleMix);
                    return custom.gain(custom.state, detector, channel);
                }
            }
        };
        for (auto i = first; i < end; ++i) {
            if constexpr (Moving) sampleMix = mixRamp.remaining() ? mixRamp.next() : mixRamp.target;
            if constexpr (HoldEnabled) {
                if (holdRamp.remaining()) {
                    if (i == holdNextAnchor) {
                        holdRamp.anchor();
                        holdNextAnchor += 256;
                    }
                    setHoldLength(holdRamp.nextFromTile(), true);
                }
                else if (holdRamp.target != lastHoldLength) setHoldLength(holdRamp.target);
                // Only newly arriving samples grow the retained peak history. A rapid
                // length edit can also select an older sample at the read boundary.
                if (retainedWindow != variableWindow)
                    retainedWindow = std::min(retainedWindow + 1, variableWindow);
            }
            const float link = LinkMoving && linkRamp.remaining() ? linkRamp.next() : s.stereoLink;

            float focusAmount = std::max(0.f, link - 1.f);
            float retainedKey = 1.f - focusAmount;
            if constexpr (LinkMoving && independentDetector<Gain>) {
                if ((i - first) % 256 == 0) retainedKeyRamp.anchor();
                retainedKey = retainedKeyRamp.nextFromTile();
                focusAmount = 1.f - retainedKey;
            }
            const float left = filters::finiteInput(main[0][i]);
            const float right = stereo ? filters::finiteInput(main[1][i]) : left;
            float kl = left, kr = right;
            if (s.keySource == KeySource::External) {
                kl = keyChannels > 0 ? filters::finiteInput(key[0][i]) : 0;
                kr = keyChannels > 1 ? filters::finiteInput(key[1][i]) : kl;
            }
            float gl, gr;
            if constexpr (independentDetector<Gain>) {
                auto &custom = detectorFor(selectedGain);
                if (focusAmount > 0.f) {
                    const bool sideKey = s.linkMode == LinkMode::Side || s.linkMode == LinkMode::SideToMid;
                    const float side = (kr - kl) * .5f;
                    const float mid = kl + side;
                    const float focusedMid = sideKey ? mid * retainedKey : mid;
                    const float focusedSide = sideKey ? side : side * retainedKey;
                    kl = focusedMid - focusedSide;
                    kr = focusedMid + focusedSide;
                }
                if (custom.linkDomain == Detector::LinkDomain::RawGain) {
                    const auto gains = custom.stereoGain ? custom.stereoGain(custom.state, kl, kr)
                        : std::array{custom.gain(custom.state, kl, 0), custom.gain(custom.state, kr, 1)};
                    const auto [leftGain, rightGain] = gains;
                    const float shared = std::min(leftGain, rightGain);
                    const auto apply = [&](float gain, std::size_t lane) {
                        const float linked = link >= 1.f ? shared : gain + (shared - gain) * link;
                        const float mix = custom.nextMix ? custom.nextMix(custom.state, lane) : sampleMix;
                        if constexpr (!HoldEnabled)
                            if (mix == 1.f) return linked;
                        const float reduction = -std::max(-180.f, logAmplitude(std::max(linked, 1.e-10f)) * 8.68588924407959f);
                        if constexpr (HoldEnabled) return holdGain(reduction, lane, mix);
                        return envelopeGain(reduction, mix);
                    };
                    gl = apply(leftGain, 0);
                    // The linked gain is shared once both Mix ramps have
                    // settled. Separate Hold histories still advance per lane.
                    gr = (!HoldEnabled && !custom.nextMix && link >= 1.f) ? gl : apply(rightGain, 1);
                } else if (custom.linkDomain == Detector::LinkDomain::ReductionDb) {
                    const double dl = custom.reduction(custom.state, kl, 0);
                    const double dr = custom.reduction(custom.state, kr, 1);
                    const double shared = std::max(dl, dr);
                    const float amount = std::min(1.f, link);
                    const double linkedL = dl + (shared - dl) * amount;
                    const double linkedR = dr + (shared - dr) * amount;
                    const float mixL = custom.nextMix ? custom.nextMix(custom.state, 0) : sampleMix;
                    const float mixR = custom.nextMix ? custom.nextMix(custom.state, 1) : sampleMix;
                    if constexpr (HoldEnabled) {
                        gl = holdGain(linkedL, 0, mixL);
                        gr = holdGain(linkedR, 1, mixR);
                    } else {
                        gl = envelopeGain(linkedL, mixL);
                        gr = envelopeGain(linkedR, mixR);
                    }
                } else if constexpr (HoldEnabled) {
                    double dl, dr;
                    if (custom.stereoReduction) {
                        const auto reductions = custom.stereoReduction(custom.state, kl, kr);
                        dl = reductions[0];
                        dr = reductions[1];
                    } else {
                        dl = custom.reduction(custom.state, kl, 0);
                        dr = custom.reduction(custom.state, kr, 1);
                    }
                    if (link >= 1.f) {
                        dl = dr = std::max(dl, dr);
                    } else if (link > 0.f) {
                        const float l = envelopeGain(dl, 1.f), r = envelopeGain(dr, 1.f);
                        const float shared = std::min(l, r);
                        dl = logAmplitude(l + (shared - l) * link) * -8.68588924407959f;
                        dr = logAmplitude(r + (shared - r) * link) * -8.68588924407959f;
                    }
                    gl = holdGain(dl, 0, custom.nextMix ? custom.nextMix(custom.state, 0) : sampleMix);
                    gr = holdGain(dr, 1, custom.nextMix ? custom.nextMix(custom.state, 1) : sampleMix);
                } else {
                    if (custom.stereoGain) {
                        const auto gains = custom.stereoGain(custom.state, kl, kr);
                        gl = gains[0];
                        gr = gains[1];
                    } else {
                        gl = evaluate(kl, 0);
                        gr = evaluate(kr, 1);
                    }
                    const float shared = std::min(gl, gr);
                    if (link >= 1.f) {
                        gl = gr = shared;
                    } else {
                        gl += (shared - gl) * link;
                        gr += (shared - gr) * link;
                    }
                }
            } else {
                constexpr bool filteredKey = filteredKeyDetector<Gain>;
                if constexpr (filteredKey) {
                    auto &custom = detectorFor(selectedGain);
                    kl = custom.filterKey(custom.state, kl, 0);
                    kr = custom.filterKey(custom.state, kr, 1);
                }
                const float al = std::abs(kl), ar = std::abs(kr), maximum = std::max(al, ar);
                float dl = al + (maximum - al) * link;
                float dr = ar + (maximum - ar) * link;
                if (link > 1.0f) {
                    const bool side = s.linkMode == LinkMode::Side || s.linkMode == LinkMode::SideToMid;
                    const float joined = side ? kl - kr : kl + kr;
                    dl = maximum + (std::abs(joined * .5f) - maximum) * (link - 1.0f);
                    dr = dl;
                }
                // The second detector shadows the first when leaving a linked route.
                const bool useSingleDetector = link >= 1.f && !(LinkMoving && s.stereoLink < 1.f);
                const bool advanceRight = filteredKey || !useSingleDetector || independentDetectorHistory;
                const auto evaluateLanes = [&]() -> std::array<float, 2> {
                    if constexpr (!filteredKey &&
                                  !std::is_same_v<Gain, std::nullptr_t> && !std::is_same_v<Gain, ShapedGain<std::nullptr_t>>) {
                        auto &custom = detectorFor(selectedGain);
                        if constexpr (HoldEnabled) {
                            if (advanceRight && custom.stereoReduction) {
                                const auto reduction = custom.stereoReduction(custom.state, dl, dr);
                                const float mixL = custom.nextMix ? custom.nextMix(custom.state, 0) : sampleMix;
                                const float mixR = custom.nextMix ? custom.nextMix(custom.state, 1) : sampleMix;
                                return {holdGain(reduction[0], 0, mixL), holdGain(reduction[1], 1, mixR)};
                            }
                        } else if constexpr (!Moving) {
                            if (advanceRight && custom.stereoGain) return custom.stereoGain(custom.state, dl, dr);
                        }
                    }
                    const float firstGain = evaluate(dl, 0);
                    return {firstGain, advanceRight ? evaluate(dr, 1) : firstGain};
                };
                const auto gains = evaluateLanes();
                gl = gains[0];
                gr = useSingleDetector ? gl : gains[1];
            }
            if constexpr (requires { selectedGain.shaper; }) {
                auto &post = selectedGain.shaper;
                gl = post.gain(post.state, gl, 0);
                gr = post.gain(post.state, gr, 1);
            }
            // A unity gain is a copy even when detector arithmetic flushes
            // denormals. Preserve the neutral signal's original float bits.
            float outL = gl == 1.f ? left : left * gl;
            // At the centre of the link control a small dead band already
            // applies the left gain to both channels. Keep running both
            // detectors below full link so leaving the dead band is continuous.
            const float rightProgrammeGain = link >= .998f ? gl : gr;
            float outR = rightProgrammeGain == 1.f ? right : right * rightProgrammeGain;
            constexpr bool tapped = std::is_same_v<Gain, TappedDetector> ||
                                    std::is_same_v<Gain, ShapedGain<TappedDetector>>;
            const float multiplier = Moving && makeup.remaining() ? makeup.next() : makeup.target;
            if (link > 1.0f) {
                // At full Mid/Side isolation the complementary signal stays at unity.
                const float other = gl + (1.0f - gl) * (link - 1.0f);
                const bool side = s.linkMode == LinkMode::Side || s.linkMode == LinkMode::MidToSide;
                if constexpr (tapped) {
                    const float rawMid = ((left + right) * .5f) * (side ? other : gl);
                    const float rawSide = ((left - right) * .5f) * (side ? gl : other);
                    auto& tap = detectorFor(selectedGain).uncompensated;
                    tap[0][i] = rawMid + rawSide;
                    tap[1][i] = rawMid - rawSide;
                }
                float selected = gl;
                float complement = other;
                if (multiplier != 1.0f) {
                    selected *= multiplier;
                    if (routeMakeup && s.stereoLink <= 1.f)
                        complement *= multiplier;
                    else if constexpr (!Moving)
                        complement *= !LinkMoving || routeMakeup ? fixedComplement : complementaryMakeup(multiplier, link);
                    else
                        complement *= complementaryMakeup(multiplier, routeMakeup ? s.stereoLink : link);
                }
                const float mid = ((left + right) * .5f) * (side ? complement : selected);
                const float difference = ((left - right) * .5f) * (side ? selected : complement);
                outL = mid + difference;
                outR = mid - difference;
            } else {
                if constexpr (tapped) {
                    auto& tap = detectorFor(selectedGain).uncompensated;
                    tap[0][i] = outL;
                    tap[1][i] = outR;
                }
                if (multiplier != 1.0f && routeMakeup && s.stereoLink > 1.f) {
                    const float complement = Moving ? complementaryMakeup(multiplier, s.stereoLink) : fixedComplement;
                    const bool side = s.linkMode == LinkMode::Side || s.linkMode == LinkMode::MidToSide;
                    const float mid = (outL + outR) * .5f * (side ? complement : multiplier);
                    const float difference = (outL - outR) * .5f * (side ? multiplier : complement);
                    outL = mid + difference;
                    outR = mid - difference;
                } else if (multiplier != 1.0f) {
                    outL *= multiplier;
                    outR *= multiplier;
                }
            }
            main[0][i] = static_cast<T>(outL);
            if (stereo)
                main[1][i] = static_cast<T>(outR);
        }
    }

    template <bool Moving, bool HoldEnabled, class T, class Gain>
    void render(std::int32_t first, std::int32_t end, T *const *main, const T *const *key,
                std::int32_t keyChannels, const Settings &s, Gain selectedGain) noexcept {
        independentDetectorHistory |= s.stereoLink < 1.f;
        auto remaining = linkRamp.remaining();
        if constexpr (independentDetector<Gain>)
            remaining = std::max(remaining, retainedKeyRamp.remaining());
        else
            retainedKeyRamp.elapsed += std::min(end - first, retainedKeyRamp.remaining());
        const auto transition = std::min(end - first, remaining);
        if (transition > 0)
            renderRange<true, Moving, HoldEnabled>(first, first + transition, main, key, keyChannels, s, selectedGain);
        if (first + transition < end)
            renderRange<false, Moving, HoldEnabled>(first + transition, end, main, key, keyChannels, s, selectedGain);
    }

    template <class T, class Gain = std::nullptr_t>
    Status process(const BlockContext &context, std::int32_t offset, std::int32_t frames, T *const *main,
                   const T *const *key, std::int32_t keyChannels, const Settings &s,
                   Gain selectedGain = nullptr) noexcept {
        if (!validSettings(s))
            return Status::InvalidSettings;
        if (!sameRouting(s, routing) || !admitsHold(s))
            return Status::UnsupportedConfiguration;
        if (!context.valid() || context.epoch != epoch || context.sequence != sequence ||
            context.frames != blockFrames || offset != cursor || frames <= 0 || frames > blockFrames - cursor)
            return Status::InvalidBlock;
        if (keyChannels < 0 || keyChannels > 2)
            return Status::UnsupportedLayout;
        std::array<Span, 2> mainSpans{}, keySpans{};
        if (main == nullptr)
            return Status::InvalidBuffers;
        for (std::int32_t ch = 0; ch < spec.mainChannels; ++ch)
            if (!span(main[ch], blockFrames, mainSpans[static_cast<std::size_t>(ch)]))
                return Status::InvalidBuffers;
        if (spec.mainChannels == 2 && overlaps(mainSpans[0], mainSpans[1]))
            return Status::InvalidBuffers;
        if (keyChannels > 0 && key == nullptr)
            return Status::InvalidBuffers;
        for (std::int32_t ch = 0; ch < keyChannels; ++ch) {
            auto &k = keySpans[static_cast<std::size_t>(ch)];
            if (!span(key[ch], blockFrames, k))
                return Status::InvalidBuffers;
            for (std::int32_t m = 0; m < spec.mainChannels; ++m) {
                const auto &p = mainSpans[static_cast<std::size_t>(m)];
                if (overlaps(k, p) && k.begin != p.begin)
                    return Status::InvalidBuffers;
            }
        }
        [[maybe_unused]] filters::FlushDenormals flush;
        if (s != controls)
            update(s);
        if (holdActive && variableHold && !holdRamp.remaining() && holdRamp.target <= epsilon)
            holdActive = false;
        // Prepared Hold selection occurs once per segment. The zero-Hold sample
        // loop retains the old gain expression and performs no queue/capacitor work.
        const auto moving = std::min(frames, std::max(makeup.remaining(), mixRamp.remaining()));
        if (holdActive) {
            holdNextAnchor = offset;
            if (variableHold) {
                variableHold->activate(this, holdGeneration, bankHoldCapacity);
                if (unlinkHold) {
                    // Copy the shared history only if its other lane stopped advancing.
                    if constexpr (!independentDetector<Gain> && !filteredKeyDetector<Gain>) {
                        variableHold->unlink();
                        heldLanes[1].samples = heldLanes[0].samples;
                        heldLanes[1].envelope = heldLanes[0].envelope;
                        heldLanes[1].coefficient = heldLanes[0].coefficient;
                        heldLanes[1].lastOutputDb = heldLanes[0].lastOutputDb;
                        heldLanes[1].lastOutputGain = heldLanes[0].lastOutputGain;
                    }
                    unlinkHold = false;
                }
            }
            if (moving > 0)
                render<true, true>(offset, offset + moving, main, key, keyChannels, s, selectedGain);
            if (moving < frames)
                render<false, true>(offset + moving, offset + frames, main, key, keyChannels, s, selectedGain);
        } else {
            if (moving > 0)
                render<true, false>(offset, offset + moving, main, key, keyChannels, s, selectedGain);
            if (moving < frames)
                render<false, false>(offset + moving, offset + frames, main, key, keyChannels, s, selectedGain);
        }
        cursor += frames;
        return Status::Ok;
    }
};

Core::Core() noexcept = default;
Core::~Core() = default;
Status Core::prepare(const PrepareSpec &p, const Settings &s) noexcept {
    if (!filters::validProcessingRate(p.sampleRate, p.rateMultiplier) ||
        p.maximumFrames <= 0 || p.maximumFrames > 1048576)
        return Status::InvalidSpec;
    if (p.mainChannels != 1 && p.mainChannels != 2)
        return Status::UnsupportedLayout;
    if (!validSettings(s))
        return Status::InvalidSettings;
    if ((p.mainChannels == 1 && s.stereoLink != 1.0f) ||
        !holdSupported(s, p.mainChannels))
        return Status::UnsupportedConfiguration;
    try {
        auto replacement = std::make_unique<Impl>(p, s);
        impl_.swap(replacement);
        return Status::Ok;
    } catch (...) {
        return Status::AllocationFailed;
    }
}
void Core::reset() noexcept {
    if (impl_)
        impl_->clear();
}
Status Core::prepareVariableHold(float maximumMs) noexcept {
    if (!impl_) return Status::NotPrepared;
    if (!std::isfinite(maximumMs) || maximumMs <= 0.f || maximumMs > 500.f ||
        maximumMs < impl_->routing.holdMs) return Status::InvalidSettings;
    if (impl_->sequence != 0) return Status::InvalidBlock;
    try {
        auto storage = std::make_unique<HoldStorage>();
        if (!storage->prepare(impl_->spec.sampleRate, maximumMs)) return Status::AllocationFailed;
        const auto result = attachVariableHold(*storage, maximumMs);
        if (result == Status::Ok) impl_->localHold = std::move(storage);
        return result;
    } catch (...) { return Status::AllocationFailed; }
}
Status Core::attachVariableHold(HoldStorage &storage, float maximumMs) noexcept {
    if (!impl_) return Status::NotPrepared;
    if (!std::isfinite(maximumMs) || maximumMs <= 0.f || maximumMs > 500.f ||
        maximumMs < impl_->routing.holdMs) return Status::InvalidSettings;
    if (impl_->sequence != 0) return Status::InvalidBlock;
    const auto count = static_cast<std::uint32_t>(static_cast<double>(
        static_cast<float>(impl_->spec.sampleRate) * maximumMs) * .001);
    if (storage.maximumFrames() < count) return Status::InvalidSpec;
    impl_->variableHold = &storage;
    impl_->holdGeneration = nextEpoch.fetch_add(1, std::memory_order_relaxed);
    impl_->bankHoldCapacity = count;
    impl_->maximumVariableHold = maximumMs;
    impl_->changeHold(impl_->routing.holdMs);
    return Status::Ok;
}
Status Core::canRetargetRouting(const Settings &s) const noexcept {
    if (!impl_)
        return Status::NotPrepared;
    if (!validSettings(s))
        return Status::InvalidSettings;
    if (impl_->cursor != impl_->blockFrames)
        return Status::InvalidBlock;
    if ((impl_->maximumVariableHold == 0.f && s.holdMs != impl_->routing.holdMs) || !impl_->admitsHold(s) ||
        (impl_->spec.mainChannels == 1 && s.stereoLink != 1.f))
        return Status::UnsupportedConfiguration;
    return Status::Ok;
}
Status Core::retargetRouting(const Settings &s) noexcept {
    const auto status = canRetargetRouting(s);
    if (status != Status::Ok)
        return status;
    if (impl_->routing.stereoLink >= 1.f && s.stereoLink < 1.f && !impl_->independentDetectorHistory) {
        impl_->slow[1] = impl_->slow[0];
        impl_->envelope[1] = impl_->envelope[0];
        if (impl_->holdActive && impl_->maximumVariableHold > 0.f)
            impl_->unlinkHold = true;
    }
    if (s.stereoLink != impl_->routing.stereoLink) {
        const auto route = [&](MakeupRamp &ramp, float value, float span) {
            if (!impl_->sequence) ramp.snap(value);
            else ramp.retarget(value, static_cast<float>(impl_->spec.sampleRate), span);
        };
        route(impl_->linkRamp, s.stereoLink, 2.f);
        route(impl_->retainedKeyRamp, 1.f - std::max(0.f, s.stereoLink - 1.f), 1.f);
    }
    if (s.holdMs != impl_->routing.holdMs) impl_->changeHold(s.holdMs);
    impl_->routing = s;
    return Status::Ok;
}
double Core::staticReductionDb(float inputDb, const Settings &s) const noexcept {
    if (!impl_ || !std::isfinite(inputDb) || !validSettings(s))
        return 0.;
    const double curve = impl_->knee(static_cast<double>(inputDb) - s.thresholdDb, s.kneeDb);
    const double slope = s.ratio == 100.f ? 1. : 1. - 1. / static_cast<double>(s.ratio);
    return std::clamp(static_cast<float>(curve * slope), 0.f, s.rangeDb) * s.reductionMix;
}
double Core::kneeExcessDb(double level, float width) const noexcept {
    return impl_ ? impl_->knee(level, width) : level;
}
Status Core::reset(const Settings &s) noexcept {
    if (!impl_)
        return Status::NotPrepared;
    if (!validSettings(s))
        return Status::InvalidSettings;
    if (!sameRouting(s, impl_->routing) || !impl_->admitsHold(s))
        return Status::UnsupportedConfiguration;
    impl_->controlsInitialized = false;
    impl_->update(s);
    impl_->clear();
    return Status::Ok;
}
bool Core::isPrepared() const noexcept { return impl_ != nullptr; }
bool Core::hasIndependentDetectorHistory() const noexcept {
    return impl_ && impl_->independentDetectorHistory;
}
BlockContext Core::beginBlock(std::int32_t frames) noexcept {
    if (!impl_ || frames <= 0 || frames > impl_->spec.maximumFrames || impl_->cursor != impl_->blockFrames)
        return {};
    impl_->blockFrames = frames;
    impl_->cursor = 0;
    if (++impl_->sequence == 0)
        ++impl_->sequence;
    return {impl_->epoch, impl_->sequence, frames};
}
Status Core::process(const BlockContext &c, std::int32_t offset, std::int32_t frames, float *const *main,
                     const float *const *key, std::int32_t channels, const Settings &s) noexcept {
    return impl_ ? impl_->process(c, offset, frames, main, key, channels, s) : Status::NotPrepared;
}
Status Core::process(const BlockContext &c, std::int32_t offset, std::int32_t frames, double *const *main,
                     const double *const *key, std::int32_t channels, const Settings &s) noexcept {
    return impl_ ? impl_->process(c, offset, frames, main, key, channels, s) : Status::NotPrepared;
}
Status Core::processWithMakeupTap(const BlockContext &c, std::int32_t frames, float *const *main,
                                  const float *const *key, const Settings &s, Detector detector,
                                  GainShaper shaper, StereoTap tap) noexcept {
    if (!impl_) return Status::NotPrepared;
    if (!tap[0] || !tap[1] || !detector.state || !detector.gain ||
        bool(shaper.state) != bool(shaper.gain)) return Status::InvalidBuffers;
    if (detector.filterKey || detector.linkAfterDetection || (s.holdMs > epsilon && !detector.reduction))
        return Status::UnsupportedConfiguration;
    const Impl::TappedDetector tapped{detector, tap};
    if (shaper.gain)
        return impl_->process(c, 0, frames, main, key, 2, s, Impl::ShapedGain<Impl::TappedDetector>{tapped, shaper});
    return impl_->process(c, 0, frames, main, key, 2, s, tapped);
}
Status Core::processWithShaper(const BlockContext &c, std::int32_t frames, float *const *main,
                               const float *const *key, const Settings &s, Detector detector, GainShaper shaper) noexcept {
    if (!impl_) return Status::NotPrepared;
    if (!shaper.state || !shaper.gain || bool(detector.gain) != bool(detector.state)) return Status::InvalidBuffers;
    if (!detector.gain)
        return impl_->process(c, 0, frames, main, key, 2, s, Impl::ShapedGain<std::nullptr_t>{nullptr, shaper});
    if (s.holdMs > epsilon && !detector.reduction) return Status::UnsupportedConfiguration;
    if (detector.filterKey)
        return impl_->process(c, 0, frames, main, key, 2, s,
            Impl::ShapedGain<Impl::FilteredKeyDetector>{{detector}, shaper});
    if (detector.linkAfterDetection)
        return impl_->process(c, 0, frames, main, key, 2, s,
            Impl::ShapedGain<Impl::IndependentDetector>{{detector}, shaper});
    return impl_->process(c, 0, frames, main, key, 2, s, Impl::ShapedGain<Detector>{detector, shaper});
}
Status Core::processWithDetector(const BlockContext &c, std::int32_t frames, float *const *main,
                                 const float *const *key, const Settings &s, Detector detector) noexcept {
    if (!impl_) return Status::NotPrepared;
    if (s.holdMs > epsilon && !detector.reduction) return Status::UnsupportedConfiguration;
    if (detector.state == nullptr || detector.gain == nullptr) return Status::InvalidBuffers;
    if (detector.filterKey)
        return impl_->process(c, 0, frames, main, key, 2, s, Impl::FilteredKeyDetector{detector});
    if (detector.linkAfterDetection)
        return impl_->process(c, 0, frames, main, key, 2, s, Impl::IndependentDetector{detector});
    return impl_->process(c, 0, frames, main, key, 2, s, detector);
}
} // namespace adi::mix::compressor
