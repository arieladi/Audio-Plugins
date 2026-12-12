// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Core.hpp"
#include "adi/mix/filters/MatchedSection.hpp"
#include "adi/mix/filters/FiniteInput.hpp"
#include "detail/InclusivePeak.hpp"
#include "detail/DetectorStage.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <limits>
#include <new>
#include <numbers>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace adi::mix::deesser {
namespace {
float f(double x) noexcept { return static_cast<float>(x); }
constexpr double pi = std::numbers::pi;
// The physical upper stop is 20 kHz, represented in the cutoff ramp's log2 units.
constexpr float openLowPassLogHz = 14.287712379549449f;
struct ThresholdRamp {
    float target{}, base{}, slope{};
    int index{}, length{};

    void settle(float db) noexcept {
        target = base = db;
        slope = 0;
        index = length = 0;
    }
    float current() const noexcept {
        return index < length ? static_cast<float>(index) * slope + base : target;
    }
    bool moving() const noexcept { return index < length; }
    void startTimed(float value, float ms, float rate) noexcept {
        base = current();
        target = value;
        length = static_cast<int>((ms * rate) * .001f);
        index = 0;
        slope = length > 0 ? (value - base) / static_cast<float>(length) : 0;
    }
    void start(float db, float span, float rate) noexcept {
        const float delta = db - current();
        const float u = std::max(.3f - std::abs(delta) / span, 0.f);
        const float ms = ((130.f * u) * u) * 11.11111068725586f + 20.f;
        startTimed(db, ms, rate);
    }
    float step(double &accumulator) noexcept {
        if (index >= length)
            return target;
        const float value = static_cast<float>(accumulator);
        ++index;
        accumulator += slope;
        return value;
    }
};
std::uint64_t nextEpoch() noexcept {
    static std::atomic<std::uint64_t> serial{1};
    auto value = serial.fetch_add(1, std::memory_order_relaxed);
    if (value == 0)
        value = serial.fetch_add(1, std::memory_order_relaxed);
    return value;
}
float exp32(float x) noexcept {
    x = std::clamp(x, -88.37625885009766f, 88.37625885009766f);
    const float scaled = x * 1.4426950216293335f + .5f;
    const int truncated = static_cast<int>(scaled);
    const int exponent = truncated - (static_cast<float>(truncated) > scaled ? 1 : 0);
    const float n = static_cast<float>(exponent);
    float r = x - n * .693359375f;
    r -= n * -.00021219444170128554f;
    float y = .00019875691214110702f;
    y = y * r + .001398199936375022f;
    y = y * r + .008333452045917511f;
    y = y * r + .04166579619050026f;
    y = y * r + .1666666567325592f;
    y = y * r + .5f;
    y = ((y * r) * r + r) + 1.0f;
    const auto bits = static_cast<std::uint32_t>(exponent + 127) << 23;
    return y * std::bit_cast<float>(bits);
}
void exponentialBlock(float* gains, int count) noexcept {
    int i = 0;
#if defined(__SSE2__) || defined(_M_X64)
    // Channels are independent after the envelope stage. Follow exp32's
    // arithmetic order and exponent bit construction in four float lanes.
    const auto constant = [](float value) noexcept { return _mm_set1_ps(value); };
    for (; i + 4 <= count; i += 4) {
        const auto x = _mm_max_ps(constant(-88.37625885009766f),
                                  _mm_min_ps(constant(88.37625885009766f), _mm_loadu_ps(gains + i)));
        const auto scaled = _mm_add_ps(_mm_mul_ps(x, constant(1.4426950216293335f)), constant(.5f));
        const auto truncated = _mm_cvttps_epi32(scaled);
        const auto floorExponent = _mm_add_epi32(truncated,
            _mm_castps_si128(_mm_cmpgt_ps(_mm_cvtepi32_ps(truncated), scaled)));
        const auto n = _mm_cvtepi32_ps(floorExponent);
        auto r = _mm_sub_ps(x, _mm_mul_ps(n, constant(.693359375f)));
        r = _mm_sub_ps(r, _mm_mul_ps(n, constant(-.00021219444170128554f)));
        auto y = constant(.00019875691214110702f);
        y = _mm_add_ps(_mm_mul_ps(y, r), constant(.001398199936375022f));
        y = _mm_add_ps(_mm_mul_ps(y, r), constant(.008333452045917511f));
        y = _mm_add_ps(_mm_mul_ps(y, r), constant(.04166579619050026f));
        y = _mm_add_ps(_mm_mul_ps(y, r), constant(.1666666567325592f));
        y = _mm_add_ps(_mm_mul_ps(y, r), constant(.5f));
        y = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_mul_ps(y, r), r), r), constant(1.f));
        const auto exponent = _mm_slli_epi32(_mm_add_epi32(floorExponent, _mm_set1_epi32(127)), 23);
        _mm_storeu_ps(gains + i, _mm_mul_ps(y, _mm_castsi128_ps(exponent)));
    }
#endif
    for (; i < count; ++i)
        gains[i] = exp32(gains[i]);
}

