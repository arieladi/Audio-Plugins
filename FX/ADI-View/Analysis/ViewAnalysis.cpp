// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ViewAnalysis.h"
#include "PhraseCapture.h"
#include "adi/dsp/colour_waveform.hpp"
#include "adi/dsp/loudness.hpp"
#include "adi/dsp/period_scope.hpp"
#include "adi/dsp/spectrum.hpp"
#include "adi/dsp/stereo_envelope_meter.hpp"
#include "adi/dsp/triggered_scope.hpp"
#include "adi/mix/filters/FlushDenormals.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>

namespace adiview {
namespace {
constexpr std::uint32_t all = Spectrum | Scope | Levels | Phase | Loudness | Bars | Waveform | LoudnessHistory | Spectrogram | ExtendedSpectrum | MeterA | MeterC | MeterK;
constexpr std::size_t columns = 512;
constexpr std::size_t chunkSize = 1024;
constexpr float floorDb = -200;
float safeSample(float x) noexcept {
    // Keep finite pathological host samples from overflowing a single-precision FFT.
    return std::isfinite(x) ? std::clamp(x, -1.e12f, 1.e12f) : 0.f;
}
std::span<const float> analysisSamples(std::span<const float> input,
                                       std::span<float> scratch) noexcept {
    // IEEE positive bit patterns are ordered by magnitude. Finite, bounded
    // audio can be read directly without copying either channel.
    std::uint32_t highest = 0;
    for (const float sample : input)
        highest = std::max(highest, std::bit_cast<std::uint32_t>(sample) & 0x7fffffffu);
    if (highest <= std::bit_cast<std::uint32_t>(1.e12f)) return input;
    std::transform(input.begin(), input.end(), scratch.begin(), safeSample);
    return scratch.first(input.size());
}
float readingDb(double db) noexcept {
    return std::isfinite(db) ? static_cast<float>(std::max(db, static_cast<double>(floorDb))) : floorDb;
}
float magnitudeDb(double x) noexcept {
    return x > 0 ? readingDb(20 * std::log10(x)) : floorDb;
}
adi::dsp::TriggeredScope::Settings acquisition(double rate, const ScopeSettings& user) {
    adi::dsp::TriggeredScope::Settings s;
    s.columns = user.completeWindow
        ? std::min(columns,static_cast<std::size_t>(std::max(1.,std::round(user.seconds*rate)))) : columns;
    s.completeWindow=user.completeWindow;
    s.clockEdges=user.clockEdges;
    s.sampleRate = rate;
    s.trigger = static_cast<adi::dsp::TriggeredScope::Trigger>(user.trigger);
    s.columnsPerSample = static_cast<double>(s.columns) / (user.seconds * rate);
    s.internalCyclesPerSample = user.internalHz / rate;
    s.holdoffSamples = static_cast<std::uint32_t>(std::max(1., std::round(user.holdoffSeconds * rate)));
    s.threshold = user.threshold;
    s.gain = user.gain;
    s.removeDc = user.removeDc;
    return s;
}
struct SpectrumHistory {
    static int resolvedFftSize(double rate, int requested) noexcept {
        if (requested > 0) return requested;
        return 1 << std::clamp(static_cast<int>(std::lround(std::log2(rate * (4096. / 48000.)))), 5, 16);
    }
    static double upperForDemand(std::uint32_t demand) noexcept {
        return (demand & ExtendedSpectrum) ? 48000. : (demand & Spectrum) ? spectrumDisplayUpperHz : ((demand & Bars) ? 22500. : 20000.);
    }
    SpectrumHistory(double rate, const SpectrumSettings& cfg)
      : settings(cfg),
        fft(resolvedFftSize(rate, cfg.fftSize)),
        rings {std::vector<float>(static_cast<std::size_t>(fft.size())), std::vector<float>(static_cast<std::size_t>(fft.size()))},
        magnitudes {std::vector<float>(static_cast<std::size_t>(fft.bins())), std::vector<float>(static_cast<std::size_t>(fft.bins()))} {
        if (!fft.valid()) throw std::runtime_error("Spectrum plan could not be prepared");
        if (settings.averagingSeconds > 0.) {
            avgPower[0].assign(static_cast<std::size_t>(fft.bins()), 0.);
            if (settings.channels != SpectrumChannelMode::Combined)
                avgPower[1].assign(static_cast<std::size_t>(fft.bins()), 0.);
        }
    }
    SpectrumSettings settings;
    adi::dsp::Spectrum fft;
    std::array<std::vector<float>, 2> rings;
    std::array<std::vector<float>, 2> magnitudes;
    std::array<std::vector<double>, 2> avgPower;
    std::vector<float> barsScratch;
    std::size_t next = 0, filled = 0, avgCount = 0;
    double avgElapsed = 0.;
    bool hasAverage = false;
    void reset() noexcept {
        next = filled = avgCount = 0;
        avgElapsed = 0.;
        hasAverage = false;
        std::fill(avgPower[0].begin(), avgPower[0].end(), 0.);
        std::fill(avgPower[1].begin(), avgPower[1].end(), 0.);
    }
    void push(std::span<const float> left, std::span<const float> right) {
        auto remaining = left.size();
        const bool midSide = settings.channels == SpectrumChannelMode::MidSide;
        while (remaining > 0) {
            const auto n = std::min(remaining, rings[0].size() - next);
            const auto offset = left.size() - remaining;
            if (midSide) {
                for (std::size_t i = 0; i < n; ++i) {
                    const float l = left[offset + i], r = right[offset + i];
                    rings[0][next + i] = 0.5f * (l + r);
                    rings[1][next + i] = 0.5f * (l - r);
                }
            } else {
                std::copy_n(left.data() + offset, n, rings[0].data() + next);
                std::copy_n(right.data() + offset, n, rings[1].data() + next);
            }
            next += n;
            if (next == rings[0].size()) next = 0;
            remaining -= n;
        }
        filled = std::min(rings[0].size(), filled + left.size());
    }
    std::size_t binCountFor(double rate, double upperHz) const noexcept {
        const double step = fft.binHz(rate);
        return upperHz > 0. ? std::min(magnitudes[0].size(),
            static_cast<std::size_t>(std::ceil(upperHz / step)) + 2) : magnitudes[0].size();
    }
    void stepAverage(double rate, double dt, double upperHz) {
        if (filled != rings[0].size()) return;
        const auto count = binCountFor(rate, upperHz);
        for (std::size_t lane = 0; lane < 2; ++lane)
            fft.analyseRingPrefix(rings[lane], next, std::span(magnitudes[lane]).first(count));
        const double coeff = hasAverage ? -std::expm1(-dt / settings.averagingSeconds) : 1.;
        const bool split = settings.channels != SpectrumChannelMode::Combined;
        for (std::size_t i = 0; i < count; ++i) {
            const double l = magnitudes[0][i], r = magnitudes[1][i];
            if (split) {
                const double p0 = l * l, p1 = r * r;
                avgPower[0][i] = (hasAverage && i < avgCount) ? avgPower[0][i] + coeff * (p0 - avgPower[0][i]) : p0;
                avgPower[1][i] = (hasAverage && i < avgCount) ? avgPower[1][i] + coeff * (p1 - avgPower[1][i]) : p1;
            } else {
                const double p = 0.5 * (l * l + r * r);
                avgPower[0][i] = (hasAverage && i < avgCount) ? avgPower[0][i] + coeff * (p - avgPower[0][i]) : p;
            }
        }
        avgCount = std::max(avgCount, count);
        hasAverage = true;
    }
    void push(std::span<const float> left, std::span<const float> right, double rate, std::uint32_t demand) {
        if (settings.averagingSeconds <= 0.) {
            push(left, right);
            return;
        }
        const double interval = rate / 30.;
        const double upperHz = upperForDemand(demand);
        std::size_t pos = 0;
        while (pos < left.size()) {
            const auto remaining = static_cast<std::size_t>(std::max(1., std::round(interval - avgElapsed)));
            const auto n = std::min(remaining, left.size() - pos);
            push(left.subspan(pos, n), right.subspan(pos, n));
            pos += n;
            avgElapsed += static_cast<double>(n);
            if (n != remaining) continue;
            avgElapsed -= interval;
            stepAverage(rate, interval / rate, upperHz);
        }
    }
    std::span<const float> calculate(AnalysisSnapshot& view, double upperHz = 0.) {
        view.binHz = fft.binHz(view.sampleRate);
        view.spectrumChannels = settings.channels;
        if (filled != rings[0].size()) return {};
        // The two guard bins also cover fractional-bin interpolation at the upper edge.
        const auto count = binCountFor(view.sampleRate, upperHz);
        const bool split = settings.channels != SpectrumChannelMode::Combined;
        auto& result = (view.demand & Spectrum) ? view.spectrumDb : barsScratch;
        result.resize(count);
        if (split && (view.demand & Spectrum)) view.spectrumSecondaryDb.resize(count);
        else view.spectrumSecondaryDb.clear();

        if (settings.averagingSeconds > 0. && hasAverage && avgCount >= count) {
            for (std::size_t i = 0; i < count; ++i) {
                result[i] = avgPower[0][i] > 0. ? readingDb(10. * std::log10(avgPower[0][i])) : floorDb;
                if (split && (view.demand & Spectrum))
                    view.spectrumSecondaryDb[i] = avgPower[1][i] > 0. ? readingDb(10. * std::log10(avgPower[1][i])) : floorDb;
            }
            return result;
        }
        for (std::size_t lane = 0; lane < 2; ++lane) {
            const auto& ring = rings[lane];
            fft.analyseRingPrefix(ring, next, std::span(magnitudes[lane]).first(count));
        }
        for (std::size_t i = 0; i < count; ++i) {
            const double l = magnitudes[0][i], r = magnitudes[1][i];
            if (split) {
                const double p0 = l * l, p1 = r * r;
                result[i] = p0 > 0. ? readingDb(10. * std::log10(p0)) : floorDb;
                if (view.demand & Spectrum)
                    view.spectrumSecondaryDb[i] = p1 > 0. ? readingDb(10. * std::log10(p1)) : floorDb;
            } else {
                const auto power = 0.5 * (l * l + r * r);
                result[i] = power > 0. ? readingDb(10. * std::log10(power)) : floorDb;
            }
        }
        return result;
    }
};

struct SonogramHistory {
    static constexpr std::size_t capacity = 240;
    SpectrogramSettings settings;
    double lowHz = 20., highHz = 20000.;
    std::array<std::shared_ptr<const SpectrogramColumn>,capacity> ring {};
    std::array<std::size_t,SpectrogramColumn::bands+1> edges {};
    size_t next = 0, count = 0;
    double elapsed = 0;
    AnalysisSnapshot latest;
    SonogramHistory(double rate, SpectrumHistory& source, const SpectrogramSettings& cfg)
      : settings(cfg) {
        latest.sampleRate=rate;
        latest.demand=Spectrum;
        const double step=source.fft.binHz(rate);
        const double nyquist=rate*.5;
        lowHz=std::min(settings.lowHz,nyquist*.8);
        highHz=std::clamp(settings.highHz,lowHz*1.25,nyquist);
        for (size_t i=0;i<edges.size();++i)
            edges[i]=std::min(static_cast<size_t>(source.fft.bins()-1),
                static_cast<size_t>(std::lround(lowHz*std::pow(highHz/lowHz,double(i)/SpectrogramColumn::bands)/step)));
    }
    void reset() {
        ring.fill(nullptr);
        next=count=0;
        elapsed=0;
        latest.spectrumDb.clear();
    }
    void push(SpectrumHistory& source, std::span<const float> l,std::span<const float> r,std::int64_t first, std::uint32_t demand) {
        const double interval=latest.sampleRate/settings.columnsPerSecond;
        const double upperHz=std::max(highHz,(demand & ExtendedSpectrum) ? 48000. : (demand & Spectrum) ? spectrumDisplayUpperHz : ((demand & Bars) ? 22500. : 20000.));
        size_t pos=0;
        while (pos<l.size()) {
            const auto remaining=static_cast<size_t>(std::max(1.,std::round(interval-elapsed)));
            const auto n=std::min(remaining,l.size()-pos);
            source.push(l.subspan(pos,n),r.subspan(pos,n));
            pos+=n; elapsed+=double(n);
            if (n!=remaining) continue;
            elapsed-=interval;
            const auto bins=source.calculate(latest,upperHz);
            if (bins.empty()) continue;
            auto column=std::make_shared<SpectrogramColumn>();
            column->endSample=first+static_cast<std::int64_t>(pos);
            column->lowHz=static_cast<float>(lowHz);
            column->highHz=static_cast<float>(highHz);
            column->hasDb=true;
            const std::size_t lastBin=bins.size()-1;
            for (size_t b=0;b<SpectrogramColumn::bands;++b) {
                const auto firstBin=std::min(edges[b],lastBin);
                const auto stopBin=std::min(edges[b+1],lastBin);
                const auto begin=bins.begin()+static_cast<std::ptrdiff_t>(firstBin);
                const auto end=bins.begin()+static_cast<std::ptrdiff_t>(std::max(firstBin,stopBin)+1);
                const float rawDb=*std::max_element(begin,end);
                column->db[b]=rawDb;
                const auto clamped=std::clamp(rawDb,-96.f,0.f);
                column->level[b]=static_cast<std::uint8_t>(std::lround((clamped+96.f)*(255.f/96.f)));
            }
            ring[next]=std::move(column);
            next=(next+1)%capacity;
            count=std::min(count+1,capacity);
        }
    }
    void publish(AnalysisSnapshot& frame) const {
        frame.binHz=latest.binHz;
        if (frame.demand & Spectrum) frame.spectrumDb=latest.spectrumDb;
        frame.spectrogram.reserve(count);
        for (size_t i=0;i<count;++i) frame.spectrogram.push_back(ring[(next+capacity-count+i)%capacity]);
    }
};

struct BarsHistory {
    explicit BarsHistory(double rate) {
        if (!meter.prepare({rate, .3, 1., .12, 1.e-8}))
            throw std::runtime_error("Third-octave meter could not be prepared");
        held.fill(floorDb);
    }
    adi::dsp::StereoEnvelopeMeter meter;
    adi::dsp::PeriodScopeCapture period;
    std::array<float, 30> held;
    std::optional<std::int64_t> publishedAt;
    void reset() {
        meter.reset();
        period.reset();
        held.fill(floorDb);
        publishedAt.reset();
    }
    void copyTo(AnalysisSnapshot& view, std::span<const float> bins) {
        auto& f = view.bars;
        const auto levels = meter.reading();
        f.meterDb = {magnitudeDb(levels.sineReferencedRms[0]), magnitudeDb(levels.peak[0]),
                     magnitudeDb(levels.peak[1]), magnitudeDb(levels.sineReferencedRms[1])};
        for (std::size_t i = 0; i < f.meterDb.size(); ++i)
            f.meterOver[i] = f.meterDb[i] >= -.05f;
        if (!bins.empty()) {
            // In a band narrower than one FFT bin the two boundary values
            // still exist on the interpolated spectrum.
            const auto edge = static_cast<double>(bins.size()-1);
            auto at = [&](double x) {
                x = std::clamp(x, 0., edge);
                const auto lo = static_cast<std::size_t>(x);
                const auto hi = std::min(lo+1, bins.size()-1);
                return std::lerp(bins[lo], bins[hi], static_cast<float>(x-static_cast<double>(lo)));
            };
            const double elapsed = publishedAt
                ? (static_cast<double>(view.endSample)-static_cast<double>(*publishedAt))/view.sampleRate : 0.;
            constexpr double halfBand = 1.122462048309373; // sixth of an octave
            for (std::size_t i = 0; i < thirdOctaveHz.size(); ++i) {
                const auto bin = thirdOctaveHz[i] / view.binHz;
                const auto lo = bin / halfBand, hi = std::min(bin * halfBand, edge);
                float top = floorDb;
                if (lo <= hi) {
                    top = std::max(at(lo),at(hi));
                    for (auto j = static_cast<std::size_t>(std::ceil(lo)); j <= static_cast<std::size_t>(hi); ++j)
                        top = std::max(top, bins[j]);
                }
                f.db[i] = top;
                held[i] = std::max(top, held[i] - static_cast<float>(24.*elapsed));
            }
            f.heldDb = held;
            publishedAt = view.endSample;
        }
        std::array<float, adi::dsp::kPeriodScopeSize> capture;
        if (!period.copy(capture)) return;
        const auto reading = adi::dsp::measurePeriodScope(capture);
        if (reading.lag <= 0.) return;
        f.pitchHz = static_cast<float>(adi::dsp::kPeriodScopeSampleRate / reading.lag);
        constexpr std::size_t cycleSamples = 128;
        f.cycle.resize(cycleSamples);
        for (std::size_t i = 0; i < cycleSamples; ++i) {
            const auto pos = std::min(reading.start + reading.lag * static_cast<double>(i)/(cycleSamples-1),
                                       static_cast<double>(capture.size()-1));
            const auto j = static_cast<std::size_t>(pos);
            f.cycle[i] = std::lerp(capture[j], capture[std::min(j+1,capture.size()-1)],
                                   static_cast<float>(pos-static_cast<double>(j)));
        }
    }
};
struct LoudnessTimeline {
    std::array<LoudnessPoint,600> values {};
    std::size_t next = 0, count = 0;
    std::int64_t elapsed = 0, intervals = 0;
    void reset() noexcept { next = count = 0; elapsed = intervals = 0; }
    void feed(adi::dsp::LoudnessMeter& meter, std::span<const float> left, std::span<const float> right,
              std::int64_t first, double rate) noexcept {
        for (std::size_t pos = 0; pos < left.size();) {
            const auto due = static_cast<std::int64_t>(std::llround((static_cast<double>(intervals)+1.)*rate/10.));
            const auto n = std::min(left.size()-pos, static_cast<std::size_t>(due-elapsed));
            const float* pair[] = {left.data()+pos, right.data()+pos};
            meter.process(pair, static_cast<int>(n));
            pos += n;
            elapsed += static_cast<std::int64_t>(n);
            if (elapsed != due) continue;
            ++intervals;
            const auto r = meter.readings();
            values[next] = {first + static_cast<std::int64_t>(pos), readingDb(r.momentary), readingDb(r.shortTerm)};
            next = (next+1) % values.size();
            count = std::min(count+1, values.size());
        }
    }
    void copyTo(std::vector<LoudnessPoint>& points) const {
        points.reserve(count);
        const auto begin = (next+values.size()-count) % values.size();
        for (std::size_t i=0; i<count; ++i) points.push_back(values[(begin+i) % values.size()]);
    }
};
}

// Every visible meter shares its unweighted peak and stereo observations. Distinct
// weighting curves need only their two filter histories and two power envelopes.
namespace {
class WeightedLevels {
public:
    WeightedLevels(double rate, adi::dsp::StereoMeterWeighting::Weighting weighting)
        : step(-std::expm1(-1. / (.5*rate))) {
        if (!filter.prepare(rate,weighting,adi::dsp::StereoMeterWeighting::Purpose::Audition))
            throw std::runtime_error("Level weighting could not be prepared");
    }
    void reset() noexcept { history={}; power={}; }
    void process(std::span<const float> left, std::span<const float> right) noexcept {
        for (std::size_t i=0; i<left.size(); ++i) {
            const double l=filter.process(left[i],history[0]);
            const double r=filter.process(right[i],history[1]);
            power[0]+=step*(l*l-power[0]);
            power[1]+=step*(r*r-power[1]);
        }
    }
    std::array<float,2> read() const noexcept {
        return {magnitudeDb(std::sqrt(2.*power[0])),magnitudeDb(std::sqrt(2.*power[1]))};
    }
private:
    adi::dsp::StereoMeterWeighting filter;
    std::array<adi::dsp::StereoMeterWeighting::History,2> history{};
    const double step;
    std::array<double,2> power{};
};

class StereoLevels {
public:
    explicit StereoLevels(double rate)
        : rmsStep(-std::expm1(-1./(.5*rate))), peakDecay(std::exp(-1./(.6*rate))),
          dynamicStep(-std::expm1(-1./(.4*rate))), correlationStep(-std::expm1(-1./(.08*rate))),
          balanceStep(-std::expm1(-1./(3.*rate))), holdSamples(static_cast<int>(2.*rate)) {}
    void reset() noexcept { lanes={}; crossPower=0.; }
    void process(std::span<const float> left, std::span<const float> right) noexcept {
        for (std::size_t i=0; i<left.size(); ++i) {
            const double l=left[i], r=right[i];
            crossPower+=correlationStep*(l*r-crossPower);
            update(lanes[0],l);
            update(lanes[1],r);
        }
    }
    void publish(AnalysisSnapshot& view) const noexcept {
        for (std::size_t i=0; i<lanes.size(); ++i) {
            const auto& lane=lanes[i];
            view.peakDb[i]=magnitudeDb(lane.peak);
            view.maximumPeakDb[i]=magnitudeDb(lane.maximum);
            view.heldPeakDb[i]=magnitudeDb(lane.held);
            view.rmsDb[i]=magnitudeDb(std::sqrt(2.*lane.power));
            view.dynamicDb[i]=lane.dynamic>0. ? static_cast<float>(-10.*std::log10(2.*lane.dynamic)) : 0.f;
        }
        if(lanes[0].correlation>1.e-16 && lanes[1].correlation>1.e-16)
            view.correlation=static_cast<float>(std::clamp(crossPower/std::sqrt(lanes[0].correlation*lanes[1].correlation),-1.,1.));
        view.balanceDb=static_cast<float>(10.*std::log10((lanes[1].balance+1.e-10)/(lanes[0].balance+1.e-10)));
    }
private:
    struct Lane {
        double peak{},maximum{},held{},power{},dynamic{},correlation{},balance{};
        int hold{};
    };
    void update(Lane& lane,double sample) noexcept {
        const double magnitude=std::abs(sample), square=sample*sample;
        lane.maximum=std::max(lane.maximum,magnitude);
        lane.peak=std::max(magnitude,lane.peak*peakDecay);
        if (magnitude>=lane.held) {lane.held=magnitude;lane.hold=holdSamples;}
        else if (lane.hold>0) --lane.hold;
        else lane.held=std::max(magnitude,lane.held*peakDecay);
        lane.power+=rmsStep*(square-lane.power);
        const double peakPower=lane.peak*lane.peak;
        const double ratio=peakPower>0. ? std::min(.5,lane.power/peakPower) : .5;
        lane.dynamic+=dynamicStep*(ratio-lane.dynamic);
        lane.correlation+=correlationStep*(square-lane.correlation);
        lane.balance+=balanceStep*(square-lane.balance);
    }
    const double rmsStep,peakDecay,dynamicStep,correlationStep,balanceStep;
    const int holdSamples;
    std::array<Lane,2> lanes{};
    double crossPower{};
};
}

struct AnalysisEngine::Impl {
    double rate = 0;
    std::uint32_t demand = 0;
    ScopeSettings scopeSettings;
    SpectrumSettings spectrumSettings;
    SpectrogramSettings spectrogramSettings;
    std::optional<std::int64_t> start;
    std::int64_t end = 0, scopeBase = 0, scopeSequence = 0;
    std::uint64_t epoch = 0;
    bool dirty = false;
    std::unique_ptr<SpectrumHistory> spectrum;
    std::unique_ptr<SonogramHistory> sonogram;
    std::unique_ptr<adi::dsp::TriggeredScope> scope,scopeRight;
    std::unique_ptr<PhraseCapture> phrase;
    std::unique_ptr<StereoLevels> meter;
    std::array<std::unique_ptr<WeightedLevels>,3> weightedMeters;
    bool hasWeightedMeter{};
    std::unique_ptr<adi::dsp::LoudnessMeter> loudness;
    std::unique_ptr<BarsHistory> bars;
    std::unique_ptr<adi::dsp::ColourWaveformCapture> waveform;
    std::unique_ptr<LoudnessTimeline> loudnessTimeline;
    std::int64_t waveBase = 0, waveSequence = 0;
    std::array<PhasePoint, columns> phase {};
    std::size_t phaseNext = 0, phaseCount = 0;
    double phaseClock = 0;
    void reset() {
        start.reset();
        if (spectrum) spectrum->reset();
        if (sonogram) sonogram->reset();
        if (scope) scope->reset();
        if (scopeRight) scopeRight->reset();
        if (phrase) phrase->reset();
        if (meter) meter->reset();
        for (auto& weighted : weightedMeters) if (weighted) weighted->reset();
        if (loudness) loudness->reset();
        if (bars) bars->reset();
        if (waveform) waveform->reset();
        if (loudnessTimeline) loudnessTimeline->reset();
        phaseNext = phaseCount = 0;
        phaseClock = 0;
        scopeSequence = waveSequence = 0;
    }
    void configure(std::uint32_t requested) {
        if (rate > 0) {
            if ((requested & (Spectrum | Bars | Spectrogram)) && !spectrum) spectrum = std::make_unique<SpectrumHistory>(rate, spectrumSettings);
            if ((requested & Spectrogram) && !sonogram) sonogram = std::make_unique<SonogramHistory>(rate,*spectrum,spectrogramSettings);
            if ((requested & Bars) && !bars) bars = std::make_unique<BarsHistory>(rate);
            if ((requested & Scope) && !scope) {
                auto next = std::make_unique<adi::dsp::TriggeredScope>();
                if (!next->prepare(acquisition(rate, scopeSettings))) throw std::runtime_error("Scope could not be prepared");
                scopeBase = end;
                scopeSequence = 0;
                scope = std::move(next);
            }
            if ((requested & Scope) && scopeIsPair(scopeSettings.channel) && !scopeRight) {
                auto next=std::make_unique<adi::dsp::TriggeredScope>();
                if (!next->prepare(acquisition(rate,scopeSettings))) throw std::runtime_error("Right scope could not be prepared");
                scopeRight=std::move(next);
            }
            if ((requested & (Levels | Phase)) && !meter) meter=std::make_unique<StereoLevels>(rate);
            if ((requested & Waveform) && !waveform) {
                auto next = std::make_unique<adi::dsp::ColourWaveformCapture>();
                if (!next->prepare(rate)) throw std::runtime_error("Colour waveform could not be prepared");
                waveBase = end;
                waveSequence = 0;
                waveform = std::move(next);
            }
            if ((requested & LoudnessHistory) && !loudnessTimeline) loudnessTimeline = std::make_unique<LoudnessTimeline>();
            if ((requested & (Loudness | LoudnessHistory)) && !loudness) {
                auto next = std::make_unique<adi::dsp::LoudnessMeter>();
                constexpr std::array<double, 2> weights {1, 1};
                next->prepare(rate, weights);
                loudness = std::move(next);
            }
        }
        hasWeightedMeter = false;
        for (std::size_t i=0; i<weightedMeters.size(); ++i) {
            auto& weighted = weightedMeters[i];
            if ((requested & (unsigned(MeterA) << i)) != 0 && rate > 0) {
                if (!weighted) weighted = std::make_unique<WeightedLevels>(rate,
                    static_cast<adi::dsp::StereoMeterWeighting::Weighting>(i+1));
                hasWeightedMeter = true;
            } else weighted.reset();
        }
        if (!(requested & (Spectrum | Bars | Spectrogram))) spectrum.reset();
        if (!(requested & Spectrogram)) sonogram.reset();
        if (!(requested & Bars)) bars.reset();
        if (!(requested & Scope)) scope.reset();
        if (scope && scopeSettings.phrase && phraseWindowCanContainBurst(scopeSettings.seconds)) {
            if (!phrase) phrase=std::make_unique<PhraseCapture>();
        } else phrase.reset();
        if (!(requested & Scope) || !scopeIsPair(scopeSettings.channel)) scopeRight.reset();
        if (!(requested & (Levels | Phase))) meter.reset();
        if (!(requested & (Loudness | LoudnessHistory))) loudness.reset();
        if (!(requested & Waveform)) waveform.reset();
        if (!(requested & LoudnessHistory)) loudnessTimeline.reset();
        if (!(requested & Phase)) { phaseNext = phaseCount = 0; phaseClock = 0; }
        if (!requested) reset();
        demand = requested;
        dirty = true;
    }
};

AnalysisEngine::AnalysisEngine() : impl(std::make_unique<Impl>()), frame(std::make_shared<AnalysisSnapshot>()) {}
AnalysisEngine::~AnalysisEngine() = default;
bool AnalysisEngine::prepare(double rate) {
    if (!std::isfinite(rate) || rate <= 8000 || rate > 768000) return false;
    auto candidate = std::make_unique<Impl>();
    candidate->rate = rate;
    candidate->scopeSettings = impl->scopeSettings;
    candidate->spectrumSettings = impl->spectrumSettings;
    candidate->spectrogramSettings = impl->spectrogramSettings;
    candidate->configure(impl->demand);
    impl = std::move(candidate);
    publish();
    return true;
}
void AnalysisEngine::setDemand(std::uint32_t requested) {
    requested &= all;
    if (requested == impl->demand) return;
    impl->configure(requested);
    publish();
}
bool AnalysisEngine::setScope(const ScopeSettings& settings) {
    const double activeRate=impl->rate ? impl->rate : 48000.;
    const double minimumSeconds=settings.completeWindow ? 2./activeRate : .002;
    if (!std::isfinite(settings.seconds) || settings.seconds < minimumSeconds || settings.seconds > (settings.completeWindow ? 65536. : 1.) ||
        !std::isfinite(settings.holdoffSeconds) || settings.holdoffSeconds < 0 || settings.holdoffSeconds > 1 ||
        !std::isfinite(settings.internalHz) || settings.internalHz < 0 || settings.internalHz > 8000 ||
        !adi::dsp::TriggeredScope::validSettings(acquisition(activeRate,settings))) return false;
    if (settings == impl->scopeSettings) return true;
    if (impl->scope && !impl->scope->prepare(acquisition(impl->rate, settings))) return false;
    if (impl->scopeRight && !impl->scopeRight->prepare(acquisition(impl->rate,settings))) return false;
    if (impl->phrase) impl->phrase->reset();
    impl->scopeSettings = settings;
    impl->configure(impl->demand);
    impl->scopeBase = impl->end;
    impl->scopeSequence = 0;
    impl->dirty = true;
    publish();
    return true;
}
void AnalysisEngine::setScopeChannel(ScopeChannel channel) {
    if (impl->scopeSettings.channel==channel) return;
    auto settings=impl->scopeSettings;
    settings.channel=channel;
    setScope(settings);
}
bool AnalysisEngine::setSpectrum(const SpectrumSettings& settings) {
    const bool validFft = settings.fftSize == 0
        || (settings.fftSize >= 1024 && settings.fftSize <= 65536
            && std::has_single_bit(static_cast<unsigned>(settings.fftSize)));
    const bool validAvg = std::isfinite(settings.averagingSeconds)
        && settings.averagingSeconds >= 0. && settings.averagingSeconds <= 10.;
    const bool validMode = settings.channels <= SpectrumChannelMode::MidSide;
    if (!validFft || !validAvg || !validMode) return false;
    if (settings == impl->spectrumSettings) return true;
    impl->spectrumSettings = settings;
    impl->spectrum.reset();
    impl->sonogram.reset();
    impl->configure(impl->demand);
    publish();
    return true;
}
bool AnalysisEngine::setSpectrogram(const SpectrogramSettings& settings) {
    const bool validFreq = std::isfinite(settings.lowHz) && std::isfinite(settings.highHz)
        && settings.lowHz >= 5. && settings.lowHz <= 10000.
        && settings.highHz >= 100. && settings.highHz <= 48000.
        && settings.highHz >= settings.lowHz * 1.25;
    const bool validSpeed = std::isfinite(settings.columnsPerSecond)
        && settings.columnsPerSecond >= 5. && settings.columnsPerSecond <= 120.;
    if (!validFreq || !validSpeed) return false;
    if (settings == impl->spectrogramSettings) return true;
    impl->spectrogramSettings = settings;
    impl->sonogram.reset();
    impl->configure(impl->demand);
    publish();
    return true;
}
void AnalysisEngine::process(std::span<const float> left, std::span<const float> right,
                             std::int64_t first, std::uint64_t epoch,std::span<const float> scopeTrigger) {
    auto& s = *impl;
    if ((!scopeTrigger.empty() && scopeTrigger.size()!=left.size()) || !s.demand || !s.rate || left.empty() || (!right.empty() && right.size() != left.size()) ||
        left.size() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return;
    const auto frames = static_cast<std::int64_t>(left.size());
    if (first > std::numeric_limits<std::int64_t>::max() - frames) return;
    if (!s.start || s.end != first || s.epoch != epoch ||
        std::max(s.scopeSequence,s.waveSequence) > std::numeric_limits<std::int64_t>::max() - frames) {
        s.reset();
        s.start = first;
        s.scopeBase = s.waveBase = first;
        s.epoch = epoch;
    }
    if (right.empty()) right = left;
    [[maybe_unused]] adi::mix::filters::FlushDenormals flush;
    std::array<float, chunkSize> cleanLeft, cleanRight;
    for (std::size_t pos = 0; pos < left.size();) {
        const auto n = std::min(chunkSize, left.size() - pos);
        const auto l = analysisSamples(left.subspan(pos,n), cleanLeft);
        const auto r = left.data() == right.data() ? l : analysisSamples(right.subspan(pos,n), cleanRight);
        if (s.sonogram) s.sonogram->push(*s.spectrum,l,r,first+static_cast<std::int64_t>(pos),s.demand);
        else if (s.spectrum) s.spectrum->push(l, r, s.rate, s.demand);
        if (s.scope) {
            std::array<float,chunkSize> folded,foldedRight;
            std::span<const float> projected,second=r;
            if (s.scopeSettings.channel==ScopeChannel::MidSide) {
                // Both inputs have already been made finite and bounded above.
                for (std::size_t i=0;i<n;++i) {
                    folded[i]=(l[i]+r[i])*.5f;
                    foldedRight[i]=(l[i]-r[i])*.5f;
                }
                projected={folded.data(),n}; second={foldedRight.data(),n};
            } else projected=scopeProjection(l,r,s.scopeSettings.channel,false,folded);
            if (!scopeTrigger.empty()) {
                std::array<float,chunkSize> cleanTrigger;
                const auto edge = scopeTrigger.data() == left.data() ? l
                                : scopeTrigger.data() == right.data() ? r
                                : analysisSamples(scopeTrigger.subspan(pos,n), cleanTrigger);
                s.scope->processWithTrigger(projected,edge,s.scopeSequence);
                if (s.scopeRight) s.scopeRight->processWithTrigger(second,edge,s.scopeSequence);
            } else {
                s.scope->processTrustedFinite(projected,s.scopeSequence);
                if (s.scopeRight) {
                    if (s.scopeSettings.completeWindow && s.scopeSettings.trigger!=ScopeTrigger::Free)
                        s.scopeRight->processWithTrigger(second,projected,s.scopeSequence);
                    else s.scopeRight->processTrustedFinite(second,s.scopeSequence);
                }
            }
            if (s.phrase) {
                const auto stereo=s.scopeSettings.channel==ScopeChannel::Stereo;
                s.phrase->append(s.rate,s.scopeSettings.seconds,s.scopeSequence,
                                s.scope->current().triggerSequence,projected,stereo?r:std::span<const float>{});
            }
            s.scopeSequence+=static_cast<std::int64_t>(n);
        }
        if (s.meter) s.meter->process(l, r);
        if (s.hasWeightedMeter) for (auto& weighted : s.weightedMeters)
            if (weighted) weighted->process(l,r);
        if (s.waveform) {
            s.waveform->feed(l, r, s.waveSequence);
            s.waveSequence += static_cast<std::int64_t>(n);
        }
        if (s.loudnessTimeline) {
            s.loudnessTimeline->feed(*s.loudness,l,r,first+static_cast<std::int64_t>(pos),s.rate);
        } else if (s.loudness) {
            const float* pair[] = {l.data(), r.data()};
            s.loudness->process(pair, static_cast<int>(n));
        }
        if (s.bars) {
            s.bars->meter.process(l,r);
            s.bars->period.feed(l,r,s.rate);
        }
        if (s.demand & Phase) {
            for (std::size_t i = 0; i < n; ++i) {
                s.phaseClock += 8000.;
                if (s.phaseClock < s.rate) continue;
                s.phaseClock -= s.rate;
                s.phase[s.phaseNext] = {l[i], r[i]};
                s.phaseNext = (s.phaseNext + 1) % columns;
                s.phaseCount = std::min(s.phaseCount + 1, columns);
            }
        }
        pos += n;
    }
    s.end = first + frames;
    s.dirty = true;
}
void AnalysisEngine::publish() {
    auto& s = *impl;
    if (!s.dirty) return;
    auto view = std::make_shared<AnalysisSnapshot>();
    view->sampleRate = s.rate;
    view->epoch = s.epoch;
    view->demand = s.demand;
    view->firstSample = s.start.value_or(0);
    view->endSample = s.start ? s.end : 0;
    if (s.sonogram) {
        s.sonogram->publish(*view);
        if (s.bars) s.bars->copyTo(*view,s.sonogram->latest.spectrumDb);
    } else if (s.spectrum) {
        const auto bins = s.spectrum->calculate(*view,(s.demand & ExtendedSpectrum) ? 48000. : (s.demand & Spectrum) ? spectrumDisplayUpperHz : 22500.);
        if (s.bars) s.bars->copyTo(*view, bins);
    }
    if (s.waveform) {
        const auto reading = s.waveform->reading();
        view->waveform.reserve(reading.size);
        for (std::size_t i=0; i<reading.size; ++i)
            view->waveform.push_back({reading.columns[i].envelope, reading.columns[i].bands});
        view->waveformEndSample = s.waveBase + reading.endSequence;
    }
    if (s.loudnessTimeline) s.loudnessTimeline->copyTo(view->loudnessHistory);
    const auto copyScope=[&](const auto& capture,auto& columnsOut) {
        const auto triggered=s.scopeSettings.completeWindow && s.scopeSettings.trigger!=ScopeTrigger::Free;
        const auto visible=[&](const auto& sweep) {
            return triggered && sweep.triggerSequence<0 ? sweep.columns.first(0) : sweep.columns;
        };
        const auto current=visible(capture.current());
        const auto previous=visible(capture.previous());
        // Publish one contiguous sweep; switch to its successor when complete.
        const auto selected = previous.size() > current.size() ? previous : current;
        const auto append=[&](const auto& c) {
            columnsOut.push_back({std::min(c.first,c.second),std::max(c.first,c.second),
                                  s.scopeBase+c.firstSequence,s.scopeBase+c.lastSequence});
        };
        const auto capturedWidth=capture.settings()->columns;
        if (capturedWidth==columns) {
            columnsOut.reserve(selected.size());
            for (const auto& c:selected) append(c);
        } else {
            // At short time bases a sample can span several display columns.
            // Repeating its measured range keeps cursor times and frozen zoom exact.
            const auto displayCount=(selected.size()*columns+capturedWidth-1)/capturedWidth;
            columnsOut.reserve(displayCount);
            for (std::size_t i=0;i<displayCount;++i) append(selected[i*capturedWidth/columns]);
        }
    };
    if (s.scope) {
        copyScope(*s.scope,view->scope);
        const auto current=s.scope->current();
        if (!current.columns.empty()) view->pendingScopeStart=s.scopeBase+current.columns.front().firstSequence;
    }
    if (s.phrase && !view->scope.empty())
        view->phraseFrame=s.phrase->forWindow(view->scope.front().firstSample-s.scopeBase,
                                            view->scope.back().lastSample-s.scopeBase+1);
    else if (s.scopeSettings.phrase && view->scope.size()==columns)
        view->frozenPhrase.emplace();
    if (s.scopeRight) {
        copyScope(*s.scopeRight,view->scopeRight);
        view->scopeMidSide=s.scopeSettings.channel==ScopeChannel::MidSide;
    }
    if (s.meter) s.meter->publish(*view);
    for (std::size_t i=0; i<s.weightedMeters.size(); ++i)
        if (s.weightedMeters[i]) view->weightedRmsDb[i] = s.weightedMeters[i]->read();
    if (s.demand & Phase) {
        view->phase.reserve(s.phaseCount);
        const auto begin = (s.phaseNext + columns - s.phaseCount) % columns;
        for (std::size_t i = 0; i < s.phaseCount; ++i) view->phase.push_back(s.phase[(begin+i) % columns]);
    }
    if (s.loudness) {
        auto r = s.loudness->readings();
        view->momentaryLufs = readingDb(r.momentary); view->shortTermLufs = readingDb(r.shortTerm);
        view->integratedLufs = readingDb(r.integrated); view->truePeakDb = readingDb(r.truePeak);
        view->loudnessRange = r.rangeValid ? static_cast<float>(r.range) : floorDb;
    }
    frame.store(std::move(view), std::memory_order_release);
    s.dirty = false;
}
std::shared_ptr<const AnalysisSnapshot> AnalysisEngine::snapshot() const noexcept {
    return frame.load(std::memory_order_acquire);
}
}
