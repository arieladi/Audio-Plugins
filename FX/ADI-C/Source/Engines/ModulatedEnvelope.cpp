// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ModulatedEnvelope.h"
#include "ModulatedTransfer.h"
#include "../adi/mix/filters/ProcessingRate.hpp"
#include "EnvelopeMath.h"
#include "../adi/mix/filters/FiniteInput.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace adic {
namespace {
template <std::size_t Count>
float interpolate(float x, const std::array<float, Count>& xs, const std::array<float, Count>& ys) noexcept {
    const auto upper = std::lower_bound(xs.begin(), xs.end(), x);
    if (upper == xs.begin()) return ys.front();
    if (upper == xs.end()) return ys.back();
    const auto i = static_cast<std::size_t>(upper - xs.begin());
    return (x - xs[i - 1]) / (xs[i] - xs[i - 1]) * (ys[i] - ys[i - 1]) + ys[i - 1];
}
bool lowpass(double sampleRate, bool firstOrder, adi::mix::filters::Coefficients& coefficients) noexcept {
    constexpr double pi = std::numbers::pi;
    const float hz = static_cast<float>(std::exp((firstOrder ? 7.672354698181152 : 12.64018726348877) * std::numbers::ln2));
    const double w = static_cast<float>((hz + hz) * pi / sampleRate);
    const float damping = .7071067690849304f / (.12f * .7071067690849304f);
    adi::mix::filters::MatchRequest req;
    req.numerator = {0.,0.,1.};
    req.denominator = firstOrder ? std::array{0.,1.,1.} : std::array{1.,static_cast<double>(static_cast<float>(std::numbers::sqrt2 * damping)),1.};
    req.angularFrequency = w;
    req.highReference = pi;
    req.points = firstOrder ? std::array{.9*pi,.0045*pi,.09*pi} : std::array{w,.25*w,.5*w};
    return adi::mix::filters::design(req, coefficients) == adi::mix::filters::Status::Ok;
}
}
ModulatedEnvelope::Seeds ModulatedEnvelope::makeSeeds(std::uint32_t instanceSeed, unsigned channel) noexcept {
    // Expand a project seed without borrowing the process-wide RNG.
    std::uint32_t state = instanceSeed ^ (0x85ebca6bU * (channel + 1));
    auto advance = [&state] {
        state += 0x9e3779b9U;
        auto n = state;
        n = (n ^ (n >> 16U)) * 0x21f0aaadU;
        n = (n ^ (n >> 15U)) * 0x735a2d97U;
        return n ^ (n >> 15U);
    };
    Seeds result{};
    for (auto& v : result) {
        v.bits = 1U + advance() % 0xFFFFFFU;
        v.phase = 1. + static_cast<double>(advance()) / 4294967296.;
    }
    return result;
}
bool ModulatedEnvelope::prepare(double sampleRate, Seeds initial, int rateMultiplier) noexcept {
    if (!adi::mix::filters::validProcessingRate(sampleRate, rateMultiplier)) return false;
    for (const auto& v : initial)
        if (!v.bits || v.bits > 0xffffffU || !(v.phase >= 1. && v.phase < 2.)) return false;
    DetectorFilterPair::Coefficients slow, fast;
    if (!lowpass(sampleRate, true, slow) || !lowpass(sampleRate, false, fast) || !keyFilters.setCoefficients(slow, fast)) return false;
    fs = static_cast<float>(sampleRate);
    table = &EnvelopeExponent::prepare();
    constexpr std::array depths{.011f,.008f}, cycleRates{7.822359085083008f,9.058755874633789f};
    for (std::size_t i = 0; i < lfos.size(); ++i) {
        lfos[i].initial = initial[i];
        lfos[i].depth = depths[i];
        lfos[i].speed = cycleRates[i] / fs;
    }
    reset();
    return true;
}
void ModulatedEnvelope::reset() noexcept {
    keyFilters.reset();
    for (auto& lfo : lfos) lfo.reset();
    level = 0.;
    lastReleaseCount = 0.f;
    lastReleaseCoefficient = 0.f;
    slewLevel = 0.f;
    started = false;
    for (auto* control : {&thresholdControl, &ratioControl, &rangeControl, &kneeControl, &attackControl,
                          &releaseControl, &shapeControl, &curveControl, &slewAttackControl, &slewReleaseControl, &mix})
        control->set(control->target, 1.f, fs, true);
    movingTransfer = movingTimes = 0;
    advanceTransfer();
    advanceTimes();
}
void ModulatedEnvelope::reseed(std::uint32_t instanceSeed, unsigned channel) noexcept {
    const auto seeds = makeSeeds(instanceSeed, channel);
    for (std::size_t i = 0; i < lfos.size(); ++i) lfos[i].initial = seeds[i];
    reset();
}
bool ModulatedEnvelope::configure(float thresholdDb, float ratio, float extent, float a, float r, float width) noexcept {
    if (!(fs > 0.f && thresholdDb >= -60.f && thresholdDb <= 0.f && ratio >= 1.f && ratio <= 100.f &&
          extent >= 0.f && extent <= 60.f && width >= 0.f && width <= 72.f && a >= 0.f && a <= 1.f && r >= 0.f && r <= 1.f)) return false;
    thresholdControl.set(thresholdDb, 61.f, fs, !started);
    ratioControl.setFixed150ms(ratio, fs, !started);
    rangeControl.setFixed150ms(extent, fs, !started);
    kneeControl.setFixed150ms(width, fs, !started);
    movingTransfer = std::max({thresholdControl.remaining(), ratioControl.remaining(), rangeControl.remaining(), kneeControl.remaining()});
    if (movingTransfer) ++movingTransfer;
    else advanceTransfer();
    const float aSeconds = static_cast<float>(((a * a) * a) * .249200001358986 + .0007999999797903);
    const float rSeconds = static_cast<float>(std::abs(std::tan(static_cast<double>(r*r) * 1.20000004768372)) * .9680610271025669 + .00999999977648258);
    adaptiveSeconds = static_cast<float>(static_cast<double>(r*r) * 2.049379127722207 + .09053482006606829);
    constexpr std::array shapeX{0.f,.2f,.25f,.28029346466064453f,.32f,.33f,.34f,.35f,.39f,.41f,.42f,.43f,.5f,.6f,1.f};
    constexpr std::array shapeY{1.f,1.f,1.f,1.0502967834472656f,1.175126075744629f,1.2235937118530273f,1.3132143020629883f,1.5304069519042969f,1.8271598815917969f,1.9451313018798828f,2.002743721008301f,2.17f,2.014f,1.784f,1.1f};
    constexpr std::array curveX{0.f,.2f,.25f,.2716054916381836f,.3228168487548828f,.3342475891113281f,.34f,.35f,.37f,.38f,.43f,.5f,.6f,1.f};
    constexpr std::array curveY{0.f,0.f,0.f,-.0008f,-.0012f,-.0022869110107421875f,-.003658294677734375f,-.008230209350585938f,-.010517120361328125f,-.014174461364746094f,-.032f,-.04f,-.053f,-.078f};
    attackControl.setFixed150ms(aSeconds, fs, !started);
    releaseControl.setFixed150ms(rSeconds, fs, !started);
    shapeControl.setFixed150ms(interpolate(a,shapeX,shapeY), fs, !started);
    curveControl.setFixed150ms(interpolate(a,curveX,curveY), fs, !started);
    const float slewAttack = interpolate(aSeconds,std::array{0.f,.02f,.2f,1.f},std::array{.08f,.15f,.32f,1.f});
    const float slewRelease = interpolate(rSeconds,std::array{0.f,.9f,2.f,3.f},std::array{.38f,1.4f,2.8f,4.2f});
    slewAttackControl.setFixed150ms(slewAttack, fs, !started);
    slewReleaseControl.setFixed150ms(slewRelease, fs, !started);
    movingTimes = std::max({attackControl.remaining(), releaseControl.remaining(), shapeControl.remaining(),
                            curveControl.remaining(), slewAttackControl.remaining(), slewReleaseControl.remaining()});
    if (movingTimes) ++movingTimes;
    else advanceTimes();
    return true;
}
void ModulatedEnvelope::advanceTransfer() noexcept {
    threshold = thresholdControl.next();
    range = rangeControl.next();
    knee = kneeControl.next();
    const float activeRatio = ratioControl.next();
    slope = activeRatio >= 99.9999f ? 1.f : 1.f - 1.f / activeRatio;
}
void ModulatedEnvelope::advanceTimes() noexcept {
    attack = attackControl.next();
    release = releaseControl.next();
    attackShape = shapeControl.next();
    attackCurve = curveControl.next();
    slewRise = 1.f / std::max(fs * slewAttackControl.next(), .1f);
    slewFall = -1.f / std::max(fs * slewReleaseControl.next(), .1f);
}
std::array<float, 2> ModulatedEnvelope::filterKey(float keySample) noexcept {
    started = true;
    if (movingTransfer) { advanceTransfer(); --movingTransfer; }
    if (movingTimes) { advanceTimes(); --movingTimes; }
    const float input = adi::mix::filters::finiteInput(keySample);
    const float fastMod = lfos[0].next() * .1f + .09000000357627869f;
    const float slowMod = lfos[1].next() * .015089035034179688f + .020347507670521736f;
    const auto filtered = keyFilters.process(input, std::min(0.f, input) * fastMod + input * .9100000262260437f);
    return {std::max(0.f, filtered[0]) * slowMod + input * .9794235229492188f, filtered[1]};
}
float ModulatedEnvelope::advanceEnvelope(float envelopeTarget, float slewTarget) noexcept {
    const float error = envelopeTarget - static_cast<float>(level);
    const bool growing = error > 0.f;
    float seconds = growing ? attack : release;
    if (!growing && autoRelease)
        seconds = static_cast<float>(adaptiveSeconds / (1. + std::sqrt(level)));
    const float change = (std::abs(error) * seconds) * .1f;
    float duration = (growing ? attackShape : 1.f) * (seconds - change) + change;
    if (growing && attackCurve != 0.f) duration += table->evaluate(-std::abs(error)) * attackCurve;
    const float count = std::max(duration * fs, .026165800169110298f);
    float coefficient;
    if (!growing && !autoRelease && count == lastReleaseCount) {
        coefficient = lastReleaseCoefficient;
    } else {
        coefficient = 1.f - table->evaluate(-2.3025851249694824f / count);
        if (!growing && !autoRelease) {
            lastReleaseCount = count;
            lastReleaseCoefficient = coefficient;
        }
    }
    level += static_cast<double>(coefficient * error);
    slewLevel += std::clamp(slewTarget - slewLevel,slewFall,slewRise);
    const float weight = std::clamp(slewLevel * .0397796630859375f + .8999999761581421f,.7f,1.06f);
    return 1.f - std::max(static_cast<float>(level),slewLevel * weight);
}
float ModulatedEnvelope::rawGain(float keySample) noexcept {
    const auto sample = filterKey(keySample);
    const auto target = modulated_transfer::targets(sample[0], sample[1], threshold, knee, slope, range);
    return advanceEnvelope(target[0], target[1]);
}
std::array<float, 2> ModulatedEnvelope::rawStereoGains(ModulatedEnvelope& left, ModulatedEnvelope& right,
                                                         float leftKey, float rightKey) noexcept {
    const auto l = left.filterKey(leftKey);
    const auto r = right.filterKey(rightKey);
    // Independent key filters, modulation and feedback share only the static
    // curve. Both lanes advance their own automation before selecting it.
    if (left.threshold == right.threshold && left.knee == right.knee
        && left.slope == right.slope && left.range == right.range) {
        const auto target = modulated_transfer::fourTargets({l[0], l[1], r[0], r[1]},
            left.threshold, left.knee, left.slope, left.range);
        return {left.advanceEnvelope(target[0], target[1]), right.advanceEnvelope(target[2], target[3])};
    }
    const auto lt = modulated_transfer::targets(l[0], l[1], left.threshold, left.knee, left.slope, left.range);
    const auto rt = modulated_transfer::targets(r[0], r[1], right.threshold, right.knee, right.slope, right.range);
    return {left.advanceEnvelope(lt[0], lt[1]), right.advanceEnvelope(rt[0], rt[1])};
}
float ModulatedEnvelope::reductionDb(float keySample) noexcept {
    const float gain = rawGain(keySample);
    const float db = std::max(-180.f,envelope_math::logAmplitude(std::max(std::abs(gain),1.e-10f))*8.68588924407959f);
    return -db;
}
float ModulatedEnvelope::process(float keySample) noexcept {
    return envelope_math::amplitudeFromLog(-(reductionDb(keySample) * nextMix()) * .115129254758358f);
}
}
