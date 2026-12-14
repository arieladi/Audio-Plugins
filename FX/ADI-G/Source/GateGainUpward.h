#pragma once
// The Upward style of ADI-G's gain computer: everything the gain does while the
// Style control stands on Upward (how the trigger is read, the static law, the
// timing, how the two channels are linked, what a held MIDI note does).
//
// This file, GateGainUpward.cpp and GateGainUpwardFitted.inc belong to the builder
// of the Upward style, who may rewrite all three completely. GateGain.cpp (frozen)
// calls the functions below and nothing else of this style. Do not change their
// names or signatures; State and everything in the .cpp are yours.
//
// The style keeps its gate in memory of its own (State below); GateGainUpward.cpp
// says how it works.
#include "GateGainFit.h"
#include "GateSettings.h"
#include <vector>

namespace adig::gain
{
struct GainState; // GateGain.h

namespace upward
{
// The loudest value of the last N samples (a queue whose values only fall).
struct HoldWindow
{
    std::vector<double> value;
    std::vector<long long> index;
    int head = 0, count = 0;
};

// One channel of the style: the gain as a factor (1 = no change), the slow
// follower the closing leans on (a factor too), the quick follower of the
// held aim that brakes the closing, and the hold window of the aim.
struct ChannelState
{
    double gain = 1.0;
    double slow = 1.0;
    double quick = 1.0;
    double lastAbs = -1.0, lastAim = 1.0; // the law is only worked out when the trigger sample changed
    HoldWindow hold;
};

// This style's own memory: one of these sits in every GainState (as
// GainState::upward), so there is one per stream of trigger signal and rate.
struct State
{
    ChannelState channel[maxChannels];
    long long clock = 0; // samples processed
};

// The fitted numbers of the style (GateGainUpwardFitted.inc, written by
// fit/upward/pipeline.py). GateGainUpward.cpp says what each one does.
struct Fit
{
#define ADIG_UPWARD_NUMBER(name) float name;
#include "GateGainUpwardNumbers.h"
#undef ADIG_UPWARD_NUMBER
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

// For this style's fitting tools only (Tests/GainChecksUpward.cpp), never called
// by the plug-in: read and replace the style's numbers in this process. Yours
// to change or remove together with the tools.
const Fit &fitForTools() noexcept;
void setFitForTools(const Fit &fit) noexcept;
// The name and the address of every number of a Fit, for the tools.
int fitNumberCount() noexcept;
const char *fitNumberName(int i) noexcept;
float &fitNumber(Fit &fit, int i) noexcept;
} // namespace upward
} // namespace adig::gain
