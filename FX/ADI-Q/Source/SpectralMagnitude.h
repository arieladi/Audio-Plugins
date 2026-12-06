#pragma once

#include "SpectralDynamics.h"
#include "dsp/filter/filter_design/filter_design.hpp"
#include "../ThirdParty/ZLEqualizer/source/dsp/vector/highway_import.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

namespace adi_q::spectral_internal
{
// Convert the difference between the two endpoint responses into a maximum
// reduction in linear amplitude. The cached result is a fraction of the
// centre's dB range, so the envelope can reuse it at each hop.
template <bool signedShoulders>
inline void reductionWeights(float* target, const float* base, int count, float range) noexcept
{
    namespace vector = hwy::HWY_NAMESPACE;
    constexpr auto amplitudeToDb = 8.685889638065037f;
    const auto depth = std::abs(range);
    const auto fullChange = std::expm1(-depth / amplitudeToDb);
    const auto scale = -amplitudeToDb / depth;
    const vector::CappedTag<float, 4> tag;
    const auto width = static_cast<int>(vector::Lanes(tag));
    const auto inverseRange = vector::Set(tag, 1.0f / range);
    const auto endpoint = vector::Set(tag, fullChange);
    const auto normalizedDb = vector::Set(tag, scale);
    int bin = 0;
    for (; bin + width <= count; bin += width)
    {
        const auto difference = vector::Sub(vector::LoadU(tag, target + bin), vector::LoadU(tag, base + bin));
        const auto fraction = vector::Mul(difference, inverseRange);
        auto magnitude = fraction;
        if constexpr (signedShoulders)
            magnitude = vector::Abs(fraction);
        const auto weight = vector::Clamp(magnitude, vector::Zero(tag), vector::Set(tag, 1.0f));
        auto result = vector::Mul(normalizedDb, vector::Log1p(tag, vector::Mul(endpoint, weight)));
        if constexpr (signedShoulders)
            result = vector::CopySign(result, fraction);
        vector::StoreU(result, tag, target + bin);
    }
    for (; bin < count; ++bin)
    {
        const auto fraction = (target[bin] - base[bin]) * (1.0f / range);
        const auto weight = std::clamp(signedShoulders ? std::abs(fraction) : fraction, 0.0f, 1.0f);
        const auto result = scale * std::log1p(fullChange * weight);
        target[bin] = signedShoulders ? std::copysign(result, fraction) : result;
    }
}

inline void powerToDecibels(float* values, int count) noexcept
{
    namespace vector = hwy::HWY_NAMESPACE;
    const vector::CappedTag<float, 4> tag;
    const auto width = static_cast<int>(vector::Lanes(tag));
    const auto floor = vector::Set(tag, 1.0e-20f);
    const auto scale = vector::Set(tag, 4.3429448190325182765f);
    auto index = 0;
    for (; index + width <= count; index += width)
    {
        const auto power = vector::Max(floor, vector::LoadU(tag, values + index));
        vector::StoreU(vector::Mul(scale, vector::Log(tag, power)), tag, values + index);
    }
    for (; index < count; ++index)
        values[index] = 10.0f * std::log10(std::max(values[index], 1.0e-20f));
}

// The same spectral bell follows the same physical frequencies at every device rate.
class BellMagnitude
{
public:
    explicit BellMagnitude(const SpectralDynamics::Band& band) noexcept
        : centreHz(band.frequencyHz)
    {
        const auto quality = zldsp::filter::FilterDesign::bellPrototypeQuality(band.q);
        const auto gain = std::pow(10.0, static_cast<double>(band.staticGainDb) / 20.0);
        numeratorScale = static_cast<float>(gain / (quality * quality));
        denominatorScale = static_cast<float>(1.0 / (gain * quality * quality));
    }

    float at(double frequencyHz) const noexcept
    {
        return evaluateBin(frequencyHz);
    }

