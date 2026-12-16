#pragma once
// The clipping shapes of ADI-Clip: the one place that decides how each mode
// sounds. The four-band split, Mid Side, Delta, Clip Guard, Mix, Bypass and
// the output limit are in ClipRouting.h; gains, oversampling, meters, state
// and the editor are elsewhere.
//
// The comment above each function says what it must achieve.
//
// Rules for every function below that runs on the audio thread (all except
// prepareState): no allocation, no locks, no system calls, no exceptions.
namespace adiclip::shapes
{
// Number of modes on the Mode menu. Indices are stored in saved projects:
//   0 Soft, 1 Hard, 2 Valve, 3 Tape, 4 Diode A, 5 Diode B, 6 Amp, 7 Speaker.
inline constexpr int modeCount = 8;

// What the user has set, as the shaper sees it for one block.
struct Settings
{
    // Soften control, 0 to 100 %. 0 is the firmest the mode can be.
    float softenPercent = 0.f;
    // Threshold control in dB (-48 to 0). In four-band mode every band is
    // shaped at 0 dB; band level is set by the band's own input gain.
    float thresholdDb = 0.f;
    // The same threshold as a linear amplitude (1.0 = 0 dBFS).
    float thresholdGain = 1.f;
    // True when this call shapes one band of the four-band mode.
    bool fourBand = false;
    // Rate the shaper runs at, in Hz, after oversampling (host rate x factor).
    double sampleRate = 48000.0;
};

// Largest channel count the engine passes (the plug-in is mono or stereo).
inline constexpr int maxChannels = 2;

// Coefficients of a first-order section y = b0 x + b1 x1 - a1 y1 and of a
// second-order section (direct form I). Set for the shaper's rate in
// prepareState.
struct FirstOrder
{
    double b0 = 1.0, b1 = 0.0, a1 = 0.0;
};
struct SecondOrder
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
};

// What one channel remembers: past input and output samples of each filter.
// These are signal values (direct form I), so they mean the same at any rate
// and are what carryHistory copies.
struct ChannelHistory
{
    double preX = 0, preY = 0;                         // high-pass in front of the curve (Tape, Amp)
    double eq1X1 = 0, eq1X2 = 0, eq1Y1 = 0, eq1Y2 = 0; // Tape: bell
    double eq2X1 = 0, eq2X2 = 0, eq2Y1 = 0, eq2Y2 = 0; // Tape: high shelf
    double postX = 0, postY = 0;                       // high-pass after the curve
};

// Memory one shaper instance may keep between blocks (filters, envelopes,
// anything a mode needs). The engine owns one per shaping point: the
// single-band shaper and each of the four band shapers, in every quality
// bank. It must stay a fixed-size, copyable plain struct: add members as
// needed, never a pointer to heap memory.
struct ShapeState
{
    double sampleRate = 48000.0;
    int channels = 2;
    // Filter coefficients for this rate, per mode (set in prepareState).
    FirstOrder pre[modeCount]{};
    SecondOrder eq1{}, eq2{};
    FirstOrder post[modeCount]{};
    ChannelHistory history[maxChannels]{};
};

// Called when the host prepares playback (not on the audio thread).
// sampleRate is the oversampled rate this instance will run at.
void prepareState(ShapeState &state, double sampleRate, int channels) noexcept;

// Called when the host resets or transport jumps: forget anything that rings
// on into the next audio (tails, filter memory). Reset behaviour was not
// measured; what, if anything, survives a reset is this implementation's choice.
void resetState(ShapeState &state) noexcept;

// Called when the user changes oversampling quality or the host prepares
// again after audio has played: the new instance takes over from the old one
// so the change is not heard as a different history. Copy only what does not
// depend on the sample rate; `to` is already prepared for its own rate.
void carryHistory(const ShapeState &from, ShapeState &to) noexcept;

// Shape one sample with no memory. Useful for tests and stateless modes.
// For the modes with filters this is the static curve alone (the filters'
// pass-band gain included, the filters themselves left out).
float shapeSample(int mode, float x, const Settings &settings) noexcept;

// Shape a block in place. channels[c][i] for c < numChannels, i < numSamples.
// The input has already had the user's input gain (drive) applied; output
// gain, Clip Guard, the ceiling and dry/wet mix are applied afterwards.
void shapeBlock(int mode, float *const *channels, int numChannels, int numSamples,
                const Settings &settings, ShapeState &state) noexcept;

// True if the mode produces enough new high-frequency content that it should
// be heard with oversampling on. Advisory: the engine does not change the
// user's oversampling choice because of it.
bool needsOversampling(int mode) noexcept;
} // namespace adiclip::shapes
