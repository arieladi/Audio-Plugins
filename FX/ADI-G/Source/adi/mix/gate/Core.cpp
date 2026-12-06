// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Core.hpp"
#include "ControlMapping.hpp"
#include "detail/KeyMix.hpp"
#include "adi/mix/filters/FiniteInput.hpp"
#include "detail/ClassicCurve.hpp"
#include "detail/Envelopes.hpp"
#include "detail/InclusivePeak.hpp"
#include "detail/ThresholdRamp.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cfenv>
#include <cmath>
#include <limits>

namespace adi::mix::gate {
namespace {
constexpr float epsilon = std::numeric_limits<float>::epsilon();
float f(double x) noexcept { return static_cast<float>(x); }
std::uint64_t nextEpoch() noexcept {
    static std::atomic<std::uint64_t> serial{1};
    auto result = serial.fetch_add(1, std::memory_order_relaxed);
    if (!result)
        result = serial.fetch_add(1, std::memory_order_relaxed);
    return result;
}
using detail::envelopes::exp32;
using detail::envelopes::log32;
bool between(float x, float lo, float hi) noexcept { return std::isfinite(x) && x >= lo && x <= hi; }
Status validate(const Settings &s) noexcept {
    if (s.style < Style::Classic || s.style > Style::Ducking ||
        (s.keySource != KeySource::Internal && s.keySource != KeySource::External) ||
        !between(s.thresholdDb, -60, 0) || !between(s.ratio, 1, 100) || !between(s.rangeDb, 0, 100) ||
        !between(s.attackSeconds, 0, 1) || !between(s.releaseSeconds, 0, 5) || !between(s.holdMs, 0, 250) ||
        !between(s.kneeDb, 0, 30) || !between(s.leftKeyMix, -1, 1) || !between(s.rightKeyMix, -1, 1) ||
        !between(s.leftKeyLevelDb, -36, 36) || !between(s.rightKeyLevelDb, -36, 36))
        return Status::InvalidSettings;
    return s.style == Style::Classic ? Status::Ok : Status::UnsupportedConfiguration;
}
Status validate(const PrepareSpec &s) noexcept {
    if (std::fegetround() != FE_TONEAREST)
        return Status::UnsupportedEnvironment;
    if (s.policy != PreparationPolicy::Fixed && s.policy != PreparationPolicy::Plugin)
        return Status::InvalidSpec;
    const bool plugin = s.policy == PreparationPolicy::Plugin;
    if (!std::isfinite(s.sampleRate) || s.sampleRate < (plugin ? 1200. : 44100.) ||
        s.sampleRate > (plugin ? 3072000. : 768000.) ||
        s.maximumFrames <= 0 || s.maximumFrames > (1 << 24) ||
        (s.contract != ProcessingContract::Incremental && s.contract != ProcessingContract::CompleteRequests))
        return Status::InvalidSpec;
    return s.mainChannels == 2 ? Status::Ok : Status::UnsupportedLayout;
}
template <std::size_t N>
float interpolate(float v, const std::array<float, N> &x, const std::array<float, N> &y) noexcept {
    if (v <= x.front())
        return y.front();
    for (std::size_t i = 1; i < N; ++i) {
        if (v <= x[i]) {
            const float t = (v - x[i - 1]) / (x[i] - x[i - 1]);
            return t * (y[i] - y[i - 1]) + y[i - 1];
        }
    }
    return y.back();
}
float timeCurve(float v) noexcept {
    constexpr std::array<float, 7> x{0, .1f, .25f, .5f, .7f, .9f, 1};
    constexpr std::array<float, 7> y{0, .002f, .05f, .16f, .36f, .91f, 1};
    return interpolate(v, x, y);
}
float slotCurve(float v) noexcept {
    constexpr std::array<float, 8> x{0, .1f, .25f, .5f, .7f, .9f, .95f, 1};
    constexpr std::array<float, 8> y{0, .0001f, .003f, .01f, .04f, .2f, .5f, 1};
    return interpolate(v, x, y) * 100.0f;
}
float fourth(float raw) noexcept {
    const double square = static_cast<double>(raw) * raw;
    return f(square * square);
}
float releaseCurve(float raw) noexcept {
    const double a = raw;
    return f(a < .9 ? (a * a) * (a * .6858710562414267) : .5 + 5 * (a - .9));
}
using detail::envelopes::Envelope;
using detail::envelopes::EnvelopePlan;
using detail::envelopes::ExpTable;
using detail::envelopes::RequestView;
using detail::envelopes::sharedTable;
struct Detector {
    bool open = false;
    float step(float level, float threshold, float ratio, float knee, float limit) noexcept {
        const float distance = -(level - threshold);
        float effectiveRatio = ratio;
        if (!open) {
            if (distance < 0) {
                open = true;
                effectiveRatio = 1;
            }
        } else {
            effectiveRatio = 1;
            if (7.0f - distance < 0) {
                open = false;
                effectiveRatio = ratio;
            }
        }
        const float half = knee * .5f;
        float v = distance - half;
        if (knee > epsilon && v >= -half && v <= half) {
            const float scale = distance / knee;
            v = (scale * scale) * half;
        }
        return std::clamp(v * (effectiveRatio - 1.0f), 0.0f, limit);
    }
};
struct ClassicCurveControls {
    float ratio{}, knee{}, limit{};
    explicit ClassicCurveControls(const Settings &s) noexcept {
        const float custom2 = s.kneeDb * (1.0f / 30.0f);
        float nested = 200.0f * slotCurve(.010000000707805157f);
        nested = (s.ratio - 1.0f) * nested;
        nested = (s.ratio - 1.0f) * nested;
        ratio = std::clamp(s.ratio + custom2 * nested, 1.0f, 100.0f);
        knee = std::clamp(custom2 * 30.0f, 0.0f, 30.0f);
        limit = std::clamp(s.rangeDb + 8.0f, 0.0f, 180.0f);
    }
};
template <class T>
bool buffers(T *const *main, const T *const *key, std::int32_t channels, std::int32_t frames) noexcept {
    if (!main || !main[0] || !main[1] || (channels && (!key || !key[0] || !key[1])))
        return false;
    const auto bytes = static_cast<std::uintptr_t>(frames) * sizeof(T);
    const auto valid = [bytes](const T *p) {
        const auto a = reinterpret_cast<std::uintptr_t>(p);
        return a % alignof(T) == 0 && a <= std::numeric_limits<std::uintptr_t>::max() - bytes;
    };
    const auto overlap = [bytes](const T *a, const T *b) {
        const auto x = reinterpret_cast<std::uintptr_t>(a), y = reinterpret_cast<std::uintptr_t>(b);
        return x < y + bytes && y < x + bytes;
    };
    if (!valid(main[0]) || !valid(main[1]) || overlap(main[0], main[1]))
        return false;
    if (channels) {
        if (!valid(key[0]) || !valid(key[1]))
            return false;
        if (key[0] != key[1] && overlap(key[0], key[1]))
            return false;
        for (std::size_t k = 0; k < 2; ++k)
            for (std::size_t m = 0; m < 2; ++m)
                if (key[k] != main[m] && overlap(key[k], main[m]))
                    return false;
    }
    return true;
}
} // namespace

float detail::classicTargetGainDb(const Settings &s, float detectorDb, bool previouslyOpen) noexcept {
    if (validate(s) != Status::Ok)
        return 0;
    const ClassicCurveControls curve(s);
    Detector detector{previouslyOpen};
    const float amount = detector.step(detectorDb, s.thresholdDb, curve.ratio, curve.knee, curve.limit);
    return std::min(8.f - amount, 0.f);
}

struct Core::Impl {
    PrepareSpec spec{};
    Settings settings{};
    float rate = 0, ratio = 0, knee = 0, limit = 0, initial = 0;
    float baselineThreshold = -30;
    std::array<detail::KeyMix, 2> weights{};
    std::array<float, 2> keyLevel{1, 1};
    bool commonGain = false;
    detail::ThresholdRamp threshold;
    const ExpTable *table = nullptr;
    EnvelopePlan prePlan, reductionPlan, gainPlan;
    std::array<Envelope, 2> pre, reduction, gain;
    std::array<Detector, 2> detector;
    std::array<detail::InclusivePeak, 2> hold;
    // One owner allocation, four float planes. Incremental owns none.
    std::unique_ptr<float[]> requestScratch;
    std::int32_t scratchCapacity = 0;
    std::uint64_t epoch = 0, sequence = 0;
    std::int32_t blockFrames = 0, nextOffset = 0;
    int precision = 0;