    void writeBins(double binSpacingHz, float* output, int count) const noexcept
    {
        namespace vector = hwy::HWY_NAMESPACE;
        const vector::CappedTag<float, 4> tag;
        const auto width = static_cast<int>(vector::Lanes(tag));
        const auto step = vector::Set(tag, static_cast<float>(binSpacingHz));
        const auto centre = vector::Set(tag, centreHz);
        const auto inverseCentre = vector::Set(tag, 1.0f / centreHz);
        const auto top = vector::Set(tag, numeratorScale);
        const auto bottom = vector::Set(tag, denominatorScale);
        const auto one = vector::Set(tag, 1.0f);
        const auto toDb = vector::Set(tag, 4.342944819032518f);
        int bin = 0;
        for (; bin + width <= count; bin += width)
        {
            const auto hz = vector::Mul(step, vector::Iota(tag, static_cast<float>(bin)));
            const auto x = vector::Mul(hz, inverseCentre);
            const auto square = vector::Mul(x, x);
            // Subtract in Hz before normalising to preserve detuning close to a narrow peak.
            const auto offset = vector::Mul(vector::Sub(hz, centre), inverseCentre);
            const auto delta = vector::Mul(offset, vector::Add(x, one));
            const auto detuning = vector::Mul(delta, delta);
            const auto numerator = vector::Add(detuning, vector::Mul(top, square));
            const auto denominator = vector::Add(detuning, vector::Mul(bottom, square));
            vector::StoreU(vector::Mul(toDb, vector::Log(tag, vector::Div(numerator, denominator))), tag, output + bin);
        }
        for (; bin < count; ++bin)
            output[bin] = evaluateBin(static_cast<double>(bin) * binSpacingHz);
    }

private:
    float evaluateBin(double frequencyHz) const noexcept
    {
        const auto x = frequencyHz / centreHz;
        const auto square = x * x;
        const auto delta = ((frequencyHz - centreHz) / centreHz) * (x + 1.0);
        const auto detuning = delta * delta;
        return static_cast<float>(10.0 * std::log10((detuning + numeratorScale * square) / (detuning + denominatorScale * square)));
    }

    float centreHz;
    float numeratorScale;
    float denominatorScale;
};

class ShelfMagnitude
{
public:
    explicit ShelfMagnitude(const SpectralDynamics::Band& band) noexcept : centreHz(band.frequencyHz)
    {
        const bool lowShelf = band.shape == SpectralDynamics::Shape::LowShelf;
        const auto type = lowShelf ? zldsp::filter::kLowShelf : zldsp::filter::kHighShelf;
        const auto quality = zldsp::filter::FilterDesign::shelfPrototypeQuality(type, 2, band.q);
        const auto amplitude = std::pow(10.0, band.staticGainDb / 40.0);
        numeratorSlope = static_cast<float>(lowShelf ? 1.0 : amplitude);
        numeratorConstant = static_cast<float>(lowShelf ? amplitude : 1.0);
        denominatorSlope = static_cast<float>(lowShelf ? 1.0 : 1.0 / amplitude);
        denominatorConstant = static_cast<float>(lowShelf ? 1.0 / amplitude : 1.0);
        numeratorDamping = static_cast<float>(amplitude / (quality * quality));
        denominatorDamping = static_cast<float>(1.0 / (amplitude * quality * quality));
    }

    float at(double frequencyHz) const noexcept
    {
        const auto ratio = frequencyHz / centreHz;
        const auto square = ratio * ratio;
        const auto top = numeratorSlope * square - numeratorConstant;
        const auto bottom = denominatorSlope * square - denominatorConstant;
        const auto numerator = top * top + numeratorDamping * square;
        const auto denominator = bottom * bottom + denominatorDamping * square;
        return static_cast<float>(10.0 * std::log10(numerator / denominator));
    }

