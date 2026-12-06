// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Processor.hpp"
#include "detail/DetectorStage.hpp"
#include "detail/FixedSplitConvolver.hpp"
#include "detail/SplitKernel.hpp"
#include "adi/mix/filters/FiniteInput.hpp"
#include "Multirate.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

namespace adi::mix::deesser {
namespace {
using Stereo = std::array<float, 2>;
using Planes = std::array<std::vector<float>, 2>;
std::array<float*, 2> pointers(Planes& planes) noexcept {
    return {planes[0].data(), planes[1].data()};
}
Stereo trim(float gain, float pan) noexcept {
    return {gain - gain * std::max(pan, 0.0f), gain + gain * std::min(pan, 0.0f)};
}
int qualityIndex(Quality quality) noexcept {
    return quality == Quality::Times2 ? 1 : quality == Quality::Times4 ? 2 : 0;
}
struct Bank {
    detail::DetectorStage detector;
    adil::Multirate programme, key, filtered;
    int latency = 0;
    void reset() noexcept {
        detector.reset();
        programme.reset();
        key.reset();
        filtered.reset();
    }
};
struct RouteWeights {
    float split, normal, key, removed;
    static RouteWeights forOptions(const Options& options) noexcept {
        const auto monitor = options.settings.monitor;
        return {monitor == Monitor::Normal && options.settings.band == Band::Split ? 1.f : 0.f,
                monitor == Monitor::Normal ? 1.f : 0.f, monitor == Monitor::Sidechain ? 1.f : 0.f,
                monitor == Monitor::Removed ? 1.f : 0.f};
    }
};
class RouteFade {
    struct Gain {
        float start = 0, target = 0, slope = 0;
        int remaining = 0;
        float current(int length) const noexcept {
            return remaining ? static_cast<float>(static_cast<double>(length - remaining) * slope + start) : target;
        }
        void set(float next, int length) noexcept {
            if (target == next) return;
            start = current(length);
            target = next;
            slope = (target - start) / static_cast<float>(length);
            remaining = length;
        }
        float advance(int length) noexcept {
            const float value = current(length);
            if (remaining) --remaining;
            return value;
        }
        bool used() const noexcept { return target != 0.f || (remaining && start != 0.f); }
    };
public:
    void prepare(double rate, RouteWeights value) noexcept {
        length = std::max(1, static_cast<int>((20.f * static_cast<float>(rate)) * .001f));
        settle(value);
    }
    void settle(RouteWeights value) noexcept {
        split = {value.split, value.split};
        normal = {value.normal, value.normal};
        key = {value.key, value.key};
        removed = {value.removed, value.removed};
    }
    bool moving() const noexcept { return split.remaining || normal.remaining || key.remaining || removed.remaining; }
    void set(RouteWeights value) noexcept {
        split.set(value.split, length);
        normal.set(value.normal, length);
        key.set(value.key, length);
        removed.set(value.removed, length);
    }
    RouteWeights next() noexcept {
        return {split.advance(length), normal.advance(length), key.advance(length), removed.advance(length)};
    }
    bool usesSplit() const noexcept { return split.used(); }
    bool usesRemoved() const noexcept { return removed.used(); }
    bool usesNormal() const noexcept { return normal.used(); }
    int framesLeft() const noexcept {
        int firstEndpoint = length;
        for (const int n : {split.remaining, normal.remaining, key.remaining, removed.remaining})
            if (n > 0) firstEndpoint = std::min(firstEndpoint, n);
        return firstEndpoint;
    }
private:
    Gain split, normal, key, removed;
    int length = 1;
};
}

struct Processor::Impl {
    PrepareSpec spec{};
    Options options{};
    std::array<Bank,3> banks;
    detail::FixedSplitConvolver<> splitter;
    std::vector<float> taps;
    struct Frame {
        Stereo dry{}, programme{}, key{}, low{};
    };
    std::vector<Frame> history;
    // The split compensation delays the output of the variable lookahead.
    // Retain its earlier setting alongside the samples already in the ring.
    std::vector<std::uint8_t> lookaheadHistory;
    std::size_t mask = 0, write = 0;
    int splitDelay = 0, lookaheadMaximum = 0;
    int programmeAge = 0, splitAge = 0;
    bool programmeWasRunning = false, splitWasRunning = false;
    bool normalWasRunning = false;
    int initialFrames = 0;
    float preparedHighPass = 0;
    Planes programme, raw, filtered, low, bypass, removed;
    RouteFade route;
    std::vector<RouteWeights> routeWeights;
    bool fresh = true;
    float bypassBase = 0, bypassTarget = 0, bypassSlope = 0;
    int bypassLength = 1, bypassIndex = 1;
    bool mixingBypass() const noexcept { return bypassIndex < bypassLength || bypassTarget != 0; }
    float bypassAtCursor() const noexcept {
        return bypassIndex < bypassLength ? static_cast<float>(bypassIndex) * bypassSlope + bypassBase : bypassTarget;
    }