    void configure(const Settings &s, bool first) {
        settings = s;
        float a = 0, r = 0;
        (void)effectiveAttackSeconds(s.attackSeconds, a);
        (void)effectiveReleaseSeconds(s.releaseSeconds, r);
        const float custom1 = s.holdMs * .004f;
        const float slot = slotCurve(.6000000238418579f);
        const ClassicCurveControls curve(s);
        ratio = curve.ratio;
        knee = curve.knee;
        limit = curve.limit;
        const float holdMs = std::clamp(50.0f * timeCurve(.15625f) + custom1 * (50.0f * slot), 0.0f, 250.0f);
        const auto holdSamples = static_cast<std::uint32_t>(static_cast<double>(rate * holdMs) * .001);
        for (auto &h : hold) {
            if (first) {
                const float maximumMs = 50.f * timeCurve(.15625f) + 50.f * slot;
                const auto capacity = spec.policy == PreparationPolicy::Plugin
                    ? static_cast<std::uint32_t>(std::ceil(static_cast<double>(rate * maximumMs) * .001)) : holdSamples;
                h.prepare(capacity);
            }
            h.setWindow(holdSamples);
        }
        prePlan.prepare(fourth(.0508766733109951f) * 10.0f, releaseCurve(.08999999612569809f) * 10.0f, 0,
                        rate);
        reductionPlan.prepare(a, r + releaseCurve(.15389783680438995f) * 10.0f,
                              std::clamp(r * slot, -1.0f, 1.0f), rate);
        gainPlan.prepare(0, releaseCurve(.24348053336143494f) * 10.0f, std::clamp(custom1, -1.0f, 1.0f),
                         rate);
        const std::array<float, 2> mixes{s.leftKeyMix, s.rightKeyMix};
        for (std::size_t i = 0; i < 2; ++i)
            weights[i] = detail::KeyMix::from(mixes[i], s.linearKeyMix);
        keyLevel = {exp32(s.leftKeyLevelDb * .1151292546497023f), exp32(s.rightKeyLevelDb * .1151292546497023f)};
        const bool same = weights[0] == weights[1] && keyLevel[0] == keyLevel[1];
        if (first)
            commonGain = same;
        else if (commonGain && !same) {
            // Until now both channels used the left detector's exact trajectory.
            detector[1] = detector[0];
            reduction[1] = reduction[0];
            gain[1] = gain[0];
            commonGain = false;
        }
        // After independent editing, equal key weights alone do not imply
        // equal release histories. A reset makes the shared shortcut valid again.
    }
    void prepare(const PrepareSpec &p, const Settings &s) {
        rate = f(p.sampleRate);
        spec = p;
        table = &sharedTable();
        configure(s, true);
        if (p.contract == ProcessingContract::CompleteRequests) {
            requestScratch = std::make_unique<float[]>(static_cast<std::size_t>(p.maximumFrames) * 4);
            scratchCapacity = p.maximumFrames;
        }
        threshold.settle(s.thresholdDb);
        reset();
    }
    float baseline(float thresholdDb) const noexcept {
        Detector silence;
        return spec.contract == ProcessingContract::CompleteRequests && std::abs(ratio - 1.f) <= epsilon
                   ? 8.f
                   : 8.f - silence.step(-180, thresholdDb, ratio, knee, limit);
    }
    void reset() noexcept {
        commonGain = weights[0] == weights[1] && keyLevel[0] == keyLevel[1];
        threshold.settle(threshold.target);
        baselineThreshold = threshold.target;
        initial = baseline(baselineThreshold);
        for (std::size_t i = 0; i < 2; ++i) {
            pre[i].requestReset(0);
            hold[i].reset();
            detector[i] = {};
            reduction[i].requestReset(initial);
            gain[i].requestReset(std::min(initial, 0.0f));
        }
        epoch = nextEpoch();
        sequence = 0;
        blockFrames = nextOffset = 0;
        precision = 0;
    }
    float gainFor(std::size_t channel, const std::array<float, 2> &held, std::int32_t offset) noexcept {
        const float joined = weights[channel].apply(held[0], held[1]) * keyLevel[channel];
        const float level = std::max(-180.0f, log32(joined) * 8.68588924407959f);
        const float amount = detector[channel].step(level, settings.thresholdDb, ratio, knee, limit);
        const float shaped = reduction[channel].step(8.0f - amount, reductionPlan, *table, offset);
        const float db = gain[channel].step(std::min(shaped, 0.0f), gainPlan, *table, offset);
        return exp32(db * .1151292546497023f);
    }
    template <class T, bool Common>
    void render(std::int32_t offset, std::int32_t frames, T *const *main, const T *const *key,
                std::int32_t keyChannels) noexcept {
        for (std::int32_t i = offset; i < offset + frames; ++i) {
            const std::array<float, 2> audio{f(main[0][i]), f(main[1][i])};
            const std::array<float, 2> input = settings.keySource == KeySource::Internal ? audio
                                               : keyChannels
                                                   ? std::array<float, 2>{filters::finiteInput(key[0][i]), filters::finiteInput(key[1][i])}
                                                   : std::array<float, 2>{0, 0};
            const std::array<float, 2> held{
                hold[0].push(pre[0].step(std::abs(input[0]), prePlan, *table, i)),
                hold[1].push(pre[1].step(std::abs(input[1]), prePlan, *table, i))};
            if constexpr (Common) {
                // Fixed identical weights and reset states keep the two post-
                // mixer trajectories equal. Key-channel histories stay separate.
                const float multiplier = gainFor(0, held, i);
                main[0][i] = static_cast<T>(audio[0] * multiplier);
                main[1][i] = static_cast<T>(audio[1] * multiplier);
            } else {
                for (std::size_t channel = 0; channel < 2; ++channel)
                    main[channel][i] = static_cast<T>(audio[channel] * gainFor(channel, held, i));
            }
        }
    }
    template <class T>
    Status process(const BlockContext &c, std::int32_t offset, std::int32_t frames, T *const *main,
                   const T *const *key, std::int32_t keyChannels, const Settings &s) noexcept {
        if (spec.contract != ProcessingContract::Incremental)
            return Status::UnsupportedConfiguration;
        if (const auto status = validate(s); status != Status::Ok)
            return status;
        if (s != settings)
            return Status::UnsupportedConfiguration;
        if (!c.valid() || c.epoch != epoch || c.sequence != sequence || c.frames != blockFrames ||
            offset != nextOffset || offset < 0 || frames <= 0 || frames > blockFrames - offset ||
            (precision != 0 && precision != static_cast<int>(sizeof(T))))
            return Status::InvalidBlock;
        if (keyChannels != 0 && keyChannels != 2)
            return Status::UnsupportedLayout;
        if (!buffers(main, key, keyChannels, blockFrames))
            return Status::InvalidBuffers;
        filters::sanitizeProgramme(main, offset, frames);
        if (commonGain)
            render<T, true>(offset, frames, main, key, keyChannels);
        else
            render<T, false>(offset, frames, main, key, keyChannels);
        precision = static_cast<int>(sizeof(T));
        nextOffset += frames;
        return Status::Ok;
    }
    template <class T, bool Common, bool OnlyGains>
    void renderRequest(std::int32_t frames, T *const *main, const T *const *key, std::int32_t keyChannels,
                       float *const *gainsNow) noexcept {
        std::array<RequestView, 2> keys{};
        for (std::size_t channel = 0; channel < 2; ++channel) {
            auto *plane = requestScratch.get() + channel * static_cast<std::size_t>(scratchCapacity);
            keys[channel] = {plane, frames, plane, sequence, false};
            for (std::int32_t i = 0; i < frames; ++i) {
                const float sample = settings.keySource == KeySource::Internal ? f(main[channel][i])
                                     : keyChannels                             ? filters::finiteInput(key[channel][i])
                                                                               : 0.0f;
                plane[i] = std::abs(sample);
            }
        }
        // Both complete key histories are demanded, including zero mixer weights.
        // All key reads precede main writes, including exact/crossed key aliases.
        for (std::size_t channel = 0; channel < 2; ++channel) {
            auto input = pre[channel].request(keys[channel], prePlan, *table);
            for (std::int32_t i = 0; i < frames; ++i)
                input.samples[i] = hold[channel].push(input.samples[i]);
            keys[channel] = {input.samples, frames, &hold[channel], sequence, false};
        }
        std::array<RequestView, 2> gains{};
        constexpr std::size_t channels = Common ? 1 : 2;
        const auto moving = std::min(frames, threshold.length - threshold.index);
        for (std::size_t channel = 0; channel < channels; ++channel) {
            auto *plane = requestScratch.get() + (channel + 2) * static_cast<std::size_t>(scratchCapacity);
            // Fixed ordinary ratio one produces zero reduction without demanding
            // threshold/knee/range or advancing hysteresis. Upstream keys above
            // remain demanded. This arithmetic producer is not marked Constant.
            if (std::abs(ratio - 1.0f) <= epsilon)
                std::fill_n(plane, frames, 8.0f);
            else {
                const auto detect = [&](std::int32_t i, float thresholdDb) {
                    const float joined = weights[channel].apply(keys[0].samples[i], keys[1].samples[i]) * keyLevel[channel];
                    const float level = std::max(-180.0f, log32(joined) * 8.68588924407959f);
                    plane[i] = 8.0f - detector[channel].step(level, thresholdDb, ratio, knee, limit);
                };
                double value = threshold.current();
                for (std::int32_t i = 0; i < moving; ++i) {
                    detect(i, f(value));
                    value += threshold.slope;
                }
                for (std::int32_t i = moving; i < frames; ++i)
                    detect(i, threshold.target);
            }
            auto shaped = reduction[channel].request({plane, frames, &detector[channel], sequence, false},
                                                     reductionPlan, *table);
            for (std::int32_t i = 0; i < frames; ++i)
                plane[i] = std::min(shaped.samples[i], 0.0f);
            gains[channel] = gain[channel].request({plane, frames, plane, sequence, false}, gainPlan, *table);
        }
        if constexpr (Common)
            gains[1] = gains[0];
        if (std::abs(ratio - 1.f) > epsilon) {
            threshold.index += moving;
            threshold.demanded = true;
        }
        const auto apply = [&]<bool Publish>() {
            for (std::int32_t i = 0; i < frames; ++i) {
                const float leftGain = exp32(gains[0].samples[i] * .1151292546497023f);
                float rightGain = leftGain;
                if constexpr (!Common)
                    rightGain = exp32(gains[1].samples[i] * .1151292546497023f);
                if constexpr (OnlyGains) {
                    main[0][i] = leftGain;
                    main[1][i] = rightGain;
                } else {
                    const float left = f(main[0][i]), right = f(main[1][i]);
                    main[0][i] = static_cast<T>(left * leftGain);
                    main[1][i] = static_cast<T>(right * rightGain);
                }
                if constexpr (Publish) {
                    gainsNow[0][i] = leftGain;
                    gainsNow[1][i] = rightGain;
                }
            }
        };
        if (gainsNow)
            apply.template operator()<true>();
        else
            apply.template operator()<false>();
    }
    template <bool OnlyGains = false, class T>
    Status processRequest(std::int32_t frames, T *const *main, const T *const *key, std::int32_t keyChannels,
                          const Settings &s, float thresholdDb, float *const *gainsNow = nullptr) noexcept {
        if (spec.contract != ProcessingContract::CompleteRequests)
            return Status::UnsupportedConfiguration;
        if (const auto status = validate(s); status != Status::Ok)
            return status;
        if (!between(thresholdDb, -60, 0))
            return Status::InvalidSettings;
        if (s != settings)
            return Status::UnsupportedConfiguration;
        if (frames <= 0 || frames > spec.maximumFrames ||
            (precision != 0 && precision != static_cast<int>(sizeof(T))))
            return Status::InvalidBlock;
        if (keyChannels != 0 && keyChannels != 2)
            return Status::UnsupportedLayout;
        if ((gainsNow && (!gainsNow[0] || !gainsNow[1] || gainsNow[0] == gainsNow[1])) ||
            !buffers(main, key, keyChannels, frames))
            return Status::InvalidBuffers;
        threshold.admit(thresholdDb, rate);
        const float first = threshold.current();
        if (baselineThreshold != first) {
            baselineThreshold = first;
            initial = baseline(first);
            for (std::size_t i = 0; i < 2; ++i) {
                reduction[i].resetInitial = initial;
                gain[i].resetInitial = std::min(initial, 0.f);
            }
        }
        if constexpr (!OnlyGains)
            filters::sanitizeProgramme(main, 0, frames);
        if (++sequence == 0)
            ++sequence;
        if (commonGain)
            renderRequest<T, true, OnlyGains>(frames, main, key, keyChannels, gainsNow);
        else
            renderRequest<T, false, OnlyGains>(frames, main, key, keyChannels, gainsNow);
        precision = static_cast<int>(sizeof(T));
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
        candidate->prepare(p, s);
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
    if (f(p.sampleRate) != impl_->rate || p.mainChannels != impl_->spec.mainChannels ||
        p.contract != impl_->spec.contract || p.policy != impl_->spec.policy)
        return Status::UnsupportedConfiguration;
    if (p.contract == ProcessingContract::CompleteRequests && p.maximumFrames > impl_->scratchCapacity) {
        try {
            auto scratch = std::make_unique<float[]>(static_cast<std::size_t>(p.maximumFrames) * 4);
            impl_->requestScratch.swap(scratch);
            impl_->scratchCapacity = p.maximumFrames;
        } catch (...) {
            return Status::AllocationFailed;
        }
    }
    // Incremental capacity changes own no scratch and remain allocation-free.
    impl_->spec = p;
    impl_->reset();
    return Status::Ok;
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
Status Core::updateControls(const Settings &s) noexcept {
    if (!impl_)
        return Status::NotPrepared;
    if (const auto status = validate(s); status != Status::Ok)
        return status;
    if (s == impl_->settings)
        return Status::Ok;
    if (impl_->spec.policy != PreparationPolicy::Plugin)
        return Status::UnsupportedConfiguration;
    impl_->configure(s, false);
    impl_->threshold.admit(s.thresholdDb, impl_->rate);
    impl_->baselineThreshold = impl_->threshold.current();
    impl_->initial = impl_->baseline(impl_->baselineThreshold);
    for (std::size_t i = 0; i < 2; ++i) {
        impl_->reduction[i].resetInitial = impl_->initial;
        impl_->gain[i].resetInitial = std::min(impl_->initial, 0.f);
    }
    return Status::Ok;
}
bool Core::isPrepared() const noexcept { return static_cast<bool>(impl_); }
BlockContext Core::beginBlock(std::int32_t frames) noexcept {
    if (!impl_ || impl_->spec.contract != ProcessingContract::Incremental || frames <= 0 ||
        frames > impl_->spec.maximumFrames || impl_->nextOffset != impl_->blockFrames)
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
Status Core::processRequest(std::int32_t frames, float *const *main, const float *const *key,
                            std::int32_t keyChannels, const Settings &s) noexcept {
    return impl_ ? impl_->processRequest(frames, main, key, keyChannels, s, s.thresholdDb) : Status::NotPrepared;
}
Status Core::processRequest(std::int32_t frames, double *const *main, const double *const *key,
                            std::int32_t keyChannels, const Settings &s) noexcept {
    return impl_ ? impl_->processRequest(frames, main, key, keyChannels, s, s.thresholdDb) : Status::NotPrepared;
}
Status Core::processGains(std::int32_t frames, float *const *dest, const float *const *key,
                          float thresholdDb) noexcept {
    if (!impl_) return Status::NotPrepared;
    if (impl_->settings.keySource != KeySource::External) return Status::UnsupportedConfiguration;
    return impl_->processRequest<true>(frames, dest, key, 2, impl_->settings, thresholdDb);
}
Status Core::processThresholdRequest(std::int32_t frames, float *const *main, const float *const *key,
                                     std::int32_t keyChannels, float thresholdDb,
                                     float *const *gainsNow) noexcept {
    return impl_ ? impl_->processRequest(frames, main, key, keyChannels, impl_->settings, thresholdDb, gainsNow)
                 : Status::NotPrepared;
}
Status Core::processThresholdRequest(std::int32_t frames, double *const *main, const double *const *key,
                                     std::int32_t keyChannels, float thresholdDb,
                                     float *const *gainsNow) noexcept {
    return impl_ ? impl_->processRequest(frames, main, key, keyChannels, impl_->settings, thresholdDb, gainsNow)
                 : Status::NotPrepared;
}
} // namespace adi::mix::gate