float log32(float x) noexcept {
    auto bits = std::bit_cast<std::uint32_t>(std::max(x, std::numeric_limits<float>::min()));
    float e = static_cast<float>(static_cast<int>(bits >> 23) - 126);
    bits = (bits & 0x007fffffu) | 0x3f000000u;
    const float m = std::bit_cast<float>(bits);
    float r = m - 1.0f;
    if (m < .7071067690849304f) {
        --e;
        r += m;
    }
    float y = .07037683576345444f;
    y = y * r - .11514610052108765f;
    y = y * r + .11676998436450958f;
    y = y * r - .12420140951871872f;
    y = y * r + .14249323308467865f;
    y = y * r - .16668057441711426f;
    y = y * r + .2000071406364441f;
    y = y * r - .24999994039535522f;
    y = y * r + .3333333134651184f;
    y = ((y * r) * r) * r;
    y += e * -.00021219444170128554f;
    y -= (r * r) * .5f;
    y += r;
    return y + e * .693359375f;
}
float blend(float a, float b, float p) noexcept {
    const float weight = (p + 1.0f) * .5f;
    return (1.0f - weight) * a + weight * b;
}
bool unit(float x) noexcept { return std::isfinite(x) && x >= 0 && x <= 1; }
Status validate(const Settings &s, bool full = false) noexcept {
    if ((s.mode != Mode::Allround && s.mode != Mode::SingleVocal) ||
        (s.keySource != KeySource::Internal && s.keySource != KeySource::External) ||
        (s.linkMode != LinkMode::Mid && s.linkMode != LinkMode::Side) ||
        (s.monitor != Monitor::Normal && s.monitor != Monitor::Sidechain && s.monitor != Monitor::Removed) ||
        (s.band != Band::Wide && s.band != Band::Split) ||
        (s.quality != Quality::BaseRate && s.quality != Quality::Times2 && s.quality != Quality::Times4))
        return Status::InvalidSettings;
    if (!std::isfinite(s.thresholdDb) || s.thresholdDb < -180 || s.thresholdDb > 0 ||
        !std::isfinite(s.rangeDb) || s.rangeDb < 0 || s.rangeDb > 24 || !std::isfinite(s.highPassHz) ||
        s.highPassHz < 1999.99f || s.highPassHz > 20000.01f || !std::isfinite(s.lowPassHz) ||
        s.lowPassHz < 1999.99f || s.lowPassHz > 20000.01f || !unit(s.stereoLink) ||
        !std::isfinite(s.inputGain) || s.inputGain < 0 || s.inputGain > 64 || !std::isfinite(s.outputGain) ||
        s.outputGain < 0 || s.outputGain > 64 || !std::isfinite(s.inputPan) || s.inputPan < -1 ||
        s.inputPan > 1 || !std::isfinite(s.outputPan) || s.outputPan < -1 || s.outputPan > 1 ||
        !std::isfinite(s.lookaheadMs) || s.lookaheadMs < 0 || s.lookaheadMs > 15)
        return Status::InvalidSettings;
    if (!full && (s.band != Band::Wide || s.quality != Quality::BaseRate || s.lookaheadMs != 0))
        return Status::UnsupportedConfiguration;
    return Status::Ok;
}
Status validate(const PrepareSpec &s) noexcept {
    if (!std::isfinite(s.sampleRate) || s.sampleRate < 44100 || s.sampleRate > 768000 ||
        s.maximumFrames <= 0 || s.maximumFrames > (1 << 24))
        return Status::InvalidSpec;
    return s.mainChannels == 2 ? Status::Ok : Status::UnsupportedLayout;
}
std::array<float, 2> gainPan(float gain, float pan) noexcept {
    return {gain - gain * std::max(pan, 0.0f), gain + gain * std::min(pan, 0.0f)};
}

bool cut(filters::Coefficients &output, float logHz, double damping, bool high, float rate) noexcept {
    const float hz = f(std::exp(static_cast<double>(logHz) * std::numbers::ln2));
    const float omega = f(static_cast<double>(hz + hz) * pi / static_cast<double>(rate));
    const double w = omega;
    const auto power = [w, damping, high](double x) {
        const double t = (x / w) * (x / w);
        const double denominator = (1 - t) * (1 - t) + 4 * damping * damping * t;
        return (high ? t * t : 1.0) / denominator;
    };
    double extremum = 0;
    if (damping < std::sqrt(.5)) {
        const double root = std::sqrt(1 - 2 * damping * damping);
        extremum = high ? w / root : w * root;
        const double g = power(extremum);
        if (std::abs(g - 1) <= g * 1e-6 || std::abs(g) <= g * 1e-6)
            extremum = 0;
    }
    filters::MatchRequest request;
    request.angularFrequency = w;
    request.denominator = {1, 2 * damping, 1};
    request.numerator = high ? std::array<double, 3>{1, 0, 0} : std::array<double, 3>{0, 0, 1};
    request.highReference = pi;
    double f1 = w, f2 = 0, f3 = 0;
    if (!high) {
        f3 = std::max(w * .5, extremum);
        f2 = f3 * .5;
    } else {
        if (extremum != 0) {
            float z = f(extremum * .44209706414415373 - .41666666666666663);
            z = f(static_cast<double>(z * z) * .2 + .785);
            if (z > .96)
                z = -.96f;
            request.highReference = std::min(pi, std::max(std::min(extremum, pi), z * pi));
        }
        const float d = f(static_cast<double>(f(damping) * f(damping)) * 4 - 2);
        const double scale = d < 0 ? std::max(.5, std::sqrt(static_cast<double>(d) * -.5)) : .5;
        const double mix = std::clamp(static_cast<double>(f(d * -.5)), 0.0, 1.0);
        const double p = w / ((scale - 1) * mix + 1);
        f1 = std::min({p, pi - std::clamp(p - pi, 0.0, .3 * pi), mix * .3 * pi + .7 * pi});
        const double factor =
            .2 - (d >= 6 ? (std::min(static_cast<double>(d), 20.0) - 6) * .012857142857142859 : 0);
        f2 = .001 * f1;
        f3 = factor * f1;
    }
    request.points = {std::min(f1, 0x1.8a14d57b373dfp+1), std::min(f2, 0x1.69e9565708efcp+1),
                      std::min(f3, 0x1.881c68e4d6f74p+1)};
    return filters::design(request, output) == filters::Status::Ok;
}
struct Compensation {
    float logHz, gainDb, q;
    bool operator==(const Compensation&) const = default;
};
Compensation compensationFor(float high, float low) noexcept {
    const float width = std::max(0.0f, low - high);
    const float deficit = std::max(0.0f, 2.0f - width);
    const float gain = (deficit * deficit) * 6.25f;
    return {(high + low) * .5f, gain, std::max(.025f, (gain * gain) * .024f)};
}
bool bell(filters::Coefficients &output, const Compensation& shape, float rate) noexcept {
    const auto [logHz, requestedGain, q] = shape;
    const float gainDb = std::max(.01f, requestedGain);
    const float hz = f(std::exp(static_cast<double>(logHz) * std::numbers::ln2));
    const double w = f(static_cast<double>(hz + hz) * pi / static_cast<double>(rate));
    const float inverseQ = 1.0f / (q * .7071067690849304f);
    const float linear = f(std::exp(static_cast<double>(gainDb) * std::numbers::ln10 / 20));
    const double a = std::sqrt(linear);
    const float damp = f(static_cast<double>(inverseQ) * .5 / .7071067690849304f);
    const double distance = std::clamp(w / pi - .8, 0.0, .2);
    const float bias = f(distance * distance * 25);
    const float mix = std::clamp(f(static_cast<double>(bias) * bias * .25 + damp), .1f, .8f);
    filters::MatchRequest request;
    request.numerator = {1, a * inverseQ, 1};
    request.denominator = {1, inverseQ / a, 1};
    request.angularFrequency = w;
    request.points = {w, (1 - static_cast<double>(mix)) * w, (1 - static_cast<double>(mix) * .05) * w};
    request.highReference = std::max(.9 * pi, std::min(pi, 1.2 * w));
    return filters::design(request, output) == filters::Status::Ok;
}
struct Schmitt {
    float upper = 1, lower = 1;
    bool on = false;
    void configure(float threshold, float hysteresis) noexcept {
        upper = f(std::exp(static_cast<double>(threshold) * std::numbers::ln10 / 20));
        lower = f(std::exp(static_cast<double>(threshold - hysteresis) * std::numbers::ln10 / 20));
    }
    bool process(float value) noexcept {
        if (on) {
            if (std::abs(value) < lower)
                on = false;
        } else if (std::abs(value) > upper)
            on = true;
        return on;
    }
};
template <class T> bool overlaps(const T *a, const T *b, std::size_t bytes) noexcept {
    const auto aa = reinterpret_cast<std::uintptr_t>(a), bb = reinterpret_cast<std::uintptr_t>(b);
    return aa < bb ? bb - aa < bytes : aa - bb < bytes;
}
template <class T>
bool buffers(T *const *main, const T *const *key, std::int32_t keyChannels, std::int32_t frames) noexcept {
    if (!main || !main[0] || !main[1] || (keyChannels != 0 && keyChannels != 2))
        return false;
    const auto bytes = static_cast<std::size_t>(frames) * sizeof(T);
    const auto valid = [bytes](const T *p) {
        const auto address = reinterpret_cast<std::uintptr_t>(p);
        return p && address <= std::numeric_limits<std::uintptr_t>::max() - bytes;
    };
    if (!valid(main[0]) || !valid(main[1]) || overlaps(main[0], main[1], bytes))
        return false;
    if (keyChannels != 0) {
        if (!key || !valid(key[0]) || !valid(key[1]))
            return false;
        for (int c = 0; c < 2; ++c)
            for (int m = 0; m < 2; ++m)
                if (key[c] != main[m] && overlaps(key[c], main[m], bytes))
                    return false;
    }
    return true;
}
} // namespace