    int latency(const Options& requested) const noexcept {
        return (requested.settings.band == Band::Split ? splitDelay : 0)
            + (requested.lookaheadEnabled ? lookaheadMaximum : 0)
            + banks[static_cast<std::size_t>(qualityIndex(requested.settings.quality))].latency;
    }
    void configureSplit(float highPass, bool preserve = false) noexcept {
        detail::makeKernel(static_cast<float>(spec.sampleRate), static_cast<float>(std::log2(static_cast<double>(highPass))), taps);
        (void)splitter.prepare(taps, preserve);
        preparedHighPass = highPass;
    }
    Status prepare(const PrepareSpec& requested, const Options& requestedOptions) {
        spec = requested;
        options = requestedOptions;
        route.prepare(spec.sampleRate, RouteWeights::forOptions(options));
        bypassLength = std::max(1, static_cast<int>(requested.sampleRate * .05));
        bypassIndex = bypassLength;
        bypassBase = bypassTarget = options.bypass ? 1.f : 0.f;
        for (int index = 0; index < 3; ++index) {
            const int multiplier = 1 << index;
            auto& bank = banks[static_cast<std::size_t>(index)];
            const auto status = bank.detector.prepare(spec.sampleRate, multiplier, options.settings);
            if (status != Status::Ok) return status;
            if (index != 0) {
                for (auto* converter : {&bank.programme, &bank.key, &bank.filtered})
                    converter->prepare(spec.sampleRate, 2, spec.maximumFrames, multiplier);
                bank.latency = bank.programme.getLatencySamples();
            }
        }
        const int size = detail::kernelSize(static_cast<float>(spec.sampleRate));
        taps.resize(static_cast<std::size_t>(size));
        splitDelay = static_cast<int>(splitter.latency) + size / 2;
        lookaheadMaximum = static_cast<int>(spec.sampleRate * .015);
        const auto capacity = std::bit_ceil(static_cast<std::size_t>(splitDelay + lookaheadMaximum + banks[2].latency + 1));
        history.resize(capacity);
        lookaheadHistory.resize(capacity);
        mask = capacity - 1;
        routeWeights.resize(static_cast<std::size_t>(spec.maximumFrames));
        for (auto* pair : {&programme, &raw, &filtered, &low, &bypass, &removed})
            for (auto& plane : *pair)
                plane.resize(static_cast<std::size_t>(spec.maximumFrames));
        if (options.settings.band == Band::Split) configureSplit(options.settings.highPassHz);
        return Status::Ok;
    }
    void reset() noexcept {
        for (auto& bank : banks) bank.reset();
        splitter.reset();
        std::fill(history.begin(), history.end(), Frame{});
        std::fill(lookaheadHistory.begin(), lookaheadHistory.end(), std::uint8_t{});
        write = 0;
        fresh = true;
        programmeAge = splitAge = 0;
        programmeWasRunning = splitWasRunning = false;
        normalWasRunning = false;
        initialFrames = 0;
        route.settle(RouteWeights::forOptions(options));
    }
    Status configure(const Options& next) noexcept {
        if (next == options) return Status::Ok;
        const auto previousBand = options.settings.band;
        const bool qualityChanged = next.settings.quality != options.settings.quality;
        auto& bank = banks[static_cast<std::size_t>(qualityIndex(next.settings.quality))];
        const auto status = bank.detector.configure(next.settings, qualityChanged || fresh);
        if (status != Status::Ok) return status;
        if (qualityChanged) reset();
        if (next.settings.band == Band::Split) {
            if (preparedHighPass != next.settings.highPassHz) configureSplit(next.settings.highPassHz, previousBand == Band::Split && !qualityChanged);
            else if (previousBand != Band::Split) splitter.reset();
        }
        if (next.bypass != options.bypass) {
            if (!next.bypass) {
                bank.reset();
                splitter.reset();
            }
            bypassBase = bypassAtCursor();
            bypassTarget = next.bypass ? 1.f : 0.f;
            bypassSlope = (bypassTarget - bypassBase) / static_cast<float>(bypassLength);
            bypassIndex = fresh ? bypassLength : 0;
        }
        if (fresh) route.settle(RouteWeights::forOptions(next));
        else route.set(RouteWeights::forOptions(next));
        options = next;
        return Status::Ok;
    }
    template <bool split, bool crossfade = false>
    void feed(float* const* input, const float* const* sideChain, int keyChannels, int frames,
              Bank& bank, const Stereo& inputTrim, bool programmeRunning) noexcept {
        const auto& settings = options.settings;
        const int mainLookahead = options.lookaheadEnabled ? lookaheadMaximum : 0;
        const int detectorAdvance = options.lookaheadEnabled
            ? std::clamp(static_cast<int>(static_cast<double>(settings.lookaheadMs) * .001 * spec.sampleRate), 0, mainLookahead) : 0;
        const int programmeDelay = mainLookahead + (settings.band == Band::Split ? splitDelay : 0);
        const int detectorDelay = programmeDelay - detectorAdvance;
        const bool captureDry = mixingBypass();
        if (programmeRunning && !programmeWasRunning) programmeAge = 0;
        programmeWasRunning = programmeRunning;
        if constexpr (split) {
            if (!splitWasRunning) { splitAge = 0; splitter.reset(); }
        }
        splitWasRunning = split;
        for (std::size_t c = 0; c < 2; ++c) {
            for (int i = 0; i < frames; ++i) {
                const auto n = static_cast<std::size_t>(i);
                programme[c][n] = filters::finiteInput(input[c][i]) * inputTrim[c];
                raw[c][n] = settings.keySource == KeySource::Internal ? programme[c][n]
                    : keyChannels == 0 ? 0 : filters::finiteInput(sideChain[keyChannels == 1 ? 0 : c][i]);
            }
        }
        auto keyPlanes = pointers(raw);
        bank.detector.mixKeyBlock(keyPlanes.data(), frames);
        const Stereo silence{};
        const int fullHistory = splitDelay + lookaheadMaximum + bank.latency;
        const int lookaheadWarmAt = mainLookahead - programmeAge;
        const int splitWarmAt = splitDelay - splitAge;
        for (int i = 0; i < frames; ++i) {
            const auto n = static_cast<std::size_t>(i);
            auto& frame = history[write];
            lookaheadHistory[write] = static_cast<std::uint8_t>(options.lookaheadEnabled);
            for (std::size_t c = 0; c < 2; ++c) {
                frame.dry[c] = filters::finiteInput(input[c][i]);
                frame.programme[c] = programme[c][n];
                frame.key[c] = raw[c][n];
            }
            const auto delayed = [&](int samples) -> Frame& {
                return history[(write - static_cast<std::size_t>(samples)) & mask];
            };
            const auto& detectorKey = delayed(detectorDelay).key;
            const auto& lookahead = i < lookaheadWarmAt ? silence : delayed(mainLookahead).programme;
            int sumDelay = mainLookahead;
            if constexpr (split) {
                frame.low = splitter.process(lookahead);
                const auto sourceTime = (write - static_cast<std::size_t>(splitDelay)) & mask;
                sumDelay = splitDelay + (lookaheadHistory[sourceTime] != 0 ? lookaheadMaximum : 0);
            }
            const auto& delayedProgramme = i + programmeAge < sumDelay || (split && i < splitWarmAt)
                ? silence : delayed(sumDelay).programme;
            for (std::size_t c = 0; c < 2; ++c) {
                raw[c][n] = filtered[c][n] = detectorKey[c];
                programme[c][n] = split ? delayedProgramme[c] : lookahead[c];
                if constexpr (split) {
                    programme[c][n] -= frame.low[c];
                    if constexpr (crossfade) {
                        const float w = routeWeights[n].split;
                        programme[c][n] = (1.f - w) * lookahead[c] + w * programme[c][n];
                    }
                }
                if constexpr (split) low[c][n] = splitAge + i < bank.latency ? 0.f : delayed(bank.latency).low[c];
                if (captureDry) bypass[c][n] = delayed(programmeDelay + bank.latency).dry[c];
            }
            write = (write + 1) & mask;
        }
        programmeAge = std::min(programmeAge + frames, fullHistory);
        if constexpr (split) splitAge = std::min(splitAge + frames, fullHistory);
    }
    Status process(float* const* main, const float* const* key, int kc, int count, const Options& requested, MeterTrace trace) noexcept {
        if (count <= 0 || count > spec.maximumFrames) return Status::InvalidBlock;
        if (!main || !main[0] || !main[1] || main[0] == main[1] || (kc < 0 || kc > 2)
            || (kc && (!key || !key[0] || (kc == 2 && !key[1])))) return Status::InvalidBuffers;
        const auto status = configure(requested);
        if (status != Status::Ok) return status;
        // Delay lines wake empty; the finite resampling filters retain their last
        // active samples. Split a callback only when it spans a routing boundary.
        constexpr int routingQuantum = 64;
        constexpr int initialWarmFrames = 8192;
        const bool changing = route.moving();
        const bool prunable = initialFrames <= initialWarmFrames && options.settings.monitor != Monitor::Normal;
        for (int offset = 0; offset < count;) {
            int span = count - offset;
            if (changing || prunable) {
                if (initialFrames <= initialWarmFrames && prunable)
                    span = std::min(span, ((initialWarmFrames - initialFrames) / routingQuantum + 1) * routingQuantum);
                if (route.moving())
                    span = std::min(span, ((route.framesLeft() + routingQuantum - 1) / routingQuantum) * routingQuantum);
            }
            const bool warming = initialFrames <= initialWarmFrames;
            std::array<float*,2> mainAt{main[0] + offset, main[1] + offset};
            std::array<const float*,2> keyAt{};
            for (int c = 0; c < kc; ++c) keyAt[static_cast<std::size_t>(c)] = key[c] + offset;
            render(mainAt.data(), keyAt.data(), kc, span,
                   {trace.keyPeak ? trace.keyPeak + offset : nullptr,
                    trace.reductionDb ? trace.reductionDb + offset : nullptr}, warming);
            offset += span;
            initialFrames = std::min(initialWarmFrames + 1, initialFrames + span);
        }
        fresh = false;
        return Status::Ok;
    }
    void render(float* const* main, const float* const* key, int kc, int count, MeterTrace trace, bool warming) noexcept {
        const auto& settings = options.settings;
        const int index = qualityIndex(settings.quality), factor = 1 << index;
        auto& bank = banks[static_cast<std::size_t>(index)];
        const bool crossfade = route.moving();
        const bool split = route.usesSplit();
        const bool needsRemoved = route.usesRemoved();
        const bool runNormal = route.usesNormal() || (warming && normalWasRunning);
        const bool runProgramme = runNormal || needsRemoved;
        normalWasRunning = runNormal;
        if (crossfade) for (int i = 0; i < count; ++i) routeWeights[static_cast<std::size_t>(i)] = route.next();
        const auto inputTrim = trim(settings.inputGain, settings.inputPan), outputTrim = trim(settings.outputGain, settings.outputPan);
        if (split && crossfade) feed<true,true>(main,key,kc,count,bank,inputTrim,runProgramme);
        else if (split) feed<true>(main,key,kc,count,bank,inputTrim,runProgramme);
        else feed<false>(main,key,kc,count,bank,inputTrim,runProgramme);
        auto pm = pointers(programme), pr = pointers(raw), pf = pointers(filtered);
        bank.detector.filterBlock(pf.data(), count, trace.keyPeak);
        float* const* work = factor == 1 ? pm.data() : (runProgramme ? bank.programme.upsample(pm.data(), count) : nullptr);
        const float* const* keys = pr.data();
        if (factor != 1) {
            if (settings.mode == Mode::SingleVocal) {
                keys = bank.key.upsample(pr.data(), count);
            } else {
                // Only Vocal consumes the raw key at the oversampled rate. Keep
                // enough trailing input to flush the finite interpolation history
                // so enabling Vocal on the next sample has no cold start.
                const int kept = std::min(count, 2 * bank.latency + 8);
                const std::array<const float*, 2> tail{pr[0] + count - kept, pr[1] + count - kept};
                (void)bank.key.upsample(tail.data(), kept);
            }
        }
        auto filteredWork = factor == 1 ? pf.data() : bank.filtered.upsample(pf.data(), count);
        auto diff = pointers(removed);
        // The filtered key is consumed before writing the removed samples in
        // each detector group. Reuse its decimator for the difference stream.
        auto delta = needsRemoved ? (factor == 1 ? diff.data() : filteredWork) : nullptr;
        bank.detector.apply(work != nullptr ? work : filteredWork, keys, filteredWork, count * factor, trace.reductionDb,
                            factor, runProgramme ? Monitor::Normal : Monitor::Sidechain, delta);
        if (factor != 1) {
            bank.key.finishUpsampling();
            if (needsRemoved) (void)bank.filtered.downsample(diff.data(), count);
            else bank.filtered.finishUpsampling();
            if (runNormal) (void)bank.programme.downsample(pm.data(), count);
            else if (runProgramme) bank.programme.finishUpsampling();
        }
        for (std::size_t c = 0; c < 2; ++c) {
            if (crossfade) {
                for (int i = 0; i < count; ++i) {
                    const auto n = static_cast<std::size_t>(i);
                    const auto& w = routeWeights[n];
                    const float wet = pm[c][n];
                    const float normal = split ? ((1.f - w.split) * wet + w.split * (low[c][n] + wet)) : wet;
                    main[c][i] = w.normal * (normal * outputTrim[c]) + w.key * pf[c][i]
                               + (needsRemoved ? w.removed * diff[c][i] : 0.f);
                }
            } else if (settings.monitor == Monitor::Sidechain) std::copy_n(pf[c], count, main[c]);
            else if (split) {
                for (int i = 0; i < count; ++i) {
                    const auto n = static_cast<std::size_t>(i);
                    main[c][i] = (programme[c][n] + low[c][n]) * outputTrim[c];
                }
            } else if (settings.monitor == Monitor::Normal) {
                for (int i = 0; i < count; ++i) main[c][i] = pm[c][i] * outputTrim[c];
            } else std::copy_n(diff[c], count, main[c]);
        }
        if (mixingBypass()) {
            double cursor = bypassAtCursor();
            for (int i = 0; i < count; ++i) {
                const auto n = static_cast<std::size_t>(i);
                const float fraction = bypassIndex < bypassLength ? static_cast<float>(cursor) : bypassTarget;
                for (std::size_t c = 0; c < 2; ++c)
                    main[c][i] = (1.f - fraction) * main[c][i] + fraction * bypass[c][n];
                if (bypassIndex < bypassLength) { ++bypassIndex; cursor += bypassSlope; }
            }
        }
    }
};
Processor::Processor() noexcept = default;
Processor::~Processor() = default;
Status Processor::prepare(const PrepareSpec& spec, const Options& options) noexcept {
    if (!std::isfinite(spec.sampleRate) || spec.sampleRate < 44100 || spec.sampleRate > 768000 || spec.maximumFrames < 1
        || spec.maximumFrames > 65536) return Status::InvalidSpec;
    if (spec.mainChannels != 2) return Status::UnsupportedLayout;
    try {
        auto next = std::make_unique<Impl>();
        const auto status = next->prepare(spec, options);
        if (status == Status::Ok) impl_.swap(next);
        return status;
    } catch (...) { return Status::AllocationFailed; }
}
void Processor::reset() noexcept { if (impl_) impl_->reset(); }
int Processor::latencyFor(const Options& options) const noexcept { return impl_ ? impl_->latency(options) : 0; }
int Processor::latencySamples() const noexcept { return impl_ ? impl_->latency(impl_->options) : 0; }
Status Processor::process(float* const* m, const float* const* k, int kc, int n, const Options& o, MeterTrace trace) noexcept {
    return impl_ ? impl_->process(m, k, kc, n, o, trace) : Status::NotPrepared;
}
} // namespace adi::mix::deesser
