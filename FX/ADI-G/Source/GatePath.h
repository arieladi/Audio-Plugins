#pragma once
// The signal path of ADI-G: everything that happens to the audio around the
// gain computer. It owns Input and Output Level and Pan, Wet and Dry Level and
// Pan, Mid/Side, where the trigger comes from (External Key), the key filters
// and Listen to Key, Lookahead, Oversampling, Bypass, what Expert Mode
// switches off among these, and the latency reported to the host. It asks the
// gain computer (GateGain.h) for the gain and applies it; it does not decide
// how large the gain is or how it moves in time.
//
// See CLEAN-ROOM.md in the folder above for what each function must achieve.
//
// Rules: plain C++20 and the standard library only (no JUCE), so this file
// builds on its own. Everything except prepare and keyFilterResponseDb runs on
// the audio thread: no allocation, no locks, no system calls, no exceptions
// there.
#include "GateGain.h"
#include <array>
#include <vector>

namespace adig::path
{
// One call of process: a piece of a host block.
struct Block
{
    // The plug-in's main bus: numChannels planes of numSamples samples, input
    // on entry, the plug-in's output on return.
    float *const *main = nullptr;
    // The key input bus: keyChannels planes of numSamples samples, or nullptr
    // when the host gave no key bus (keyChannels is then 0). Never overlaps
    // main: the shell hands over its own copy.
    const float *const *key = nullptr;
    int numChannels = 2; // 1 or 2
    int keyChannels = 0; // 0, 1 or 2
    int numSamples = 0;  // 1 to the maxBlock given to prepare
    // At least one MIDI note is held down during this piece (whatever the
    // MIDI Trigger control says). The shell splits host blocks at note events,
    // so this never changes inside a call.
    bool notesHeld = false;
    // The host called its own bypass for this block (the Bypass button is in
    // the settings).
    bool hostBypassed = false;
    // For the editor's gain display, or both nullptr: per sample of this
    // piece, the lowest and the highest gain factor applied to any channel at
    // that sample (1 where the gate does nothing or the plug-in is bypassed).
    float *gainLow = nullptr;
    float *gainHigh = nullptr;
};

namespace detail
{
// One half-band low-pass, used for one doubling of the rate and for the
// matching halving. `half` is the number of taps of the odd polyphase branch
// and also the delay of one up-and-down pair, in samples at the lower rate.
struct Halfband
{
    int half = 0;
    std::vector<float> up;   // half / 2 folded taps of the interpolator's odd branch
    std::vector<float> down; // half / 2 folded taps of the decimator's odd branch
    float downCentre = 0.5f; // centre tap of the decimator
};

// Doubles the rate of one channel. Keeps `half` input samples of history.
struct UpStage
{
    std::vector<float> buffer;
};

// Halves the rate of one channel.
struct DownStage
{
    std::vector<float> even;
    std::vector<float> odd;
};

// A delay line with a fixed capacity; the delay may change between blocks.
struct Delay
{
    std::vector<float> data;
    int mask = 0;
    int position = 0;
};

// A value that moves to its target in a straight line.
struct Ramp
{
    float value = 0.f;
    float start = 0.f;
    float target = 0.f;
    int length = 1;
    int left = 0;
};

// One key filter (high-pass or low-pass): identical sections in series.
struct KeyFilter
{
    static constexpr int maxSections = 8;
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double frequency = -1.0;
    bool active = false;
    std::array<std::array<double, 2 * maxSections>, maxChannels> memory{};
};
} // namespace detail

// Memory the path keeps between blocks. The shell owns exactly one.
struct PathState
{
    double hostRate = 48000.0;
    int maxBlock = 0;

    // Set up once per prepare.
    int lookaheadLatency = 0; // samples at the host rate
    int levelRampSteps = 1;
    int panRampSteps = 1;
    int listenFadeSteps = 1;
    int bypassFadeSteps = 1;
    detail::Halfband stage1;
    detail::Halfband stage2;

    // One gain computer per rate: host rate, 2x, 4x.
    std::array<gain::GainState, 3> gainState;

    // What the audio passes through.
    std::array<detail::Delay, maxChannels> inputDelay;     // the untouched input, late by the latency
    std::array<detail::Delay, maxChannels> lookaheadDelay; // the processed input, late by the look-ahead
    std::array<detail::Delay, maxChannels> triggerDelay;   // the trigger, at the processing rate
    std::array<detail::UpStage, maxChannels> audioUp1, audioUp2, triggerUp1, triggerUp2;
    std::array<detail::DownStage, maxChannels> audioDown1, audioDown2;
    detail::KeyFilter highPass, lowPass;

    // Working memory for one block.
    std::array<std::vector<float>, maxChannels> late;    // the input, late by the latency
    std::array<std::vector<float>, maxChannels> wet;     // the path that gets the gain, host rate
    std::array<std::vector<float>, maxChannels> trigger; // host rate
    std::array<std::vector<float>, maxChannels> listen;  // host rate
    std::array<std::vector<float>, maxChannels> twice;   // 2x rate, between the stages
    std::array<std::vector<float>, maxChannels> audioOs; // processing rate
    std::array<std::vector<float>, maxChannels> triggerOs;
    std::array<std::vector<float>, maxChannels> gainOs;
    std::array<std::vector<float>, 2> factor; // a level and pan course for two channels
    std::vector<float> fade;

    // Controls that move in a straight line when changed while playing.
    detail::Ramp inputLevel, outputLevel, wetLevel, dryLevel;
    detail::Ramp inputPan, outputPan, wetPan, dryPan;

    // Where the path is.
    bool started = false;     // false until the first block after prepare or reset
    int oversampling = 0;     // the setting the memory above belongs to
    bool lookaheadOn = false; // the same
    int bypassPosition = 0;   // 0 .. bypassFadeSteps; at the end only the late input is heard
    int bypassWait = 0;       // samples left before the fade back from bypass starts
    bool wetIdle = false;     // fully bypassed: the wet path is not run
    int wetPosition = 1;      // 0 .. listenFadeSteps: share of the processed signal; the rest is the key
};

// Called when the host prepares playback, not on the audio thread: set up for
// this host rate and for blocks of up to maxBlock samples, for every setting
// of every control (the user may change Oversampling or Lookahead while audio
// plays, and nothing may be allocated then). Prepares the gain computer
// state(s) the path uses. Leaves the state as after reset.
void prepare(PathState &state, double hostRate, int maxBlock);

// The host reset, the transport jumped or a project was loaded: nothing from
// before may sound on into new audio. Resets the gain computer state(s) too.
void reset(PathState &state) noexcept;

// The latency, in samples at the host rate, that the plug-in reports to the
// host with these settings. The shell asks at the start of every host block
// and again when a MIDI controller moved a control inside the block, and
// tells the host when the answer changes. The answer may depend only on the
// settings (not on the audio), and a bypassed plug-in gives its input back
// late by exactly this many samples.
int latencySamples(const PathState &state, const UserSettings &settings) noexcept;

// One piece of audio, in place: turn the plug-in's input into its output for
// every combination of the controls listed at the top of this file. Calls
// gain::process for the gain.
void process(PathState &state, const UserSettings &settings, const Block &block) noexcept;

// For the editor's key filter display, not on the audio thread: the level
// change in dB that Key High Pass and Key Low Pass together give the trigger
// at frequencyHz, at this host rate, with these settings (0 where they leave
// it alone, negative where they lower it).
float keyFilterResponseDb(const UserSettings &settings, double hostRate, float frequencyHz) noexcept;
} // namespace adig::path