struct Core::Impl {
    struct Channel {
        std::array<filters::DfiSection, 5> key;
        std::array<filters::DfiSection, 4> classifier;
        filters::DfiSection smoothing;
        detail::InclusivePeak peak, lowPeak, highPeak;
        Schmitt ratio, level;
        double envelope = 0;
        float lastPeak = -1.0f, lastPeakDb = -180.0f;
        void reset() noexcept {
            for (auto &section : key)
                section.reset();
            for (auto &section : classifier)
                section.reset();
            smoothing.reset();
            peak.reset();
            lowPeak.reset();
            highPeak.reset();
            envelope = 0;
            lastPeak = -1.0f;
        }
    };
    PrepareSpec spec;
    Settings settings;
    std::array<Channel, 2> channels;
    const filters::DfiSection::ClassifierBlock stereoClassifier = filters::DfiSection::selectStereoClassifier();
    std::array<float, 2> inputGain{}, outputGain{};
    std::size_t keySections = 0;
    float rate = 0, keyBlend = 0, wetFade = 0, attack = 0, release = 0, scale = 0;
    bool sideKey = false;
    std::uint64_t epoch = 0, sequence = 0;
    std::int32_t blockFrames = 0, nextOffset = 0;
    int precision = 0;
    ThresholdRamp threshold, limit, highCutoff, lowCutoff;
    ThresholdRamp linkKeyMix, linkSideSelector, linkMidGain, linkSideGain;
    double highCursor = 0, lowCursor = 0;
    float publishedHigh = 0, publishedLow = 0;
    bool movingCutoffs = false;
    ThresholdRamp bellFrequency, bellGain, bellQ;
    double frequencyCursor = 0, gainCursor = 0, qCursor = 0;
    Compensation publishedBell{};
    float bellMix = 0;

    template<std::size_t capacity>
    void classifyBlock(const float* const* raw, int start, std::size_t count,
                       std::array<std::array<bool, capacity>, 2>& classified) noexcept {
        if (stereoClassifier != nullptr) {
            std::array<std::array<float, 4>, capacity> bands;
            stereoClassifier(channels[0].classifier.data(), channels[1].classifier.data(),
                             raw[0] + start, raw[1] + start, bands.data(), count);
            for (std::size_t ch = 0; ch < channels.size(); ++ch)
                for (std::size_t j = 0; j < count; ++j)
                    classified[ch][j] = classify(channels[ch], bands[j][2 * ch], bands[j][2 * ch + 1]);
            return;
        }
        std::array<float, capacity> lower, upper;
        for (std::size_t ch = 0; ch < channels.size(); ++ch) {
            auto& channel = channels[ch];
            std::copy_n(raw[ch] + start, count, lower.begin());
            std::copy_n(raw[ch] + start, count, upper.begin());
            const std::span<float> lows(lower.data(), count), highs(upper.data(), count);
            channel.classifier[0].processPair(channel.classifier[2], lows, highs);
            channel.classifier[1].processPair(channel.classifier[3], lows, highs);
            for (std::size_t j = 0; j < count; ++j) classified[ch][j] = classify(channel, lows[j], highs[j]);
        }
    }

