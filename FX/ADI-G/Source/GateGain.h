#pragma once
// The gain computer of ADI-G: how the trigger signal is turned into the gain
// the gate applies. It owns everything about the size and the timing of that
// gain: Threshold, Ratio, Range, Knee, Style, Attack, Release, Hold, the
// upward pair, how Key Level and Key Mix link the two channels, and what a
// held MIDI note does. It never touches the audio itself: the path
// (GatePath.h) feeds it the trigger and applies the gain it returns.
//
// See CLEAN-ROOM.md in the folder above for what each function must achieve.
//
// Rules: plain C++20 and the standard library only (no JUCE), so this file
// builds on its own. Everything except prepare runs on the audio thread: no
// allocation, no locks, no system calls, no exceptions there.
//
// Round 2: Classic and Ducking are worked out in GateGain.cpp; each of the four
// other styles has files of its own (GateGainClean.h and so on) that
// GateGain.cpp calls. This file and GateGain.cpp are frozen in round 2.
#include "GateGainClean.h"
#include "GateGainGuitar.h"
#include "GateGainUpward.h"
#include "GateGainVocal.h"
#include "GateSettings.h"
#include <vector>

namespace adig::gain
{
// Memory the gain computer keeps between blocks for ONE stream of trigger
// signal (one or two channels) at ONE sample rate. The path owns as many of
// these as it needs. Add, change or remove members freely; buffers may be
// std::vector members sized in prepare. The members below serve the
// placeholder only.
// The loudest value of the last N samples, kept in a queue whose values only
// fall (each sample costs a constant amount of work on average).
struct MaxWindow
{
    std::vector<double> value;
    std::vector<long long> index;
    int head = 0;  // position of the oldest entry (the loudest)
    int count = 0; // entries in use
};

struct GainChannel
{
    double env = 0.0;       // the peak follower, linear
    double env2 = 0.0;      // the level after its slow rise (styles that have one), linear
    MaxWindow window;       // its loudest value over the look-back window
    long long clock = 0;    // samples processed
    double lastLoudest = -1.0, lastLevelDb = -400.0; // the level in dB is kept while it stands still
    double attWait = 0.0;   // seconds an opening has waited so far
    double sA = 0.0;        // first pole: the law before it is cut off (dB, or a factor)
    double out = 0.0;       // second pole: the gain (dB or factor, as "amount of signal present")
    double lastOut = 1.0e30; // the value lastGain was computed from
    float lastGain = 1.f;
    bool open = false;      // the gate reached "fully open" and has not closed since
    bool linear = false;    // sA and out are factors, not dB
    double lastAim = 1.0e30, lastAimUnit = 0.0; // the aim in dB and as a factor
};

// One second-order section of the trigger weighting (transposed direct form 2).
struct WeightSection
{
    double z1 = 0.0, z2 = 0.0;
};

// The members up to `weight` are the shared memory: the chain of Classic and
// Ducking works on them, and so does each other style as long as its builder
// has not given it memory of its own. When the Style control moves while audio
// plays, the next style goes on from what the last one left there. What
// Classic and Ducking read of it at their first block after another style:
//   fresh              true: nothing processed since prepare / reset; they then
//                      start from "closed" (and set it false)
//   channel[c].env     the peak follower's value (linear, the rectified trigger
//                      after Key Mix and Key Level)
//   channel[c].env2    the detected level (linear) at the end of the last block
//   channel[c].window  the follower's recent values (pushWindow in GateGain.cpp)
//                      and channel[c].clock, the sample count they are indexed by
//   channel[c].sA      the gain before it is cut off at "fully open", and
//   channel[c].out     the gain, both as "amount of signal present": in dB, or
//                      as a factor while channel[c].linear is true (a style
//                      that finds the other unit converts both on its own)
//   channel[c].open    the gate reached "fully open" and has not let go since
//   channel[c].attWait seconds an opening has waited so far
//   weight[c][..]      the memory of the trigger weighting (cleared by every
//                      block of a style that has none)
// A style with memory of its own (GainState::clean and so on) keeps these
// members sensible in its `leave` and reads them in its `enter`.
struct GainState
{
    double sampleRate = 48000.0; // rate of the trigger and gain signals, in Hz
    int maxBlock = 0;            // largest numSamples process will be given
    bool fresh = true;           // no block processed since prepare / reset
    GainChannel channel[maxChannels];
    WeightSection weight[maxChannels][2]; // per trigger channel
    int lastStyle = -1;          // the Style of the last block processed (-1: none since prepare / reset)
    // Each style's own memory (GateGainClean.h and so on); each belongs to that style's builder.
    clean::State clean;
    vocal::State vocal;
    guitar::State guitar;
    upward::State upward;
};

// Called when the host prepares playback, not on the audio thread. sampleRate
// is the rate at which process will be called for this state: the host rate,
// or a multiple of it if the path runs the gain computer oversampled (44100 Hz
// up to 4 x 96000 Hz for what is compared with the pack; a host may ask for
// any rate, and prepare must not fail there). Leaves the state as after reset.
void prepare(GainState &state, double sampleRate, int maxBlock);

// The host reset, the transport jumped or a project was loaded: afterwards the
// state is that of a new instance, one that has not been given any signal yet.
void reset(GainState &state) noexcept;

// The path switched from one rate to another while audio plays (the
// Oversampling control moved): `to` is prepared and reset for its own rate;
// copy over what does not depend on the rate, so the switch is not heard as a
// new start.
void carryHistory(const GainState &from, GainState &to) noexcept;

// One block. trigger[c][i] is the trigger signal for processed channel c
// (c < numChannels, numChannels is 1 or 2; i < numSamples, numSamples is 1 to
// maxBlock): the signal the gate listens to, after the path has chosen its
// source and filtered it, BEFORE Key Level and Key Mix. With Mid/Side on,
// channel 0 is mid and channel 1 is side. gain[c][i] receives the linear
// factor the path multiplies into processed channel c at the same sample
// index i: 1 leaves the audio as it is, below 1 lowers it, above 1 raises it.
// The result must not lag: gain[c][i] may use trigger samples up to and
// including index i, never later ones (the path provides look-ahead by
// delaying the audio). notesHeld says that at least one MIDI note is held
// down during this block (true whatever the MIDI Trigger control says; that
// control is in the settings). trigger and gain never overlap.
void process(GainState &state, const UserSettings &settings, const float *const *trigger, float *const *gain,
             int numChannels, int numSamples, bool notesHeld) noexcept;

// For the editor's transfer display, not on the audio thread: the gain in dB
// that a steady trigger of levelDb (dBFS peak of a sine) settles at with
// these settings. previouslyOpen false: the level was reached from silence;
// true: it was reached from a loud passage. The editor draws both curves.
float staticGainDb(const UserSettings &settings, float levelDb, bool previouslyOpen) noexcept;
} // namespace adig::gain
