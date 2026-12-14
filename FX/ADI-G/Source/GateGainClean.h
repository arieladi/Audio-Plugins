#pragma once
// The Clean style of ADI-G's gain computer: everything the gain does while the
// Style control stands on Clean (how the trigger is read, the static law, the
// timing, how the two channels are linked, what a held MIDI note does).
//
// This file, GateGainClean.cpp and GateGainCleanFitted.inc belong to the builder
// of the Clean style. GateGain.cpp (frozen) calls the functions below and
// nothing else of this style.
//
// The detector, the opening pole and the gain itself are kept in the memory
// the styles share (GainState::channel, see GateGain.h) with the meaning of its
// members unchanged, so a change of Style while audio plays goes on from there
// in both directions. What only this style has (how long the gate has been
// open, the slow parts of its closing) is in State below.
#include "GateSettings.h"

namespace adig::gain
{
struct GainState; // GateGain.h

namespace clean
{
// The control values at which the tables below are given. Between them the
// numbers follow straight lines; outside, the nearest one holds.
inline constexpr int attackPoints = 10;
inline constexpr int ratioPoints = 5;
inline constexpr int rangePoints = 8;
inline constexpr float attackGridMs[attackPoints] = {0.f, 0.1f, 0.3f, 1.f, 3.f, 10.f, 30.f, 100.f, 300.f, 1000.f};
inline constexpr float ratioGrid[ratioPoints] = {1.5f, 2.f, 3.f, 4.f, 6.f};
inline constexpr float rangeGridDb[rangePoints] = {3.f, 6.f, 12.f, 20.f, 35.f, 50.f, 70.f, 100.f};

// Every fitted number of the style. All of them are measured from the
// reference's recordings by fit/clean/pipeline.py, which writes
// GateGainCleanFitted.inc; this struct only says what each one means.
struct Fit
{
    // Detector: the rectified trigger, followed with a short rise and a fall
    // that grows with Hold; the level is the loudest value of the follower
    // over a look-back window that also grows with Hold.
    float detRiseMs;
    float detFallMs;        // at Hold 0
    float detFallPerHoldMs; // added per ms of Hold
    float windowMs;         // at Hold 0
    float windowPerHoldMs;  // added per ms of Hold
    float levelTrimDb;      // added to the detected level (0: the follower's own under-read is all there is)
    float underRead1kDb;    // a steady 1 kHz sine reads this far under its peak (display curve)

    // Static law: gain dB = offsetDb - slope * (distance below the threshold),
    // never above 0 dB, never below -(Range - floorLiftDb). With Knee the line
    // starts flat at the threshold and reaches its slope one knee width below
    // it (the closed gain of Ratio 2, Knee 12 and the rising ramp of Ratio 100,
    // Knee 12 both give exactly the slope of the ratio beyond the knee).
    float offsetDb;
    float hystDb;      // an open gate lets go when the level is this far under the threshold
    float floorLiftDb; // a closed gate stands this far above -Range

    // Opening, per Attack value: one pole on the gain factor with the time
    // constant attTauMs, aiming at the law's value, which stands offsetDb above
    // 0 dB for a key above the threshold, and cut off at 0 dB; then a last
    // smoothing pole attTau2Ms. (A wait before the opening and an aim above the
    // offset were tried in the fit: both came out as zero at every Attack.)
    float attTauMs[attackPoints];
    float attTau2Ms[attackPoints];

