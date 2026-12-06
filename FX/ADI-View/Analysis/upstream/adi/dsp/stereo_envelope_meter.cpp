// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/dsp/stereo_envelope_meter.hpp"
#include "adi/dsp/auto_gain.hpp"
#include "adi/mix/filters/FlushDenormals.hpp"
#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>

namespace adi::dsp {
namespace {
bool positiveFinite(double value) noexcept { return std::isfinite(value) && value > 0; }

double square(double value) noexcept { return value * value; }

Biquad normalized(double b0, double b1, double b2, double a0, double a1, double a2) noexcept {
    return {b0/a0, b1/a0, b2/a0, a1/a0, a2/a0};
}

// Match the continuous-time gain at Nyquist as well as the passband corner.
Biquad firstOrderHighPass(double rate, double frequency) noexcept {
    const double corner = std::numbers::pi * frequency / rate;
    const double nyquist = 1. / std::hypot(1., 2. * frequency / rate);
    const double power = square(nyquist);
    const double tangent = std::tan(corner * power / std::sqrt(2. - square(power)));
    const double damping = tangent * std::sqrt(2. / power - 1.);
    return normalized(nyquist, -nyquist, 0., 1. + damping, damping - 1., 0.);
}

Biquad secondOrderHighPass(double rate, double frequency) noexcept {
    const double corner = std::numbers::pi * frequency / rate;
    const double anchor = std::min(.325 * std::numbers::pi, corner);
    const double nyquist = 1. / (1. + square(2. * frequency / rate));
    const double damping = nyquist * (1. + square(corner / anchor));
    const double tangent = std::tan(anchor);
    return normalized(nyquist, -2.*nyquist, nyquist,
                      1. + tangent*(tangent+damping), 2.*(square(tangent)-1.), 1. + tangent*(tangent-damping));
}

Biquad weightedLowPass(double rate) noexcept {
    constexpr double frequency = 12200.;
    const double corner = std::numbers::pi * frequency / rate;
    const double nyquist = 1. / (1. + square(.5*rate/frequency));
    const double tangent = std::min(std::tan(corner * std::sqrt(1./std::sqrt(nyquist) - 1.)),
                                    corner * std::sqrt(std::sqrt(1. - square(nyquist))));
    const auto analogPower = [corner](double position) {
        return 1. / square(1. + square(std::atan(position) / corner));
    };
    const double polePower = analogPower(tangent);
    const double zeroPower = analogPower(tangent / std::sqrt(nyquist));
    const double delta = (polePower-zeroPower) / square(1.-nyquist);
    const double zeroDamping = tangent * std::sqrt((polePower+nyquist)*zeroPower / (delta*nyquist));
    const double poleDamping = tangent * std::sqrt((zeroPower+nyquist) / (delta*nyquist));
    const double t2 = square(tangent);
    return normalized(t2+nyquist+zeroDamping, 2.*(t2-nyquist), t2+nyquist-zeroDamping,
                      t2+1.+poleDamping, 2.*(t2-1.), t2+1.-poleDamping);
}

Biquad listeningShelf(double rate) noexcept {
    constexpr double frequency = 1682.;
    constexpr double gain = 1.585;
    constexpr double q = std::numbers::sqrt2 / 2.;
    const double corner = std::numbers::pi * frequency / rate;
    const auto analogPower = [](double ratio) {
        const double damping = square(ratio/q);
        return (square(1.-gain*square(ratio)) + gain*damping) / (square(1.-square(ratio)) + damping);
    };
    const double shelf = std::sqrt(analogPower(.5*rate/frequency));
    const double inverse = 1./shelf;
    const double pole = std::tan(std::min(corner,.425*std::numbers::pi));
    const double zero = pole/std::sqrt(shelf);
    const double polePower = analogPower(std::atan(pole)/corner);
    const double zeroAttenuation = 1./std::sqrt(analogPower(std::atan(zero)/corner));
    const double poleOffset = square(shelf-1.);
    const double zeroOffset = square(inverse-1.);
    // Solve the damping at both matching frequencies once at preparation.
    double zeroQ = q;
    for (int pass=0; pass<8; ++pass) {
        const double poleQ2 = 1./(shelf/square(zeroQ) + poleOffset);
        zeroQ = zeroAttenuation/std::sqrt(inverse/(poleQ2*polePower) + zeroOffset);
    }
    const double poleQ = std::sqrt(polePower/(shelf/square(zeroQ) + poleOffset));
    zeroQ = zeroAttenuation/std::sqrt(inverse/square(poleQ) + zeroOffset);
    const double pd = pole/std::clamp(poleQ,.2*q,5.*q);
    const double zd = zero/std::clamp(zeroQ,.2*q,5.*q);
    return normalized(shelf*(1.+square(zero)+zd), 2.*shelf*(square(zero)-1.), shelf*(1.+square(zero)-zd),
                      1.+square(pole)+pd, 2.*(square(pole)-1.), 1.+square(pole)-pd);
}

constexpr double referenceKShelfHz = 1681.974450955533;
Biquad referenceKShelf(double sampleRate) noexcept {
    // The reference RMS meter uses the RBJ shelf with a specified midpoint.
    // Express the shelf with the bilinear tangent, using the gain-adjusted
    // midpoint to obtain the denominator's pole frequency.
    const auto midpointGain = std::pow(10., 3.999843853973347 / 40.);
    const auto pole = std::sqrt(midpointGain) * std::tan(std::numbers::pi * referenceKShelfHz / sampleRate);
    const auto damping = pole / .7071752369554196;
    const auto square = pole * pole;
    const auto highGain = midpointGain * midpointGain;
    const auto a0 = 1. + damping + square;
    return {(highGain + midpointGain * damping + square) / a0,
            2. * (square - highGain) / a0,
            (highGain - midpointGain * damping + square) / a0,
            2. * (square - 1.) / a0,
            (1. - damping + square) / a0};
}
}

bool StereoMeterWeighting::prepare(double sampleRate, Weighting weighting, Purpose purpose) noexcept {
    if (!positiveFinite(sampleRate) || weighting < Weighting::Standard || weighting > Weighting::K ||
        (weighting != Weighting::Standard && sampleRate <= 2000.)) return false;
    std::array<Biquad, 4> filter{};
    std::size_t count = 0;
    if (weighting != Weighting::Standard) {
        const bool k = weighting == Weighting::K;
        count = 2;
        // The RMS shelf uses the specified midpoint when it fits below Nyquist.
        if (k && purpose == Purpose::Measurement && sampleRate > 2. * referenceKShelfHz) {
            filter[0] = referenceKShelf(sampleRate);
            filter[1] = AutoGain::kHighPass(sampleRate);
        } else {
            filter[0] = secondOrderHighPass(sampleRate, k ? 38.1 : 20.6);
            filter[1] = k ? listeningShelf(sampleRate) : weightedLowPass(sampleRate);
            if (weighting == Weighting::A) {
                filter[2] = firstOrderHighPass(sampleRate, 107.7);
                filter[3] = firstOrderHighPass(sampleRate, 737.9);
                count = 4;
            }
        }
        const auto z = std::polar(1., -2. * std::numbers::pi * 1000. / sampleRate);
        const auto z2 = z * z;
        double gain = 1.;
        for (std::size_t i = 0; i < count; ++i) {
            const auto &c = filter[i];
            gain *= std::abs((c.b0 + c.b1 * z + c.b2 * z2) / (1. + c.a1 * z + c.a2 * z2));
        }
        if (!positiveFinite(gain)) return false;
        filter[0].b0 /= gain;
        filter[0].b1 /= gain;
        filter[0].b2 /= gain;
    }
    coefficients_ = filter;
    sectionCount_ = count;
    return true;
}

namespace {
constexpr double crestSeconds = .050;
constexpr double holdSeconds = 3.;
constexpr double balanceSeconds = 3.;
constexpr double balanceEpsilon = 1.e-10;
constexpr double clipThreshold = .999;

void updateHold(double current, double &held, std::size_t &remaining, std::size_t duration) noexcept {
    if (current > held) {
        held = current;
        remaining = duration;
    } else if (remaining == 0 || --remaining == 0) {
        held = current;
    }
}

double dynamicLevel(double peakPower, double rmsPower) noexcept {
    return peakPower > 0. && rmsPower > 0. ? 10. * std::log10(peakPower / rmsPower) : 0.;
}
}

bool StereoEnvelopeMeter::prepare(const Settings &settings) noexcept {
    if (!positiveFinite(settings.sampleRate) || !positiveFinite(settings.peakDecaySeconds) ||
        !positiveFinite(settings.meanSquareSeconds) || !positiveFinite(settings.coincidenceSeconds) ||
        !std::isfinite(settings.coincidenceFloor) || settings.coincidenceFloor < 0)
        return false;
    const auto rate = settings.sampleRate;
    const auto interval = 1. / rate;
    const auto release = -std::expm1(std::log(.1) * interval / settings.peakDecaySeconds);
    const auto coincidenceStep = -std::expm1(-interval / settings.coincidenceSeconds);
    const auto floorPower = settings.coincidenceFloor * settings.coincidenceFloor;
    const auto rmsLength = std::max(1., std::round(rate * settings.meanSquareSeconds));
    const auto crestLength = std::max(1., std::round(rate * crestSeconds));
    const auto holdLength = std::max(1., std::round(rate * holdSeconds));
    const auto maxLength = static_cast<double>(powerHistory_.max_size());
    if (!std::isfinite(interval) || !std::isfinite(floorPower) || !(release > 0) || !(coincidenceStep > 0) ||
        rmsLength >= maxLength || crestLength >= maxLength || holdLength >= maxLength) return false;
    StereoMeterWeighting nextWeighting;
    if (!nextWeighting.prepare(rate, settings.weighting, StereoMeterWeighting::Purpose::Measurement)) return false;
    try {
        powerHistory_.resize(static_cast<std::size_t>(std::max(rmsLength, crestLength)));
    } catch (...) {
        return false;
    }

    rmsSamples_ = static_cast<std::size_t>(rmsLength);
    crestSamples_ = static_cast<std::size_t>(crestLength);
    holdSamples_ = static_cast<std::size_t>(holdLength);
    rmsScale_ = 1. / rmsLength;
    crestScale_ = 1. / crestLength;
    peakReleaseStep_ = release;
    coincidenceStep_ = coincidenceStep;
    balanceStep_ = -std::expm1(-interval / balanceSeconds);
    floorPower_ = floorPower;
    midSide_ = settings.midSide;
    linkedDynamic_ = settings.linkedDynamic;
    floatStep_ = -std::expm1(-interval / .7);
    weighting_ = nextWeighting;
    prepared_ = true;
    reset();
    return true;
}

void StereoEnvelopeMeter::reset() noexcept {
    lanes_ = {};
    filterState_ = {};
    correlationPower_ = balancePower_ = {};
    crossPower_ = 0.;
    maxCrestRatio_ = 1.;
    clipCount_ = {};
    clipping_ = {};
    // Samples left in the ring are ignored until they have been replaced.
    historyNext_ = historyFilled_ = 0;
}

bool StereoEnvelopeMeter::process(std::span<const float> left, std::span<const float> right) noexcept {
    if (!prepared_ || left.size() != right.size()) return false;
    // Validate first so a rejected block cannot mutate the sliding history.
    for (std::size_t i = 0; i < left.size(); ++i)
        if (!std::isfinite(left[i]) || !std::isfinite(right[i])) return false;
    [[maybe_unused]] mix::filters::FlushDenormals flush;
    if (weighting_.flat()) update<false>(left, right);
    else update<true>(left, right);
    return true;
}

template <bool weighted>
void StereoEnvelopeMeter::update(std::span<const float> left, std::span<const float> right) noexcept {
    const auto capacity = powerHistory_.size();
    const auto previous = [this, capacity](std::size_t samples) {
        return historyNext_ >= samples ? historyNext_ - samples : capacity - (samples - historyNext_);
    };
    for (std::size_t i = 0; i < left.size(); ++i) {
        const double l = left[i], r = right[i];
        const std::array raw{l, r};
        const auto samples = midSide_ ? std::array{.5 * (l + r), .5 * (l - r)} : raw;
        const auto rmsStart = previous(rmsSamples_), crestStart = previous(crestSamples_);
        const bool rmsFull = historyFilled_ >= rmsSamples_, crestFull = historyFilled_ >= crestSamples_;
        crossPower_ += coincidenceStep_ * (l * r - crossPower_);
        for (std::size_t lane = 0; lane < lanes_.size(); ++lane) {
            const auto rawPower = raw[lane] * raw[lane];
            correlationPower_[lane] += coincidenceStep_ * (rawPower - correlationPower_[lane]);
            balancePower_[lane] += balanceStep_ * (rawPower - balancePower_[lane]);
            const bool clipped = std::abs(raw[lane]) >= clipThreshold;
            if (clipped && !clipping_[lane]) ++clipCount_[lane];
            clipping_[lane] = clipped;

            auto &value = lanes_[lane];
            const auto magnitude = std::abs(samples[lane]);
            value.maximum = std::max(value.maximum, magnitude);
            value.peak = magnitude >= value.peak ? magnitude : std::lerp(value.peak, magnitude, peakReleaseStep_);
            updateHold(magnitude, value.heldPeak, value.peakWait, holdSamples_);
            value.floatingPeak += floatStep_ * (value.heldPeak - value.floatingPeak);

            auto measured = samples[lane];
            if constexpr (weighted) measured = weighting_.process(measured, filterState_[lane]);
            const auto power = measured * measured;
            if (rmsFull) value.rmsSum -= powerHistory_[rmsStart][lane];
            if (crestFull) value.crestSum -= powerHistory_[crestStart][lane];
            powerHistory_[historyNext_][lane] = power;
            value.rmsSum += power;
            value.crestSum += power;
            // Cancel rounding residue when the entire window is silent.
            value.silentSamples = power > 0. ? 0 : std::min(capacity, value.silentSamples + 1);
            if (value.silentSamples >= rmsSamples_) value.rmsSum = 0.;
            if (value.silentSamples >= crestSamples_) value.crestSum = 0.;
            const auto meanPower = std::max(0., value.rmsSum * rmsScale_);
            updateHold(meanPower, value.heldPower, value.rmsWait, holdSamples_);
            // Both windows must have filled before their ratio counts.
            if (historyFilled_ >= capacity - 1 && meanPower > floorPower_)
                maxCrestRatio_ = std::max(maxCrestRatio_, value.crestSum * crestScale_ / meanPower);
        }
        if (++historyNext_ == capacity) historyNext_ = 0;
        historyFilled_ = std::min(capacity, historyFilled_ + 1);
    }
}

StereoEnvelopeMeter::Reading StereoEnvelopeMeter::reading() const noexcept {
    Reading out;
    if (correlationPower_[0] > floorPower_ && correlationPower_[1] > floorPower_) {
        const auto powerProduct = correlationPower_[0] * correlationPower_[1];
        if (powerProduct > 0.)
            out.signCoincidence = std::clamp(crossPower_ / std::sqrt(powerProduct), -1., 1.);
    }
    out.balanceDb = 10. * std::log10((balancePower_[1] + balanceEpsilon) / (balancePower_[0] + balanceEpsilon));
    out.balance = std::clamp(out.balanceDb / 12., -1., 1.);
    out.clipCount = clipCount_;
    out.maxCrestFactorDb = 10. * std::log10(maxCrestRatio_);
    std::array<double, 2> rmsPower{}, peakPower{};
    for (std::size_t i = 0; i < lanes_.size(); ++i) {
        const auto &value = lanes_[i];
        rmsPower[i] = std::max(0., value.rmsSum * rmsScale_);
        peakPower[i] = value.heldPeak * value.heldPeak;
        out.peak[i] = value.peak;
        out.sineReferencedRms[i] = std::sqrt(2. * rmsPower[i]); // AES-17 sine reference
        out.maximumPeak[i] = value.maximum;
        out.peakHold[i] = value.heldPeak;
        out.rmsHold[i] = std::sqrt(2. * value.heldPower);
        out.floatingPeak[i] = value.floatingPeak;
        out.dynamicDb[i] = dynamicLevel(peakPower[i], rmsPower[i]);
    }
    if (linkedDynamic_) {
        const auto combinedPower = (rmsPower[0] + rmsPower[1]) * .5;
        const auto combinedPeakPower = (peakPower[0] + peakPower[1]) * .5;
        out.linkedSineReferencedRms = std::sqrt(2. * combinedPower);
        if (combinedPower > 0.) out.linkedDynamicDb = dynamicLevel(combinedPeakPower, combinedPower);
    }
    return out;
}
} // namespace adi::dsp
