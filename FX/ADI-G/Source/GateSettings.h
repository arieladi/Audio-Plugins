#pragma once
// What the user has set, as both parts of the sound core see it: every sound
// control of ADI-G in the unit its control shows. The plug-in shell fills one
// UserSettings from the parameters and hands the same values to the path
// (GatePath.h) and to the gain computer (GateGain.h). The shell decides
// nothing about the sound: it copies values and never combines them.
//
// See CLEAN-ROOM.md in the folder above for which part owns which control.
namespace adig
{
// The plug-in is mono or stereo.
inline constexpr int maxChannels = 2;

// Largest block the shell passes in one call (it splits longer host blocks).
inline constexpr int maxBlockSize = 4096;

// The Style control. The numbers are stored in saved projects: do not move them.
enum class Style
{
    classic = 0,
    clean = 1,
    vocal = 2,
    guitar = 3,
    upward = 4,
    ducking = 5
};
inline constexpr int styleCount = 6;

struct UserSettings
{
    // Threshold (-60 to 0 dB) and Upward Threshold (-30 to 0 dB).
    float thresholdDb = -18.f;
    float upwardThresholdDb = -6.f;
    // Ratio (1 to 100, shown as n:1) and Upward Ratio (1 to 3).
    float ratio = 10.f;
    float upwardRatio = 1.5f;
    // Range, 0 to 100 dB.
    float rangeDb = 50.f;
    // Style.
    Style style = Style::classic;
    // Attack (0 to 1000 ms), Release (0 to 5000 ms), Hold (0 to 250 ms).
    float attackMs = 1.f;
    float releaseMs = 100.f;
    float holdMs = 2.f;
    // Knee, 0 to 30 dB.
    float kneeDb = 0.f;
    // Lookahead (0 to 10 ms) and Enable Lookahead.
    float lookaheadMs = 0.f;
    bool lookaheadOn = false;
    // Left / Right Key Level (-36 to +36 dB) and Left / Right Key Mix (-1 to +1).
    float keyLevelLeftDb = 0.f;
    float keyMixLeft = 0.f;
    float keyLevelRightDb = 0.f;
    float keyMixRight = 0.f;
    // External Key: the trigger comes from the key input bus.
    bool externalKey = false;
    // Key Low Pass and Key High Pass, 5 to 30000 Hz.
    float keyLowPassHz = 30000.f;
    float keyHighPassHz = 5.f;
    // Listen to Key.
    bool listenToKey = false;
    // Wet Level and Dry Level as linear amplitudes: the controls show
    // 20 log10(amplitude) in dB, from -inf dB (amplitude 0) to +36 dB.
    float wetAmplitude = 1.f;
    float dryAmplitude = 0.f;
    // Wet Pan and Dry Pan, -1 to +1.
    float wetPan = 0.f;
    float dryPan = 0.f;
    // MIDI Trigger: notes arriving on the MIDI input may trigger the gate.
    bool midiTrigger = true;
    // Oversampling: 0 = Off, 1 = 2x, 2 = 4x.
    int oversampling = 0;
    // Expert Mode.
    bool expertMode = false;
    // Mid/Side (off = Left/Right).
    bool midSide = false;
    // Input Level and Output Level as linear amplitudes (shown in dB, as Wet Level).
    float inputAmplitude = 1.f;
    float outputAmplitude = 1.f;
    // Input Pan and Output Pan, -1 to +1.
    float inputPan = 0.f;
    float outputPan = 0.f;
    // Bypass button. The host's own bypass call arrives separately (GatePath.h).
    bool bypass = false;
};
} // namespace adig