    // Closing. The gain is the law's value plus two excesses above it, a
    // slow one and a fast one, each dying away with its own pole. Whenever the
    // law's value drops, the drop is shared out between the two by the
    // charge: the charged share goes to the slow excess, the rest to the fast
    // one (so the gain itself never jumps).
    //   effective release = Release + relRatioExtraMs (per Ratio: low ratios
    //                       close as if the Release were longer)
    //   fast pole  = relFastMs + relFastPerMs * effective release
    //   slow pole  = (relSlowMs + relSlowPerMs * effective release) * relRangeScale (per Range)
    //   last pole  = relRoundMs + relRoundPerMs * effective release: rounds the
    //                start of every closing (the gain on its way down passes
    //                through it last)
    //   wait       = relWaitMs + relWaitPerMs * effective release: a gate that has let go
    //                stays fully open this long before it starts to close (the
    //                wait is not restarted by the level coming back above
    //                the let-go level, only by a new opening: the low tones
    //                of the falling ramps show that)
    // The charge (0 to 1) rises only while the gate is fully open and has
    // been so for chargeDelayMs; then at a fixed rate, from 0 to 1 in
    // chargeRiseMs + chargeRisePerMs * effective release. It rises as far as
    // the law's value stands above 0 dB, as a share of offsetDb: all the way
    // for a key that reached the threshold (or Ratio 1), only part of the way
    // for a key a little under the threshold that the law opens fully anyway
    // (the 0 dBFS section under Threshold 0 dB closes about half fast; a key
    // 9 dB under the threshold with Knee 12, Ratio 2 closes all fast). The
    // time open is kept in an open-time memory which counts up while the gate
    // is fully open and is forgotten with chargeLeakMs while it is not (two
    // 20 ms bursts 100 ms apart close more slowly than one). While the gate is not
    // fully open the charge dies away with the slow pole. So after a short
    // burst the gate closes with the fast pole, after a long sound with the
    // slow one; a gate that was only partly open (a key under the threshold),
    // or one whose Range is turned up while it is closed, closes fast.
    float relFastMs;
    float relFastPerMs;
    float relSlowMs;
    float relSlowPerMs;
    float relRoundMs;
    float relRoundPerMs;
    float relWaitMs;
    float relWaitPerMs;
    float chargeDelayMs;
    float chargeLeakMs;
    float chargeRiseMs;
    float chargeRisePerMs;
    float relRatioExtraMs[ratioPoints];
    float relRangeScale[rangePoints];

    // The tail: a small share of every drop of the law's value dies away much
    // more slowly than the rest (it shows 45 to 50 dB down, for a second or
    // more after the gate has closed). Share = tailShare + tailSharePerCharge
    // * charge; pole = tailMs + tailPerMs * effective release.
    float tailShare;
    float tailSharePerCharge;
    float tailMs;
    float tailPerMs;
};

// This style's own memory: one of these sits in every GainState (as
// GainState::clean). The detector, the opening pole and the gain are kept in
// the shared memory (GainState::channel); what is here is the charge and the
// slow excess of the closing, how long the gate has been fully open, and the
// wait after it lets go.
struct State
{
    double openTime[maxChannels] = {0.0, 0.0}; // seconds fully open, forgotten slowly while not (at most the charge delay)
    double charge[maxChannels] = {0.0, 0.0};     // 0 to 1: the share of a drop that closes slowly
    double slowExcess[maxChannels] = {0.0, 0.0}; // the slow part of the gain above the law's value (a factor)
    double tailExcess[maxChannels] = {0.0, 0.0}; // the tail's part
    double lawBefore[maxChannels] = {0.0, 0.0};  // the law's value (at most 1) at the last sample
    double wait[maxChannels] = {-1.0, -1.0}; // seconds since the gate let go, while it still waits (-1: not waiting)
    bool lawValid = false;                       // false: take lawBefore from the gain at the next block
};

// The longest look-back the style needs from the shared window queues
// (GainChannel::window), in seconds.
double lookBackSeconds() noexcept;

// Called by gain::prepare (not on the audio thread) after the shared memory
// has been sized and before the reset that ends it.
void prepare(GainState &state, double sampleRate, int maxBlock);

// Called by gain::reset: the shared memory has been cleared already.
void reset(GainState &state) noexcept;

// Called by gain::carryHistory after the shared memory has been carried over.
void carryHistory(const GainState &from, GainState &to) noexcept;

// The Style control moved while audio plays (see GateGain.h). The gate itself
// is in the shared memory; entering, the slow state starts from the gain the
// last style left.
void enter(GainState &state) noexcept;
void leave(GainState &state) noexcept;

// One block in this style: exactly the contract of gain::process (GateGain.h).
// numChannels is 1 or 2 and numSamples is at least 1 here.
void process(GainState &state, const UserSettings &settings, const float *const *trigger, float *const *gain,
             int numChannels, int numSamples, bool notesHeld) noexcept;

// The contract of gain::staticGainDb for this style.
float staticGainDb(const UserSettings &settings, float levelDb, bool previouslyOpen) noexcept;

// For this style's fitting tools only (Tests/GainChecksClean.cpp), never called
// by the plug-in: read and replace the style's numbers in this process.
const Fit &fitForTools() noexcept;
void setFitForTools(const Fit &fit) noexcept;
} // namespace clean
} // namespace adig::gain
