#pragma once
// How ADI-Clip routes the signal around the clipping shapes: the four-band
// split, the Mid Side control, Delta, Clip Guard with its Ceiling, the Mix
// and Plugin Bypassed controls, and the highest level the plug-in lets out.
// The shapes themselves are in ClipShapes.h.
//
// The comment above each function says what it must achieve; PROVENANCE.md
// in this folder says how the constants were found from the recordings
// (fit/routing/run_all.py regenerates RoutingConstants.h).
//
// Rules for every function below that runs on the audio thread (all except
// prepare): no allocation, no locks, no system calls, no exceptions.
#include <array>
namespace adiclip::routing
{
// Bands of the four-band mode. Band index 0 is the lowest band (the editor's
// band 1), index 3 the highest (band 4).
inline constexpr int bandCount = 4;

// Largest channel count the engine passes (the plug-in is mono or stereo).
inline constexpr int maxChannels = 2;

// One second-order state-variable filter section (trapezoidal integration):
// its coefficients for one cutoff and Q, and its two integrator states per
// channel.
struct SplitSection
{
    std::array<double, maxChannels> s1{}, s2{};
};
struct SplitCoefficients
{
    double g = 0, k = 0, a1 = 1, a2 = 0, a3 = 0;
};

// Memory the routing keeps between blocks. Fixed size, copyable, no pointers.
struct RoutingState
{
    double hostRate = 48000.0;        // rate of finishOutput, in Hz
    double oversampledRate = 48000.0; // rate of every other function, in Hz
    int channels = 2;
    // Crossover frequencies in use (Hz, as given; -1 = not set yet) and the
    // filter coefficients for them at the oversampled rate.
    std::array<float, 3> crossoverHz{-1.f, -1.f, -1.f};
    std::array<SplitCoefficients, 3> coefficients{};
    // The split (see ClipRouting.cpp): two sections at the middle crossover
    // (0, 1), an all-pass at the high crossover on the low side (2), two
    // sections at the low crossover (3, 4), an all-pass at the low crossover
    // on the high side (5), two sections at the high crossover (6, 7).
    static constexpr int sectionCount = 8;
    std::array<SplitSection, sectionCount> sections{};
};

// What the user has set for the output, as the routing sees it for one block.
struct OutputSettings
{
    // Mix control, 0 to 100 % (100 % = only the processed signal).
    float mixPercent = 100.f;
    // Delta button: hear only what the plug-in changes.
    bool delta = false;
    // Plugin Bypassed button, or the host's own bypass.
    bool bypassed = false;
    // Clip Guard button.
    bool guardOn = true;
    // Ceiling control in dB (-48 to 0).
    float ceilingDb = 0.f;
};

// Called when the host prepares playback (not on the audio thread).
// hostRate is the session rate; oversampledRate is hostRate x the
// oversampling factor of this quality bank.
void prepare(RoutingState &state, double hostRate, double oversampledRate, int channels) noexcept;

// The host reset or the transport jumped: forget anything that would ring on
// into the next audio.
void reset(RoutingState &state) noexcept;

// The user changed oversampling quality, or the host prepared again after
// audio had played: `to` takes over from `from`. `to` is already prepared and
// reset for its own rates; copy only what does not depend on the rate.
void carryHistory(const RoutingState &from, RoutingState &to) noexcept;

// Mid Side control (-100 to +100 %), stereo only. Called on the oversampled
// signal on every block of a stereo bus: stereoBeforeShaping before the input
// gain and the shapers (and before the four-band split), stereoAfterShaping
// after the shapers (and after the bands are summed), before afterShaping.
void stereoBeforeShaping(float midSidePercent, float *left, float *right, int numSamples,
                         RoutingState &state) noexcept;
void stereoAfterShaping(float midSidePercent, float *left, float *right, int numSamples,
                        RoutingState &state) noexcept;

// The three crossover controls, in Hz, as the parameters give them:
// Crossover Low (40 to 250), Crossover Mid (100 to 6000), Crossover High
// (1000 to 16000). The ranges overlap, so the values may arrive in any order.
// Called before every splitBands; may skip work when nothing changed.
void setCrossovers(RoutingState &state, float lowHz, float midHz, float highHz) noexcept;

// Four-band mode: split `input` into the four bands.
// bands[b][c][i] for b < bandCount, c < numChannels, i < numSamples.
// Must not delay the audio (the reported latency comes only from oversampling).
void splitBands(const float *const *input, float *const *const *bands, int numChannels, int numSamples,
                RoutingState &state) noexcept;

// Four-band mode, one band that is not bypassed: combine the band as it left
// the split (`dry`, before the band's input gain) with the band after its
// input gain, its shaper and its output gain (`processed`, changed in place),
// following that band's Multi Mix control (0 to 100 %).
void blendBand(int band, float bandMixPercent, const float *const *dry, float *const *processed,
               int numChannels, int numSamples, RoutingState &state) noexcept;

// At the oversampled rate, after the shapers and stereoAfterShaping.
// `beforeShaping`: single-band mode, the signal after Input Gain (what the
// shaper received); four-band mode, the sum of the four bands as split,
// before any input gain (Engine.cpp passes the bands as split).
// `shaped` is changed in place.
void afterShaping(const OutputSettings &settings, const float *const *beforeShaping, float *const *shaped,
                  int numChannels, int numSamples, RoutingState &state) noexcept;

// At the host rate, after downsampling and Output Gain: produce what leaves
// the plug-in. `dry` is the plug-in's input delayed by the reported latency;
// `processed` is changed in place and is the plug-in's output.
void finishOutput(const OutputSettings &settings, const float *const *dry, float *const *processed,
                  int numChannels, int numSamples, RoutingState &state) noexcept;
} // namespace adiclip::routing
