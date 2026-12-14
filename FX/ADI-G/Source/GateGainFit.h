#pragma once
// The fitted numbers of the gain computer, one set per style.
//
// Every value here is measured from the reference's recordings by the scripts
// in ../fit (see fit/README-gain.md). The values of Classic and Ducking are in
// GateGainFitted.inc, which fit/pipeline.py writes; do not edit that file by
// hand. This header only says what each number means.
//
// Round 2: this header is frozen. Clean, Vocal, Guitar and Upward start with
// one StyleFit each, in a file of their own (GateGainCleanFitted.inc and so
// on, written by fit/clean/pipeline.py and so on); the builder of such a style
// may stop using StyleFit and the grids below altogether.
#include "GateSettings.h"

namespace adig::gain
{
inline constexpr int fitAttackPoints = 10;
inline constexpr int fitReleasePoints = 9;
inline constexpr int fitHoldPoints = 7;

// The control values at which the timing was measured (the same for all styles).
inline constexpr float fitAttackGridMs[fitAttackPoints] = {0.f, 0.1f, 0.3f, 1.f, 3.f, 10.f, 30.f, 100.f, 300.f, 1000.f};
inline constexpr float fitReleaseGridMs[fitReleasePoints] = {0.f, 3.f, 10.f, 30.f, 100.f, 300.f, 1000.f, 2500.f, 5000.f};
inline constexpr float fitHoldGridMs[fitHoldPoints] = {0.f, 2.f, 10.f, 20.f, 50.f, 100.f, 250.f};

struct StyleFit
{
    // Level detector: a peak follower on the rectified trigger with its own
    // rise and fall time constants, then the loudest value of the last
    // "window" (below) is taken, so a steady tone gives a steady level.
    float detAttackMs;
    float detReleaseMs;
    float levelTrimDb;   // added to the detected level (what the follower does not explain)
    float underRead1kDb; // a steady 1 kHz sine is read this far below its peak (for the display curve)
    // Frequency weighting of the trigger before the detector: the trigger plus
    // weightGainDb times its high-passed copy (fourth order, corner weightHz).
    // 0 dB or less than that: no weighting.
    float weightGainDb;
    float weightHz;
    // 1: the timing smooths the gain as a linear factor; 0: in dB.
    float linearTiming;
    // A held MIDI note acts like a steady trigger of this level (dBFS).
    float midiLevelDb;

    // Static law: gain = offsetDb + slope * (level - threshold), limited by Range.
    float offsetDb;
    // Once the level has reached the threshold the gate stays open until the level is this
    // far below the threshold.
    float hystDb;
    // A closed gate stands this far above -Range.
    float floorLiftDb;
    // Knee: the slope grows from 0 at the threshold to slope + slope^2 * knee / kneeGain
    // one knee width away, and is never steeper than kneeMaxSlope.
    float kneeGain;
    float kneeMaxSlope;
    // The bend starts this fraction of the knee width before the threshold (0.5: centred on it).
    float kneeLead;

    // Opening (the gain moves towards "signal present"): after attDelayMs, one
    // pole with the time constant attTauMs (in dB, or on the linear factor, see
    // linearTiming). A gate's pole may rise above "fully open" (0 dB), up to
    // offsetDb + attOverDb; the gain itself stops at 0 dB.
    float attDelayMs[fitAttackPoints];
    float attTauMs[fitAttackPoints];
    float attOverDb[fitAttackPoints];
    // In some styles the Attack control also slows the detector: after the
    // look-back window the level rises with this time constant (0: at once).
    float attLevelRiseMs[fitAttackPoints];
    // A second pole on the way up, after the cut (0: none).
    float attTau2Ms[fitAttackPoints];

    // Closing: the detector's look-back window, then two poles: the first is
    // the release side of the opening pole and works on the law before it is
    // cut off at "fully open", the second works after the cut.
    // The first pole has the time constant relTauAMs while it is more than
    // relSlowZoneDb away from its aim, and slows down evenly to relTauSlowMs
    // as it gets there. Measured along Release with Hold at 2 ms.
    float relWindowMs[fitReleasePoints];
    float relTauAMs[fitReleasePoints];
    float relTauBMs[fitReleasePoints];
    float relTauSlowMs[fitReleasePoints];
    float relSlowZoneDb[fitReleasePoints];
    // Measured along Hold with Release at 100 ms, relative to Hold 2 ms.
    float holdWindowExtraMs[fitHoldPoints]; // added to the window
    float holdTauAScale[fitHoldPoints];     // factors on the two poles
    float holdTauBScale[fitHoldPoints];
    float holdTauSlowExtraMs[fitHoldPoints]; // added to relTauSlowMs
    float holdSlowZoneScale[fitHoldPoints];
    float holdDetFallScale[fitHoldPoints]; // factor on the detector's fall (detReleaseMs)
};

// The numbers of Classic or of Ducking (any other style: Classic's; the four
// other styles keep theirs in their own files).
const StyleFit &styleFit(Style style) noexcept;

// For the fitting tools only (never called by the plug-in): replace Classic's
// or Ducking's numbers in this process. Does nothing for another style.
void setStyleFitForTools(Style style, const StyleFit &fit) noexcept;

// The static law alone (Classic and Ducking): the gain in dB a detected level settles at.
// `open` says the gate was fully open before (the closing curve).
float staticLawDb(const UserSettings &settings, float detectedLevelDb, bool open) noexcept;

// The longest look-back window the detector may ever use, in seconds (prepare
// sizes its queue for the longest window in the fitted tables, up to this).
inline constexpr double maxWindowSeconds = 1.0;
} // namespace adig::gain
