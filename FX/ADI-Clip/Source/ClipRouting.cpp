// The routing around the clipping shapes, found from recordings (see
// PROVENANCE.md in this folder; every number below comes from
// RoutingConstants.h, which fit/routing/run_all.py writes from the recordings).
//
// Measured, and built here:
// - Four-band split: Linkwitz-Riley crossovers of the 4th order (two
//   Butterworth sections in a row per side) at the oversampled rate, in a tree:
//   the middle crossover first, then the low crossover on its low side and the
//   high crossover on its high side. Each side also passes an all-pass at the
//   other side's crossover, so the four bands are in phase and add up to an
//   all-pass. The three frequencies are used as given, also when they cross.
//   Fitted against every band of every crossover set in the pack.
// - Mid Side: before the shaping, left' = left - p x right and
//   right' = right - p x left (p = Mid Side / 100); nothing after the shaping.
// - Delta: what the shapers changed (shaped - what they received), formed at
//   the oversampled rate; Mix does not apply to it.
// - Clip Guard on: the output is scaled by the Ceiling and hard-limited at the
//   Ceiling at the host rate. Off: the Ceiling does nothing.
// - Mix: a straight crossfade between the delayed input and the output after
//   Clip Guard.
// - The plug-in's output, and its input when Plugin Bypassed is on, are
//   hard-limited at the output limit (+3.0 dBFS).
// - A band's Multi Mix is a straight crossfade with the band as split.
#include "ClipRouting.h"
#include "RoutingConstants.h"
#include <algorithm>
#include <cmath>
#include <numbers>
namespace adiclip::routing
{
namespace
{
// Never larger than this inside the split (keeps every band finite in float).
constexpr double largestInput = 1e30;

inline float limitTo(float x, float limit) noexcept
{
    // fmax/fmin also turn a NaN into a finite value.
    return std::fmin(std::fmax(x, -limit), limit);
}
SplitCoefficients sectionFor(double hz, double rate) noexcept
{
    SplitCoefficients c;
    const double f = std::clamp(hz, 1.0, 0.49 * rate);
    c.g = std::tan(std::numbers::pi * f / rate);
    c.k = 1.0 / fitted::crossoverQ;
    c.a1 = 1.0 / (1.0 + c.g * (c.g + c.k));
    c.a2 = c.g * c.a1;
    c.a3 = c.g * c.a2;
    return c;
}
// One trapezoidal state-variable section: low-pass, band-pass and high-pass
// outputs of a second-order Butterworth (Q from the fit) section.
struct Tick
{
    double low, band, high;
};
inline Tick tick(const SplitCoefficients &c, double x, double &s1, double &s2) noexcept
{
    const double v3 = x - s2;
    const double v1 = c.a1 * s1 + c.a2 * v3;
    const double v2 = s2 + c.a2 * s1 + c.a3 * v3;
    s1 = 2.0 * v1 - s1;
    s2 = 2.0 * v2 - s2;
    return {v2, v1, x - c.k * v1 - v2};
}
inline double allPass(const SplitCoefficients &c, double x, double &s1, double &s2) noexcept
{
    const auto t = tick(c, x, s1, s2);
    return x - 2.0 * c.k * t.band;
}
template <int Channels>
void splitChannels(const float *const *input, float *const *const *bands, int numSamples, RoutingState &state) noexcept
{
    const auto lo = state.coefficients[0], mi = state.coefficients[1], hi = state.coefficients[2];
    double s1[RoutingState::sectionCount][Channels], s2[RoutingState::sectionCount][Channels];
    for (int k = 0; k < RoutingState::sectionCount; ++k)
        for (int c = 0; c < Channels; ++c)
        {
            s1[k][c] = state.sections[(size_t)k].s1[(size_t)c];
            s2[k][c] = state.sections[(size_t)k].s2[(size_t)c];
        }
    for (int i = 0; i < numSamples; ++i)
        for (int c = 0; c < Channels; ++c)
        {
            const double x = std::clamp(static_cast<double>(input[c][i]), -largestInput, largestInput);
            // A 4th-order Linkwitz-Riley pair at one crossover is two sections in
            // a row; its high side is its all-pass minus its low side, and the
            // all-pass comes from the first section (x - 2k band-pass).
            // Middle crossover:
            const auto m = tick(mi, x, s1[0][c], s2[0][c]);
            const double low = tick(mi, m.low, s1[1][c], s2[1][c]).low;
            const double high = (x - 2.0 * mi.k * m.band) - low;
            // Low side: in phase with the high crossover, then split at the low crossover.
            const double lowAligned = allPass(hi, low, s1[2][c], s2[2][c]);
            const auto l = tick(lo, lowAligned, s1[3][c], s2[3][c]);
            const double band0 = tick(lo, l.low, s1[4][c], s2[4][c]).low;
            bands[0][c][i] = static_cast<float>(band0);
            bands[1][c][i] = static_cast<float>((lowAligned - 2.0 * lo.k * l.band) - band0);
            // High side: in phase with the low crossover, then split at the high crossover.
            const double highAligned = allPass(lo, high, s1[5][c], s2[5][c]);
            const auto h = tick(hi, highAligned, s1[6][c], s2[6][c]);
            const double band2 = tick(hi, h.low, s1[7][c], s2[7][c]).low;
            bands[2][c][i] = static_cast<float>(band2);
            bands[3][c][i] = static_cast<float>((highAligned - 2.0 * hi.k * h.band) - band2);
        }
    for (int k = 0; k < RoutingState::sectionCount; ++k)
        for (int c = 0; c < Channels; ++c)
        {
            auto flush = [](double v) { return std::abs(v) < 1e-30 ? 0.0 : v; };
            state.sections[(size_t)k].s1[(size_t)c] = flush(s1[k][c]);
            state.sections[(size_t)k].s2[(size_t)c] = flush(s2[k][c]);
        }
}
} // namespace

void prepare(RoutingState &state, double hostRate, double oversampledRate, int channels) noexcept
{
    state = {};
    state.hostRate = hostRate;
    state.oversampledRate = oversampledRate;
    state.channels = std::clamp(channels, 1, maxChannels);
}
void reset(RoutingState &state) noexcept
{
    state.sections = {};
}
void carryHistory(const RoutingState &from, RoutingState &to) noexcept
{
    // The section states are the sections' band-pass and low-pass outputs,
    // which do not depend on the rate; carry them so that the split does not
    // start from silence when the oversampling changes.
    to.sections = from.sections;
}

void stereoBeforeShaping(float midSidePercent, float *left, float *right, int numSamples, RoutingState &) noexcept
{
    const float p = std::clamp(midSidePercent * .01f, -1.f, 1.f);
    if (p == 0.f)
        return;
    const float self = fitted::midSideSelf, cross = fitted::midSideCross * p;
    for (int i = 0; i < numSamples; ++i)
    {
        const float l = left[i], r = right[i];
        left[i] = self * l + cross * r;
        right[i] = self * r + cross * l;
    }
}
void stereoAfterShaping(float, float *, float *, int, RoutingState &) noexcept {}

void setCrossovers(RoutingState &state, float lowHz, float midHz, float highHz) noexcept
{
    const std::array<float, 3> hz{lowHz, midHz, highHz};
    if (hz == state.crossoverHz)
        return;
    for (size_t k = 0; k < 3; ++k)
        state.coefficients[k] = sectionFor(static_cast<double>(hz[k]), state.oversampledRate);
    state.crossoverHz = hz;
}
void splitBands(const float *const *input, float *const *const *bands, int numChannels, int numSamples,
                RoutingState &state) noexcept
{
    if (numChannels >= 2)
        splitChannels<2>(input, bands, numSamples, state);
    else if (numChannels == 1)
        splitChannels<1>(input, bands, numSamples, state);
}
void blendBand(int, float bandMixPercent, const float *const *dry, float *const *processed, int numChannels,
               int numSamples, RoutingState &) noexcept
{
    const float wet = std::clamp(bandMixPercent * fitted::mixWetSlope, 0.f, 1.f);
    if (wet == 1.f)
        return;
    const float keep = 1.f - wet;
    for (int c = 0; c < std::min(numChannels, maxChannels); ++c)
        for (int i = 0; i < numSamples; ++i)
            processed[c][i] = wet * processed[c][i] + keep * dry[c][i];
}
void afterShaping(const OutputSettings &settings, const float *const *beforeShaping, float *const *shaped,
                  int numChannels, int numSamples, RoutingState &) noexcept
{
    if (!settings.delta)
        return;
    for (int c = 0; c < std::min(numChannels, maxChannels); ++c)
        for (int i = 0; i < numSamples; ++i)
            shaped[c][i] = fitted::deltaShaped * shaped[c][i] + fitted::deltaBefore * beforeShaping[c][i];
}

void finishOutput(const OutputSettings &settings, const float *const *dry, float *const *processed,
                  int numChannels, int numSamples, RoutingState &) noexcept
{
    const int channels = std::min(numChannels, maxChannels);
    const float limit = fitted::outputLimit;
    if (settings.bypassed)
    {
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < numSamples; ++i)
                processed[c][i] = limitTo(dry[c][i], limit);
        return;
    }
    if (settings.guardOn)
    {
        const float ceiling = fitted::guardLevel * std::pow(10.f, std::clamp(settings.ceilingDb, -48.f, 0.f) / 20.f);
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < numSamples; ++i)
                processed[c][i] = limitTo(processed[c][i] * ceiling, ceiling);
    }
    const float wet = settings.delta ? 1.f : std::clamp(settings.mixPercent * fitted::mixWetSlope, 0.f, 1.f);
    if (wet != 1.f)
    {
        const float keep = 1.f - wet;
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < numSamples; ++i)
                processed[c][i] = wet * processed[c][i] + keep * dry[c][i];
    }
    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < numSamples; ++i)
            processed[c][i] = limitTo(processed[c][i], limit);
}
} // namespace adiclip::routing