    void smoothGains(std::span<float> left, std::span<float> right) noexcept {
        channels[0].smoothing.processPair(channels[1].smoothing, left, right);
#if defined(__SSE2__) || defined(_M_X64)
        auto envelope = _mm_setr_pd(channels[0].envelope, channels[1].envelope);
        const auto rise = _mm_set1_pd(attack), fall = _mm_set1_pd(release);
        const auto magnitude = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
        const auto gainScale = _mm_set1_ps(scale), conversion = _mm_set1_ps(.1151292546497023f);
        for (std::size_t j = 0; j < left.size(); ++j) {
            const auto samples = _mm_unpacklo_ps(_mm_load_ss(&left[j]), _mm_load_ss(&right[j]));
            const auto target = _mm_cvtps_pd(_mm_and_ps(samples, magnitude));
            const auto rising = _mm_cmpgt_pd(target, envelope);
            const auto coefficient = _mm_or_pd(_mm_and_pd(rising, rise), _mm_andnot_pd(rising, fall));
            envelope = _mm_add_pd(envelope, _mm_mul_pd(_mm_sub_pd(target, envelope), coefficient));
            const auto exponent = _mm_mul_ps(_mm_mul_ps(_mm_cvtpd_ps(envelope), gainScale), conversion);
            _mm_store_ss(&left[j], exponent);
            _mm_store_ss(&right[j], _mm_shuffle_ps(exponent, exponent, _MM_SHUFFLE(1, 1, 1, 1)));
        }
        _mm_storel_pd(&channels[0].envelope, envelope);
        _mm_storeh_pd(&channels[1].envelope, envelope);
#else
        const std::array planes{left, right};
        for (std::size_t ch = 0; ch < channels.size(); ++ch) {
            auto& envelope = channels[ch].envelope;
            for (float& sample : planes[ch]) {
                const float target = std::abs(sample);
                envelope += (static_cast<double>(target) - envelope) * (target > envelope ? attack : release);
                sample = (f(envelope) * scale) * .1151292546497023f;
            }
        }
#endif
    }

    bool publishKeyCutoffs(float high, float low, const Compensation& compensation, float inputRate) noexcept {
        std::array<filters::Coefficients,5> coefficients{};
        std::size_t count = 0;
        for (const bool isHigh : {true, false}) {
            for (const double damping : {std::cos(3 * pi / 8), std::cos(pi / 8)})
                if (!cut(coefficients[count++], isHigh ? high : low, damping, isHigh, inputRate))
                    return false;
            if (isHigh) {
                if (!bell(coefficients[count], compensation, inputRate))
                    return false;
                ++count;
            }
        }
        for (auto& channel : channels) {
            for (std::size_t i = 0; i < count; ++i)
                (void)channel.key[i].setCoefficients(coefficients[i]);
        }
        // A closed compensation band still tracks its input history for a clean reopening.
        // At the upper frequency stop the detector has an open high end.
        keySections = low >= openLowPassLogHz ? count - 2 : count;
        publishedHigh = high;
        publishedLow = low;
        publishedBell = compensation;
        bellMix = std::min(1.0f, compensation.gainDb * 20.f);
        return true;
    }

    float keySample(Channel& channel, float input) const noexcept {
        for (std::size_t j = 0; j < keySections; ++j) {
            const float next = channel.key[j].processFinite(input);
            input = j == 2 && bellMix < 1.f ? input + (next - input) * bellMix : next;
        }
        return input;
    }

