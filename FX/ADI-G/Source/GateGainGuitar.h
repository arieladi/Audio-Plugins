#pragma once
// The Guitar style of ADI-G's gain computer: everything the gain does while the
// Style control stands on Guitar (how the trigger is read, the static law, the
// timing, how the two channels are linked, what a held MIDI note does).
//
// This file, GateGainGuitar.cpp and GateGainGuitarFitted.inc belong to the builder
// of the Guitar style. GateGain.cpp (frozen) calls the functions below and nothing
// else of this style.
//
// Round 2: the style no longer runs the chain the other styles share. It keeps
// its own memory (State) and its own numbers (GateGainGuitarFitted.inc, written
// by fit/guitar/pipeline.py). What it does is told at the top of
// GateGainGuitar.cpp.
#include "GateSettings.h"
#include <vector>

namespace adig::gain
{
struct GainState; // GateGain.h

namespace guitar
{
// One trigger channel's memory. Levels are linear amplitudes, the gain is in
// dB, times are in seconds, so all of it carries over to another sample rate
// (the queue of the peak window does not: it is started again).
struct ChannelState
{
    // The loudest rectified trigger sample of the last few milliseconds: a
    // queue whose values only fall (see pushPeak in GateGainGuitar.cpp).
    std::vector<double> queueValue;
    std::vector<long long> queueIndex;
    int queueHead = 0, queueCount = 0;
    long long clock = 0;    // samples processed
    double peak = 0.0;      // the loudest trigger sample in the window
    double env = 0.0;       // the envelope: follows the peak up by Attack, down quickly
    double level = 0.0;     // the detected level: the envelope's crests, let go slowly
    double gainDb = 0.0;    // the gain, in dB
    double lastGainDb = 1.0e30; // the value lastGain was computed from
    float lastGain = 1.f;
};

// This style's own memory: one of these sits in every GainState (as
// GainState::guitar), so there is one per stream of trigger signal and rate.
// A control of the law on its way to a new value: a straight line in the
// control's own unit, a fixed number of samples long.
struct Glide
{
    double value = 0.0, target = 0.0, step = 0.0;
    long long left = 0; // samples still to go
};

struct State
{
    ChannelState channel[maxChannels];
    Glide glide[4];       // Threshold, Ratio, Range, Knee as the law sees them now
    bool glideSet = false; // false: the four take the settings' values at once
    bool started = false; // false: the gain has not been set to "closed" yet
};

// The style does not use the shared look-back queues.
double lookBackSeconds() noexcept;

// Called by gain::prepare (not on the audio thread).
void prepare(GainState &state, double sampleRate, int maxBlock);

// Called by gain::reset: the style's memory as in a new instance.
void reset(GainState &state) noexcept;

// Called by gain::carryHistory after the shared memory has been carried over.
void carryHistory(const GainState &from, GainState &to) noexcept;

// The Style control moved while audio plays. `enter` starts this style as a
// new instance (that is what the reference does, see GateGainGuitar.cpp);
// `leave` writes this style's level and gain into the shared memory
// (GateGain.h says what the others read).
void enter(GainState &state) noexcept;
void leave(GainState &state) noexcept;

// One block in this style: exactly the contract of gain::process (GateGain.h).
void process(GainState &state, const UserSettings &settings, const float *const *trigger, float *const *gain,
             int numChannels, int numSamples, bool notesHeld) noexcept;

// The contract of gain::staticGainDb for this style.
float staticGainDb(const UserSettings &settings, float levelDb, bool previouslyOpen) noexcept;

// For this style's fitting tools only (Tests/GainChecksGuitar.cpp), never called
// by the plug-in: the style's numbers by name. `toolParameterName(i)` lists the
// names (nullptr past the end); `setToolParameter` returns false for an
// unknown name.
const char *toolParameterName(int index) noexcept;
double toolParameter(const char *name) noexcept;
bool setToolParameter(const char *name, double value) noexcept;
} // namespace guitar
} // namespace adig::gain
