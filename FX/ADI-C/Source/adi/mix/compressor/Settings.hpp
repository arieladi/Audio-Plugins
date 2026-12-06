// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

namespace adi::mix::compressor {

enum class KeySource { Internal, External };
enum class LinkMode { Mid, Side, MidToSide, SideToMid };
enum class DetectorMakeupSource { Programme, ExternalKey, Delta };

// Clean compression at the input sample rate, with zero latency. This component
// has no other style, oversampling, lookahead, key EQ, audition or wet/dry
// controls. Its neutral defaults are component defaults, not a factory preset.
struct Settings {
    // Physical units: threshold [-60, 0] dB, ratio [1, 100] (100 is infinity
    // in the dynamic transfer), knee [0, 72] dB, reduction range [0, 60] dB.
    float thresholdDb = 0.0f;
    float ratio = 1.0f;
    float kneeDb = 0.0f;
    float rangeDb = 60.0f;
    // Scale the envelope in dB. At 2, a 3 dB reduction becomes 6 dB.
    float reductionMix = 1.0f;
    // Canonical unit controls, not milliseconds. ControlMapping describes the
    // coupled manual attack/release times; automatic release uses the same unit
    // release control to scale its evolving envelope-dependent duration.
    float attack = 0.5f;
    float release = 0.5f;
    bool autoRelease = false;
    bool autoGain = false;
    // Physical milliseconds [0, 500], fixed until prepare. Hold above float
    // epsilon is admitted only for internal-key, fully linked stereo with Auto
    // controls off. Zero/near-zero Hold retains the existing routing modes.
    float holdMs = 0.0f;
    KeySource keySource = KeySource::Internal;
    // 0 = separate L/R, 1 = linked maximum, 2 = selected M/S detector.
    float stereoLink = 1.0f;
    LinkMode linkMode = LinkMode::Mid;
    // Positive values supply a detector-specific linear make-up gain. Zero
    // uses the standard make-up control. M/S still preserves the dry component.
    float detectorMakeup = 0.f;
    DetectorMakeupSource detectorMakeupSource = DetectorMakeupSource::Programme;
    bool operator==(const Settings &) const = default;
};

[[nodiscard]] bool validSettings(const Settings &) noexcept;

} // namespace adi::mix::compressor