    Status prepare(const PrepareSpec &p, const Settings &s, float inputRate = 0, bool allocate = true, bool fresh = true) {
        const bool product = inputRate != 0;
        const auto previous = settings;
        const bool updateFilters = fresh || previous.highPassHz != s.highPassHz || previous.lowPassHz != s.lowPassHz;
        spec = p;
        settings = s;
        if (fresh) {
            threshold.settle(s.thresholdDb);
            limit.settle(-s.thresholdDb);
        } else if (std::abs(previous.thresholdDb - s.thresholdDb) > std::numeric_limits<float>::epsilon()) {
            threshold.start(s.thresholdDb, 360.f, rate);
            limit.start(-s.thresholdDb, 180.f, rate);
        }
        rate = f(p.sampleRate);
        inputGain = gainPan(s.inputGain, s.inputPan);
        outputGain = gainPan(s.outputGain, s.outputPan);
        const float extra = std::max(s.stereoLink, .5f) - .5f;
        const float a = std::min(s.stereoLink, .5f) - (s.linkMode == LinkMode::Side ? extra : 0);
        keyBlend = 4.0f * a - 1.0f;
        wetFade = 4.0f * extra - 1.0f;
        sideKey = s.linkMode == LinkMode::Side && extra > 0;
        if (product) {
            const auto setMix = [fresh](ThresholdRamp& ramp, float target, float mixRate) {
                if (fresh) ramp.settle(target);
                else if (ramp.target != target) ramp.start(target, 2.f, mixRate);
            };
            setMix(linkKeyMix, keyBlend, inputRate);
            setMix(linkMidGain, s.linkMode == LinkMode::Side ? wetFade : -1.f, rate);
            setMix(linkSideGain, s.linkMode == LinkMode::Mid ? wetFade : -1.f, rate);
            const float selector = sideKey ? 1.f : 0.f;
            if (fresh) linkSideSelector.settle(selector);
            else if (linkSideSelector.target != selector) linkSideSelector.startTimed(selector, 20.f, inputRate);
        }
        const float hp = f(std::log2(static_cast<double>(s.highPassHz)));
        const float lp = f(std::log2(static_cast<double>(s.lowPassHz)));
        const auto compensation = compensationFor(hp, lp);
        if (updateFilters && fresh) {
            bellFrequency.settle(compensation.logHz);
            bellGain.settle(compensation.gainDb);
            bellQ.settle(compensation.q);
            highCutoff.settle(hp);
            lowCutoff.settle(lp);
            movingCutoffs = false;
            if (!publishKeyCutoffs(hp, lp, compensation, product ? inputRate : rate))
                return Status::UnsupportedConfiguration;
        } else if (updateFilters) {
            if (bellFrequency.target != compensation.logHz) bellFrequency.start(compensation.logHz, 15.f, inputRate);
            if (bellGain.target != compensation.gainDb) bellGain.start(compensation.gainDb, 60.f, inputRate);
            if (bellQ.target != compensation.q) bellQ.start(compensation.q, 39.975f, inputRate);
            if (hp != highCutoff.target) highCutoff.start(hp, 15.f, inputRate);
            if (lp != lowCutoff.target) lowCutoff.start(lp, 15.f, inputRate);
            movingCutoffs = true;
        }
        std::array<filters::Coefficients, 4> classifier{};
        filters::Coefficients smoothing;
        if (product || s.monitor != Monitor::Sidechain) {
            if (fresh && !cut(smoothing, f(std::log2(50.0)), std::sqrt(.5), false, rate))
                return Status::UnsupportedConfiguration;
            const float normalized = s.rangeDb / 24.0f, squared = normalized * normalized;
            const float attackSeconds = f(.012 * squared), releaseSeconds = f(.0075 + .0025 * squared);
            attack =
                attackSeconds == 0 ? 1.0f : 1.0f - exp32(f(-std::numbers::ln10) / (attackSeconds * rate));
            release = 1.0f - exp32(f(-std::numbers::ln10) / (releaseSeconds * rate));
            scale = std::abs(s.thresholdDb) <= std::numeric_limits<float>::epsilon()
                        ? 0.0f
                        : s.rangeDb / s.thresholdDb;
            if (updateFilters && (product || s.mode == Mode::SingleVocal)) {
                const float fc = std::min(hp, f(std::log2(10000.0)));
                const float fa =
                    f(std::exp(static_cast<double>(fc - 1.5849618911743164f) * std::numbers::ln2));
                const float fb =
                    f(std::exp(static_cast<double>(fc + .6780729293823242f) * std::numbers::ln2));
                const float center = f(std::exp(static_cast<double>(fc) * std::numbers::ln2));
                const std::array<float, 4> frequencies{200, fa, center, fb};
                for (std::size_t i = 0; i < classifier.size(); ++i)
                    if (!cut(classifier[i], f(std::log2(static_cast<double>(frequencies[i]))), std::sqrt(.5),
                             i % 2 == 0, rate))
                        return Status::UnsupportedConfiguration;
            }
        }
        const auto hold = [this](float milliseconds) {
            return static_cast<std::uint32_t>(static_cast<double>(rate * milliseconds) * .001);
        };
        for (auto &channel : channels) {
            if (!product && s.monitor == Monitor::Sidechain)
                continue;
            if (fresh) (void)channel.smoothing.setCoefficients(smoothing);
            if (allocate) channel.peak.prepare(hold(5));
            if (!product && s.mode != Mode::SingleVocal)
                continue;
            if (updateFilters) for (std::size_t i = 0; i < classifier.size(); ++i)
                (void)channel.classifier[i].setCoefficients(classifier[i]);
            if (allocate) {
                channel.lowPeak.prepare(hold(3));
                channel.highPeak.prepare(hold(3));
            }
            channel.ratio.configure(0, 7);
            channel.level.configure(s.thresholdDb, 12);
        }
        if (fresh) epoch = nextEpoch();
        return Status::Ok;
    }
    void reset() noexcept {
        threshold.settle(settings.thresholdDb);
        limit.settle(-settings.thresholdDb);
        for (auto* mix : {&linkKeyMix, &linkSideSelector, &linkMidGain, &linkSideGain}) mix->settle(mix->target);
        for (auto &channel : channels)
            channel.reset();
        epoch = nextEpoch();
        sequence = 0;
        blockFrames = nextOffset = 0;
        precision = 0;
    }
    static bool classify(Channel& c, float lowerBand, float upperBand) noexcept {
        const float a = c.lowPeak.push(std::abs(lowerBand));
        const float b = c.highPeak.push(std::abs(upperBand));
        const float ratio = (b * .375f) / std::max(a, 1e-6f);
        const bool ratioOpen = c.ratio.process(ratio);
        const bool levelOpen = c.level.process(std::max(a, b));
        return ratioOpen && levelOpen;
    }
    static float targetReduction(Channel &c, float filtered, float detectorThreshold,
                                 float maximum, bool active) noexcept {
        const float heldPeak = c.peak.push(std::abs(filtered));
        if (heldPeak != c.lastPeak) {
            c.lastPeak = heldPeak;
            c.lastPeakDb = std::max(-180.0f, log32(std::max(heldPeak, 1e-10f)) * 8.68588924407959f);
        }
        const float level = active ? c.lastPeakDb : -180.f;
        return std::clamp(level - detectorThreshold, 0.0f, maximum);
    }
    float logGain(Channel &c, float filtered, float detectorThreshold, float maximum, bool active) noexcept {
        const float target = std::abs(c.smoothing.process(targetReduction(c, filtered, detectorThreshold, maximum, active)));
        c.envelope += (static_cast<double>(target) - c.envelope) * (target > c.envelope ? attack : release);
        return (f(c.envelope) * scale) * .1151292546497023f;
    }
    template <bool Vocal> float gain(Channel &c, float key, float filtered,
                                     float detectorThreshold, float maximum) noexcept {
        bool active = true;
        if constexpr (Vocal) {
            const float lower = c.classifier[1].process(c.classifier[0].process(key));
            const float upper = c.classifier[3].process(c.classifier[2].process(key));
            active = classify(c, lower, upper);
        }
        return exp32(logGain(c, filtered, detectorThreshold, maximum, active));
    }
    template <class T, bool Vocal, Monitor Monitoring, bool Moving = false>
    void render(std::int32_t offset, std::int32_t frames, T *const *main, const T *const *key,
                std::int32_t keyChannels) noexcept {
        double thresholdCursor = threshold.current(), limitCursor = limit.current();
        for (std::int32_t i = offset; i < offset + frames; ++i) {
            const float detectorThreshold = Moving ? threshold.step(thresholdCursor) : settings.thresholdDb;
            const float maximum = Moving ? limit.step(limitCursor) : -settings.thresholdDb;
            const std::array<float, 2> programme{f(main[0][i]) * inputGain[0], f(main[1][i]) * inputGain[1]};
            // Read both key planes before either programme plane can be written.
            const std::array<float, 2> detector =
                settings.keySource == KeySource::Internal
                    ? programme
                    : (keyChannels == 0 ? std::array<float, 2>{0, 0}
                                        : std::array<float, 2>{filters::finiteInput(key[0][i]), filters::finiteInput(key[1][i])});
            const float side = (programme[1] - programme[0]) * .5f, mid = side + programme[0];
            for (std::size_t ch = 0; ch < 2; ++ch) {
                const float keySide = (detector[1 - ch] - detector[ch]) * .5f;
                const float keyMid = keySide + detector[ch];
                const float selected = blend(sideKey ? keySide : detector[ch], keyMid, keyBlend);
                auto &channel = channels[ch];
                const float filtered = keySample(channel, selected);
                if constexpr (Monitoring == Monitor::Sidechain)
                    main[ch][i] = static_cast<T>(filtered);
                else {
                    const float g = gain<Vocal>(channel, selected, filtered, detectorThreshold, maximum);
                    const float gm = blend(g, 1, settings.linkMode == LinkMode::Side ? wetFade : -1.0f);
                    const float gs = blend(g, 1, settings.linkMode == LinkMode::Mid ? wetFade : -1.0f);
                    const float m = mid * gm, s = side * gs;
                    const float wet = ch == 0 ? m - s : s + m;
                    if constexpr (Monitoring == Monitor::Removed)
                        main[ch][i] = static_cast<T>(programme[ch] - wet);
                    else
                        main[ch][i] = static_cast<T>(wet * outputGain[ch]);
                }
            }
        }
    }
    template <class T>
    Status process(const BlockContext &context, std::int32_t offset, std::int32_t frames, T *const *main,
                   const T *const *key, std::int32_t keyChannels, const Settings &s,
                   const float *requested = nullptr) noexcept {
        const auto validation = validate(s);
        if (validation != Status::Ok)
            return validation;
        if (s != settings)
            return Status::UnsupportedConfiguration;
        if (requested && (!std::isfinite(*requested) || *requested < -180 || *requested > 0))
            return Status::InvalidSettings;
        if (requested && (s.mode != Mode::Allround || s.monitor != Monitor::Normal))
            return Status::UnsupportedConfiguration;
        if (context.epoch != epoch || context.sequence != sequence || context.frames != blockFrames ||
            !context.valid() || offset != nextOffset || frames <= 0 || offset < 0 ||
            frames > blockFrames - offset || (precision != 0 && precision != static_cast<int>(sizeof(T))))
            return Status::InvalidBlock;
        if (keyChannels != 0 && keyChannels != 2)
            return Status::UnsupportedLayout;
        if (!buffers(main, key, keyChannels, blockFrames))
            return Status::InvalidBuffers;
        if (requested && std::abs(*requested - settings.thresholdDb) > std::numeric_limits<float>::epsilon()) {
            settings.thresholdDb = *requested;
            scale = std::abs(*requested) <= std::numeric_limits<float>::epsilon() ? 0 : s.rangeDb / *requested;
            if (precision == 0) {
                threshold.settle(*requested);
                limit.settle(-*requested);
            } else {
                threshold.start(*requested, 360.f, rate);
                limit.start(-*requested, 180.f, rate);
            }
        }
        filters::sanitizeProgramme(main, offset, frames);
        if (threshold.index < threshold.length || limit.index < limit.length)
            render<T, false, Monitor::Normal, true>(offset, frames, main, key, keyChannels);
        else if (settings.monitor == Monitor::Sidechain)
            render<T, false, Monitor::Sidechain>(offset, frames, main, key, keyChannels);
        else if (settings.mode == Mode::SingleVocal) {
            if (settings.monitor == Monitor::Removed)
                render<T, true, Monitor::Removed>(offset, frames, main, key, keyChannels);
            else
                render<T, true, Monitor::Normal>(offset, frames, main, key, keyChannels);
        } else {
            if (settings.monitor == Monitor::Removed)
                render<T, false, Monitor::Removed>(offset, frames, main, key, keyChannels);
            else
                render<T, false, Monitor::Normal>(offset, frames, main, key, keyChannels);
        }
        precision = static_cast<int>(sizeof(T));
        nextOffset += frames;
        return Status::Ok;
    }
};

