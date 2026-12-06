// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "FeedbackValve.h"
#include "../adi/mix/compressor/HoldStorage.hpp"
#include "../adi/mix/filters/MatchedSection.hpp"

namespace adic {

// One selected-key lane. The caller supplies a rectified detector sample and
// owns channel selection, gain staging, wet/dry mixing and any post-envelope
// hold.
class LegacyEnvelope {
public:
  enum class Style { Punch = 3, Valve = 7, Classic = 8, Opto = 9, Vocal = 10, Mastering = 11, Bus = 12, Pumping = 13 };
  // Only prepare initializes the shared lookup tables; use it outside the audio
  // callback.
  bool prepare(double sampleRate, int rateMultiplier = 1) noexcept;
  void attachMasteringHistory(adi::mix::compressor::HoldStorage &storage, std::size_t channel) noexcept {
    masteringPeaks = &storage;
    masteringChannel = channel;
  }
  // A timing or threshold change preserves envelope history. A different style
  // starts fresh.
  bool configure(Style, float thresholdDb, float ratio, float rangeDb,
                 float attackNormalized, float releaseNormalized, bool timingAtRest = false) noexcept;
  void beginVocalSpan() noexcept {
    vocalTimingActive = static_cast<float>(first) > vocalRestFloor || static_cast<float>(second) > vocalRestFloor;
  }
  bool vocalDetectorAtRest() const noexcept { return !vocalTimingActive; }
  using KneeFunction = double (*)(const void *, double, float) noexcept;
  void setTransfer(float widthDb, float amount, const void *curve,
                   KneeFunction evaluate) noexcept;
  void reset() noexcept;
  float process(float selectedKeyMagnitude) noexcept;
  static std::array<float, 2> masteringStereoGain(LegacyEnvelope& left, LegacyEnvelope& right,
                                                  float leftKey, float rightKey) noexcept;
  static std::array<float, 2> vocalStereoGain(LegacyEnvelope& left, LegacyEnvelope& right,
                                              float leftKey, float rightKey) noexcept;
  static std::array<float, 2> vocalStereoReduction(LegacyEnvelope& left, LegacyEnvelope& right,
                                                   float leftKey, float rightKey) noexcept;
  static std::array<float, 2> manualVocalStereoGain(LegacyEnvelope&, LegacyEnvelope&, float, float) noexcept;
  static std::array<float, 2> manualVocalStereoReduction(LegacyEnvelope&, LegacyEnvelope&, float, float) noexcept;
  double processReduction(float selectedKeyMagnitude) noexcept;
  float nextValveMix() noexcept { return valveMix.next(); }
  void beginValveSpan() noexcept { valve.beginSpan(); }
  void beginBusSpan() noexcept { busFrame = 0; }
  void setAdaptiveRelease(bool enabled) noexcept {
    adaptiveRelease = enabled;
    valve.setAdaptiveRelease(enabled);
  }
  float reductionDb() const noexcept { return appliedDb; }

private:
  using Ramp = EnvelopeRamp;
  FeedbackValve valve;
  EnvelopeRamp valveMix{1.f, 1.f};
  struct Tables;
  const Tables *tables = nullptr;
  Style currentStyle = Style::Classic;
  double rate = 48000.0;
  float threshold = -30.f;
  float compressionRatio = 4.f;
  float range = 60.f;
  Ramp thresholdRamp, ratioRamp, rangeRamp;
  int movingFrames = 0;
  Ramp attackRamp, releaseRamp, intermediateRamp;
  int movingTimes = 0;
  bool hasProcessed = false;
  float attackControl = -1.f, releaseControl = -1.f;
  double slope = .75;
  float kneeWidth = 0.f, reductionMix = 1.f;
  const void *kneeState = nullptr;
  KneeFunction kneeFunction = nullptr;
  double first = 0., second = 0., finalState = 0.;
  float appliedDb = 0.f;
  double attackSamples = 0., releaseCoefficient = 0.;
  double slowRise = 0., slowFall = 0., attackSpan = 0.;
  double cachedAttackCoefficient = 0.;
  float cachedAttackSamples = -1.f;
  float attackSeconds = 0.f, releaseSeconds = 0.f, intermediateRelease = 0.f;
  float adaptiveSeconds = .1f;
  bool adaptiveRelease{};
  unsigned busFrame{};
  float lastBusError{}, lastBusCurve{1.f};
  float plainRise = 0.f, plainFall = 0.f;
  static constexpr float vocalRestFloor = 1.e-9f;
  bool vocalTimingActive = false;
  float vocalThreshold = 0.f, vocalCeiling = 1.f;
  float lastVocalThreshold = 1.f, lastVocalRange = -1.f;
  float previousVocalAttack = -1.f;
  double vocalAttackStep = 1.;
  adi::mix::compressor::HoldStorage *masteringPeaks = nullptr;
  std::size_t masteringChannel{};
  std::uint32_t masteringWindow{};
  adi::mix::filters::Coefficients masteringLowPass{};
  double masteringZ1{}, masteringZ2{};
  bool masteringFilterReady{};

  float detectDb(float key) const noexcept;
  double excess(float key) const noexcept;
  float forwardTarget(float key) const noexcept;
  double classicFollower(float key) noexcept;
  double releaseFromReduction() const noexcept;
  double attackCoefficient(double samples) noexcept;
  void tickTimes() noexcept;
  float shapedFollower(double &state, float target, float attackTime,
                       float releaseTime, float attackShape, float releaseShape,
                       float releaseCurve = 0.f) const noexcept;
  float masteringFraction(float target) noexcept;
  struct VocalTarget { float slow, chosen; };
  void updateVocalCurve() noexcept;
  VocalTarget vocalTarget(float magnitude) noexcept;
  float vocalFraction(float magnitude) noexcept;
  static std::array<float, 2> manualVocalStereoFraction(LegacyEnvelope&, LegacyEnvelope&, float, float) noexcept;
  template<Style selected, bool rawReduction = false, bool manualVocal = false>
  static std::array<float, 2> fractionStereoGain(LegacyEnvelope&, LegacyEnvelope&, float, float) noexcept;
  double excessFromLevel(float db) const noexcept;
  float selectedFollower(double &state, float target, float attackTime, float releaseTime,
                         float attackShape, float releaseShape) const noexcept;
  float busReleaseCurve(double error) noexcept;
};
} // namespace adic