    void writeBins(double spacingHz, float* values, int count) const noexcept
    {
        namespace vector = hwy::HWY_NAMESPACE;
        const vector::CappedTag<float, 4> tag;
        const int lanes = static_cast<int>(vector::Lanes(tag));
        const auto step = vector::Set(tag, static_cast<float>(spacingHz / centreHz));
        const auto topSlope = vector::Set(tag, numeratorSlope);
        const auto topOffset = vector::Set(tag, numeratorConstant);
        const auto bottomSlope = vector::Set(tag, denominatorSlope);
        const auto bottomOffset = vector::Set(tag, denominatorConstant);
        const auto topDamping = vector::Set(tag, numeratorDamping);
        const auto bottomDamping = vector::Set(tag, denominatorDamping);
        const auto toDb = vector::Set(tag, 4.342944819032518f);
        int bin = 0;
        for (; bin + lanes <= count; bin += lanes)
        {
            const auto ratio = vector::Mul(step, vector::Iota(tag, static_cast<float>(bin)));
            const auto square = vector::Mul(ratio, ratio);
            const auto top = vector::Sub(vector::Mul(topSlope, square), topOffset);
            const auto bottom = vector::Sub(vector::Mul(bottomSlope, square), bottomOffset);
            const auto numerator = vector::Add(vector::Mul(top, top), vector::Mul(topDamping, square));
            const auto denominator = vector::Add(vector::Mul(bottom, bottom), vector::Mul(bottomDamping, square));
            vector::StoreU(vector::Mul(toDb, vector::Log(tag, vector::Div(numerator, denominator))), tag, values + bin);
        }
        for (; bin < count; ++bin)
            values[bin] = at(bin * spacingHz);
    }

private:
    float centreHz;
    float numeratorSlope, numeratorConstant, denominatorSlope, denominatorConstant;
    float numeratorDamping, denominatorDamping;
};

// A non-default spectral slope changes the order of the continuous-frequency
// response. Keep the ratio in [0, 1] before raising it to a high order.
class OrderedMagnitude
{
public:
    explicit OrderedMagnitude(const SpectralDynamics::Band& band) noexcept
        : order(band.order), shape(band.shape), frequency(band.frequencyHz),
          bellQuality(static_cast<float>(zldsp::filter::FilterDesign::bellPrototypeQuality(band.q))),
          gain(std::pow(10.0f, band.staticGainDb / 20.0f)), inverseGain(1.0f / gain)
    {
        if (shape == SpectralDynamics::Shape::Bell)
        {
            if (order == 3)
            {
                const auto halfRoot = std::sqrt(std::sqrt(gain));
                transition = 1.0f / (1.0f + (halfRoot + 1.0f / halfRoot) * std::numbers::sqrt2_v<float> * 0.5f);
            }
            else if (order == 5)
            {
                fifthRoot = std::pow(gain, 0.2f);
                inverseFifthRoot = 1.0f / fifthRoot;
            }
            return;
        }
        if (order == 1) return;
        const auto type = shape == SpectralDynamics::Shape::LowShelf ? zldsp::filter::kLowShelf : zldsp::filter::kHighShelf;
        const auto q = zldsp::filter::FilterDesign::shelfPrototypeQuality(type, 2, band.q);
        const auto damping = 2.0 * std::sin(std::numbers::pi / (2.0 * order));
        dampingSquared = static_cast<float>(damping * damping);
        dampingChange = static_cast<float>(damping * damping * (0.5 / (q * q) - 1.0));
        poleShift = static_cast<float>(std::pow(static_cast<double>(gain), 0.5 / order));
        inversePoleShift = 1.0f / poleShift;
    }

    float at(double hz) const noexcept
    {
        const hwy::HWY_NAMESPACE::CappedTag<float, 1> tag;
        return hwy::HWY_NAMESPACE::GetLane(evaluate(tag, hwy::HWY_NAMESPACE::Set(tag, static_cast<float>(hz))));
    }