Core::Core() noexcept = default;
Core::~Core() = default;
Status Core::prepare(const PrepareSpec &p, const Settings &s) noexcept {
    if (const auto status = validate(p); status != Status::Ok)
        return status;
    if (const auto status = validate(s); status != Status::Ok)
        return status;
    try {
        auto candidate = std::make_unique<Impl>();
        if (const auto status = candidate->prepare(p, s); status != Status::Ok)
            return status;
        impl_.swap(candidate);
        return Status::Ok;
    } catch (...) {
        return Status::AllocationFailed;
    }
}
Status Core::reprepare(const PrepareSpec &p) noexcept {
    if (!impl_)
        return Status::NotPrepared;
    if (const auto status = validate(p); status != Status::Ok)
        return status;
    if (f(p.sampleRate) != impl_->rate || p.mainChannels != impl_->spec.mainChannels)
        return Status::UnsupportedConfiguration;
    try {
        auto candidate = std::make_unique<Impl>();
        if (const auto status = candidate->prepare(p, impl_->settings); status != Status::Ok)
            return status;
        for (std::size_t i = 0; i < 2; ++i) {
            candidate->channels[i].ratio.on = impl_->channels[i].ratio.on;
            candidate->channels[i].level.on = impl_->channels[i].level.on;
        }
        impl_.swap(candidate);
        return Status::Ok;
    } catch (...) {
        return Status::AllocationFailed;
    }
}
void Core::reset() noexcept {
    if (impl_)
        impl_->reset();
}
Status Core::restore(const Settings &s) noexcept {
    if (!impl_)
        return Status::NotPrepared;
    if (const auto status = validate(s); status != Status::Ok)
        return status;
    return s == impl_->settings ? Status::Ok : Status::UnsupportedConfiguration;
}
bool Core::isPrepared() const noexcept { return static_cast<bool>(impl_); }
BlockContext Core::beginBlock(std::int32_t frames) noexcept {
    if (!impl_ || frames <= 0 || frames > impl_->spec.maximumFrames ||
        impl_->nextOffset != impl_->blockFrames)
        return {};
    if (++impl_->sequence == 0)
        ++impl_->sequence;
    impl_->blockFrames = frames;
    impl_->nextOffset = 0;
    return {impl_->epoch, impl_->sequence, frames};
}
Status Core::process(const BlockContext &c, std::int32_t offset, std::int32_t frames, float *const *main,
                     const float *const *key, std::int32_t keyChannels, const Settings &s) noexcept {
    return impl_ ? impl_->process(c, offset, frames, main, key, keyChannels, s) : Status::NotPrepared;
}
Status Core::process(const BlockContext &c, std::int32_t offset, std::int32_t frames, double *const *main,
                     const double *const *key, std::int32_t keyChannels, const Settings &s) noexcept {
    return impl_ ? impl_->process(c, offset, frames, main, key, keyChannels, s) : Status::NotPrepared;
}
Status Core::processThreshold(const BlockContext &c, std::int32_t offset, std::int32_t frames,
                              float *const *main, const float *const *key, std::int32_t keyChannels,
                              float db) noexcept {
    return impl_ ? impl_->process(c, offset, frames, main, key, keyChannels, impl_->settings, &db)
                 : Status::NotPrepared;
}
Status Core::processThreshold(const BlockContext &c, std::int32_t offset, std::int32_t frames,
                              double *const *main, const double *const *key, std::int32_t keyChannels,
                              float db) noexcept {
    return impl_ ? impl_->process(c, offset, frames, main, key, keyChannels, impl_->settings, &db)
                 : Status::NotPrepared;
}
detail::DetectorStage::DetectorStage() noexcept = default;
detail::DetectorStage::~DetectorStage() = default;
Status detail::DetectorStage::prepare(double baseRate, int factor, const Settings& settings) {
    auto candidate = std::make_unique<Core::Impl>();
    const PrepareSpec spec {baseRate * factor, 1, 2};
    const auto status = validate(settings, true);
    if (status != Status::Ok) return status;
    const auto result = candidate->prepare(spec, settings, f(baseRate));
    if (result == Status::Ok) {
        impl_ = std::move(candidate);
        baseRate_ = f(baseRate);
    }
    return result;
}
Status detail::DetectorStage::configure(const Settings& settings, bool fresh) noexcept {
    const auto status = validate(settings, true);
    return status == Status::Ok ? impl_->prepare(impl_->spec, settings, baseRate_, false, fresh) : status;
}
void detail::DetectorStage::reset() noexcept {
    auto& state = *impl_;
    if (state.movingCutoffs) {
        state.highCutoff.settle(state.highCutoff.target);
        state.lowCutoff.settle(state.lowCutoff.target);
        state.bellFrequency.settle(state.bellFrequency.target);
        state.bellGain.settle(state.bellGain.target);
        state.bellQ.settle(state.bellQ.target);
        const Compensation compensation{state.bellFrequency.target, state.bellGain.target, state.bellQ.target};
        (void)state.publishKeyCutoffs(state.highCutoff.target, state.lowCutoff.target, compensation, baseRate_);
        state.movingCutoffs = false;
    }
    impl_->reset();
}
bool detail::DetectorStage::beginKeyBlock() noexcept {
    auto& state = *impl_;
    if (!state.movingCutoffs) return false;
    state.frequencyCursor = state.bellFrequency.current();
    state.gainCursor = state.bellGain.current();
    state.qCursor = state.bellQ.current();
    state.highCursor = state.highCutoff.current();
    state.lowCursor = state.lowCutoff.current();
    return true;
}
void detail::DetectorStage::advanceKeyCutoffs(int sample) noexcept {
    auto& state = *impl_;
    if (!state.movingCutoffs) return;
    const float high = state.highCutoff.step(state.highCursor);
    const float low = state.lowCutoff.step(state.lowCursor);
    const Compensation compensation{state.bellFrequency.step(state.frequencyCursor),
                                    state.bellGain.step(state.gainCursor), state.bellQ.step(state.qCursor)};
    if (sample % 4 != 0) return;
    const auto shouldPublish = [sample](float delta) {
        return delta > .1f || (sample % 32 == 0 && delta > std::numeric_limits<float>::epsilon());
    };
    const bool updateHigh = shouldPublish(std::abs(high - state.publishedHigh));
    const bool updateLow = shouldPublish(std::abs(low - state.publishedLow));
    const bool updateBell = shouldPublish(std::abs(compensation.logHz - state.publishedBell.logHz))
        || (sample % 32 == 0 && compensation != state.publishedBell);
    if (updateHigh || updateLow || updateBell)
        (void)state.publishKeyCutoffs(updateHigh ? high : state.publishedHigh, updateLow ? low : state.publishedLow,
                                      updateBell ? compensation : state.publishedBell, baseRate_);
    state.movingCutoffs = state.publishedHigh != state.highCutoff.target || state.publishedLow != state.lowCutoff.target
        || state.publishedBell != Compensation{state.bellFrequency.target, state.bellGain.target, state.bellQ.target};
}
void detail::DetectorStage::mixKeyBlock(float* const* raw, int frames) noexcept {
    auto& keyMix = impl_->linkKeyMix;
    auto& selector = impl_->linkSideSelector;
    auto mixKey = [&]<bool moving>(){
        double keyCursor = keyMix.current(), sideCursor = selector.current();
        for (int i = 0; i < frames; ++i) {
            const float balance = moving ? keyMix.step(keyCursor) : keyMix.target;
            const float selectSide = moving ? selector.step(sideCursor) : selector.target;
            const auto select = [=](float own, float other) {
                const float side = (other - own) * .5f;
                const float first = moving ? ((1.f - selectSide) * own + selectSide * side) : (selectSide > 0 ? side : own);
                return blend(first, side + own, balance);
            };
            const float left = raw[0][i], right = raw[1][i];
            raw[0][i] = select(left, right);
            raw[1][i] = select(right, left);
        }
    };
    if (keyMix.moving() || selector.moving()) mixKey.template operator()<true>();
    else mixKey.template operator()<false>();
}
void detail::DetectorStage::filterBlock(float* const* filtered, int frames, float* peak) noexcept {
    if (beginKeyBlock()) {
        for (int i = 0; i < frames; ++i) {
            advanceKeyCutoffs(i);
            for (std::size_t c = 0; c < 2; ++c) {
                filtered[c][i] = impl_->keySample(impl_->channels[c], filtered[c][i]);
            }
        }
    } else {
        const auto length = static_cast<std::size_t>(frames);
        const std::span<float> left{filtered[0], length}, right{filtered[1], length};
        for (std::size_t j = 0; j < impl_->keySections; ++j) {
            if (j == 2 && impl_->bellMix < 1.f) {
                for (std::size_t c = 0; c < impl_->channels.size(); ++c) {
                    auto& section = impl_->channels[c].key[j];
                    for (auto& sample : std::span<float>{filtered[c], length})
                        sample += (section.processFinite(sample) - sample) * impl_->bellMix;
                }
            } else {
                impl_->channels[0].key[j].processFinitePair(impl_->channels[1].key[j], left, right);
            }
        }
    }
    if (peak != nullptr) {
        for (int i = 0; i < frames; ++i)
            peak[i] = std::max(std::abs(filtered[0][i]), std::abs(filtered[1][i]));
    }
}
void detail::DetectorStage::apply(float* const* programme, const float* const* raw, const float* const* filtered,
                                  int frames, float* reductionDb, int traceStride, Monitor output,
                                  float* const* removed) noexcept {
    auto& state = *impl_;
    auto render = [&]<bool vocal, bool trace, Monitor monitor, bool writeRemoved = false>() {
        double t = state.threshold.current(), l = state.limit.current();
        double midCursor = state.linkMidGain.current(), sideCursor = state.linkSideGain.current();
        [[maybe_unused]] float minimum = 1;
        constexpr int groupSize = 64;
        [[maybe_unused]] std::array<std::array<bool, groupSize>, 2> classified;
        for (int start = 0; start < frames; start += groupSize) {
            const int length = std::min(groupSize, frames - start);
            std::array<std::array<float, groupSize>, 2> gains;
            const auto size = static_cast<std::size_t>(length);
            if constexpr (vocal) state.classifyBlock(raw, start, size, classified);
            const bool ramping = state.threshold.index < state.threshold.length || state.limit.index < state.limit.length;
            std::array<float, groupSize> thresholds, limits;
            if (ramping) {
                for (std::size_t j = 0; j < size; ++j) {
                    thresholds[j] = state.threshold.step(t);
                    limits[j] = state.limit.step(l);
                }
            }
            for (std::size_t ch = 0; ch < gains.size(); ++ch) {
                auto& channel = state.channels[ch];
                auto& gainPlane = gains[ch];
                for (std::size_t j = 0; j < size; ++j) {
                    bool active = true;
                    if constexpr (vocal) active = classified[ch][j];
                    gainPlane[j] = state.targetReduction(channel, filtered[ch][static_cast<std::size_t>(start) + j],
                        ramping ? thresholds[j] : state.threshold.target, ramping ? limits[j] : state.limit.target, active);
                }
            }
            state.smoothGains({gains[0].data(), size}, {gains[1].data(), size});
            for (auto& gainPlane : gains)
                exponentialBlock(gainPlane.data(), length);
            auto applyGains = [&]<bool moving>() {
              for (int i = start; i < start + length; ++i) {
                const float midBlend = moving ? state.linkMidGain.step(midCursor) : state.linkMidGain.target;
                const float sideBlend = moving ? state.linkSideGain.step(sideCursor) : state.linkSideGain.target;
                const float first = programme[0][i], second = programme[1][i];
                const float side = (second - first) * .5f, mid = side + first;
                for (std::size_t ch = 0; ch < 2; ++ch) {
                    const float gain = gains[ch][static_cast<std::size_t>(i - start)];
                    if constexpr (trace) minimum = std::min(minimum, gain);
                    if constexpr (monitor == Monitor::Sidechain) {
                        programme[ch][i] = filtered[ch][i];
                    } else {
                        const float gm = blend(gain, 1, midBlend);
                        const float gs = blend(gain, 1, sideBlend);
                        const float m = mid * gm, s = side * gs;
                        const float wet = ch == 0 ? m - s : s + m;
                        if constexpr (writeRemoved) removed[ch][i] = (ch == 0 ? first : second) - wet;
                        programme[ch][i] = monitor == Monitor::Removed ? (ch == 0 ? first : second) - wet : wet;
                    }
                }
                if constexpr (trace) if ((i+1) % traceStride == 0) {
                    reductionDb[i / traceStride] = -8.68588924407959f * log32(std::max(minimum, 1.e-10f));
                    minimum = 1;
                }
              }
            };
            if (state.linkMidGain.moving() || state.linkSideGain.moving()) applyGains.template operator()<true>();
            else applyGains.template operator()<false>();
        }
    };
    auto dispatch = [&]<bool vocal, bool trace>() {
        if (removed) render.template operator()<vocal,trace,Monitor::Normal,true>();
        else if (output == Monitor::Sidechain) render.template operator()<vocal,trace,Monitor::Sidechain>();
        else if (output == Monitor::Removed) render.template operator()<vocal,trace,Monitor::Removed>();
        else render.template operator()<vocal,trace,Monitor::Normal>();
    };
    if (state.settings.mode == Mode::SingleVocal) {
        if (reductionDb) dispatch.template operator()<true,true>(); else dispatch.template operator()<true,false>();
    } else {
        if (reductionDb) dispatch.template operator()<false,true>(); else dispatch.template operator()<false,false>();
    }
}
} // namespace adi::mix::deesser
