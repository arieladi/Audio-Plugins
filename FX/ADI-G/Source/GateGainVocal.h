#pragma once
// The Vocal style of ADI-G's gain computer: everything the gain does while the
// Style control stands on Vocal (how the trigger is read, the static law, the
// timing, how the two channels are linked, what a held MIDI note does).
//
// This file, GateGainVocal.cpp and GateGainVocalFitted.inc belong to the builder
// of the Vocal style, who may rewrite all three completely. GateGain.cpp (frozen)
// calls the functions below and nothing else of this style. Do not change their
// names or signatures; State and everything in the .cpp are yours.
//
// What the style does is told at the top of GateGainVocal.cpp. It keeps its gate
// in memory of its own (State below) and uses of the shared memory only the
// look-back queue of each channel (GainChannel::window and clock).
#include "GateGainFit.h"
#include "GateSettings.h"
#include <vector>

namespace adig::gain
{
struct GainState; // GateGain.h

namespace vocal
{
// This style's own memory: one of these sits in every GainState (as
// GainState::vocal), so there is one per stream of trigger signal and rate.
struct State
{
    // The loudest value of the last N samples (a queue whose values only fall), sized in prepare.
    struct Queue
    {
        std::vector<double> value;
        std::vector<long long> index;
        int head = 0, count = 0;
    };
    struct Channel
    {
        Queue latch;                        // the level over the latch's own, shorter look-back
        double z[4] = {0.0, 0.0, 0.0, 0.0}; // the treble high-pass of this trigger channel
        double gain = 1.0;                  // the gain, a linear factor
        double treble = 0.0;                // the follower on the signed treble copy (slows the opening)
        double trebleLift = 0.0, riseFrom = 0.0; // above 48 kHz: what a sudden rise is caught higher by, and where it began
        bool rising = false;                // the follower rose at the last sample
        double trebleMean = 0.0;            // mean size of the treble lately (quickens the start of a closing)
        double linger = 0.0;                // "the key has only just gone" (slows the closing)
        double young = 1.0;                 // 1 when a closing begins, falling during it (a closing starts quicker)
        double slow = 0.0;                  // the aim, falling back slowly (the bound of the last stretch)
        double lastTreble = -1.0, lastShare = 0.0; // the treble's share of the quick start is kept while it stands still
        double lastLoudest = -1.0, lastAim = 1.0; // the law's answer is kept while the level stands still
        bool open = false;                  // fully open and not let go since
    };
    Channel channel[maxChannels];
    bool started = false; // false until the first block in this style
};

// The longest look-back the style needs from the shared window queues
// (GainChannel::window), in seconds: GateGain.cpp sizes them for the largest
// answer of all styles (never more than maxWindowSeconds). 0 if the style does
// not use them.
double lookBackSeconds() noexcept;

// Called by gain::prepare (not on the audio thread) after the shared memory
// has been sized and before the reset that ends it: size your own buffers for
// this rate (state.sampleRate) and block size here.
void prepare(GainState &state, double sampleRate, int maxBlock);

// Called by gain::reset: your own memory as in a new instance. The shared
// memory has been cleared already.
void reset(GainState &state) noexcept;

// Called by gain::carryHistory after the shared memory has been carried over:
// copy what of your own memory does not depend on the rate.
void carryHistory(const GainState &from, GainState &to) noexcept;

// The Style control moved while audio plays. `enter` is called before the
// first block in this style, `leave` after the last one (before the next
// style's `enter`). Neither is called for the first block after prepare or
// reset: then GainState::fresh is still true. The style before and the style
// after continue from the shared memory, which GateGain.h describes. A style
// that keeps its gate in memory of its own takes what it needs from the shared
// memory in `enter` and writes its state back there in `leave`. Nothing to do
// while the style works on the shared memory itself.
void enter(GainState &state) noexcept;
void leave(GainState &state) noexcept;

// One block in this style: exactly the contract of gain::process (GateGain.h).
// numChannels is 1 or 2 and numSamples is at least 1 here.
void process(GainState &state, const UserSettings &settings, const float *const *trigger, float *const *gain,
             int numChannels, int numSamples, bool notesHeld) noexcept;

// The contract of gain::staticGainDb for this style.
float staticGainDb(const UserSettings &settings, float levelDb, bool previouslyOpen) noexcept;

// For this style's fitting tools only (Tests/GainChecksVocal.cpp), never called
// by the plug-in: replace one of the style's fitted numbers in this process, by
// its name in GateGainVocalFitted.inc. False if there is no such number.
bool setNumberForTools(const char *name, float value) noexcept;
} // namespace vocal
} // namespace adig::gain