    void writeBins(double spacing, float* destination, int count) const noexcept
    {
        namespace v = hwy::HWY_NAMESPACE;
        const v::CappedTag<float, 4> tag;
        const auto lanes = static_cast<int>(v::Lanes(tag));
        const auto step = v::Set(tag, static_cast<float>(spacing));
        int bin = 0;
        for (; bin + lanes <= count; bin += lanes)
        {
            const auto hz = v::Mul(v::Iota(tag, static_cast<float>(bin)), step);
            v::StoreU(evaluate(tag, hz), tag, destination + bin);
        }
        for (; bin < count; ++bin)
            destination[bin] = at(bin * spacing);
    }

private:
    template <class Tag, class Vec>
    Vec evaluate(Tag tag, Vec hz) const noexcept
    {
        namespace v = hwy::HWY_NAMESPACE;
        const auto one = v::Set(tag, 1.0f);
        const auto centre = v::Set(tag, frequency);
        const bool bell = shape == SpectralDynamics::Shape::Bell;
        auto ratio = v::Div(hz, centre);
        // The denominator limit merely keeps the DC calculation finite.
        // The bounded factor below rounds to its exact endpoint there.
        if (bell)
        {
            const auto offset = v::Mul(v::Sub(hz, centre), v::Add(hz, centre));
            const auto denominator = v::Mul(centre, v::Max(hz, v::Set(tag, 1.0e-12f)));
            ratio = v::Abs(v::Mul(v::Div(offset, denominator), v::Set(tag, bellQuality)));
        }
        else if (shape == SpectralDynamics::Shape::HighShelf)
            ratio = v::Div(one, v::Max(ratio, v::Set(tag, 1.0e-12f)));

        const auto inverse = v::Div(one, v::Max(ratio, v::Set(tag, 1.0e-12f)));
        const auto reciprocal = v::Gt(ratio, one);
        auto factor = v::Min(ratio, inverse);
        if (bell && order == 5)
        {
            // A real pole and a conjugate pair. Divide through by the leading
            // frequency powers above the transition to keep both terms bounded.
            const auto t = v::Mul(factor, factor);
            const auto section = [&](float root)
            {
                const auto first = v::Set(tag, root);
                const auto second = v::Set(tag, root * root);
                const auto odd = v::IfThenElse(reciprocal, v::Add(one, v::Mul(first, t)), v::Add(t, first));
                const auto even = v::IfThenElse(reciprocal, v::Sub(one, v::Mul(second, t)), v::Sub(second, t));
                constexpr float pairDampingSquared = 1.3819660112501052f; // 4 sin�(pi/5)
                return v::Mul(odd, v::Add(v::Mul(even, even), v::Mul(v::Set(tag, pairDampingSquared * root * root), t)));
            };
            return v::Mul(v::Set(tag, 4.342944819032518f),
                          v::Log(tag, v::Div(section(fifthRoot), section(inverseFifthRoot))));
        }
        auto power = one;
        if (bell && order == 3)
        {
            const auto t = v::Mul(factor, factor);
            const auto coefficient = v::Set(tag, transition);
            power = v::Div(v::Mul(t, v::Add(t, coefficient)), v::Add(one, v::Mul(coefficient, t)));
        }
        else
        {
            auto exponent = bell ? order : 2 * order;
            for (; exponent != 0; exponent >>= 1)
            {
                if ((exponent & 1) != 0)
                    power = v::Mul(power, factor);
                factor = v::Mul(factor, factor);
            }
        }
        const auto a = v::Set(tag, gain);
        const auto inverseA = v::Set(tag, inverseGain);
        const auto numerator = v::IfThenElse(reciprocal, v::Add(one, v::Mul(power, a)), v::Add(power, a));
        const auto denominator = v::IfThenElse(reciprocal, v::Add(one, v::Mul(power, inverseA)), v::Add(power, inverseA));
        auto result = v::Div(numerator, denominator);
        if (!bell && order > 1 && dampingChange != 0.0f)
        {
            const auto shift = v::Set(tag, poleShift);
            const auto inverseShift = v::Set(tag, inversePoleShift);
            const auto change = v::Set(tag, dampingChange);
            const auto damping = v::Set(tag, dampingSquared);
            const auto correction = [&](Vec normalized, Vec reciprocalValue)
            {
                const auto delta = v::Sub(normalized, reciprocalValue);
                return v::Add(one, v::Div(change, v::Add(v::Mul(delta, delta), damping)));
            };
            const auto zeroCorrection = correction(v::Mul(ratio, inverseShift), v::Mul(inverse, shift));
            const auto poleCorrection = correction(v::Mul(ratio, shift), v::Mul(inverse, inverseShift));
            result = v::Mul(result, v::Div(zeroCorrection, poleCorrection));
        }
        return v::Mul(v::Set(tag, 4.342944819032518f), v::Log(tag, result));
    }

    int order;
    SpectralDynamics::Shape shape;
    float frequency, bellQuality, gain, inverseGain;
    float transition = 0.0f, fifthRoot = 1.0f, inverseFifthRoot = 1.0f;
    float dampingSquared = 0.0f, dampingChange = 0.0f, poleShift = 1.0f, inversePoleShift = 1.0f;
};
}
