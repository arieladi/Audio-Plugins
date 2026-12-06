// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/mix/filters/ProcessingRate.hpp"
#include "LegacyEnvelope.h"
#include "AdaptiveFollower.h"
#include "adi/mix/compressor/detail/EnvelopeCurve.hpp"
#include "EnvelopeMath.h"
#include "PackedEnvelopeMath.h"
#include "EnvelopeExponent.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>

namespace adic {
namespace {
constexpr float logTenPercent = -2.3025851249694824f;
constexpr float logGainPerDb = .115129254758358f;

constexpr float minDurationSamples = .026165800169110298f;

double classicCoefficient(double count) noexcept {
  const float rounded = static_cast<float>(count);
  return rounded <= std::numeric_limits<float>::epsilon()
             ? 1.
             : 1. - std::exp(static_cast<double>(logTenPercent) / rounded);
}
using envelope_math::logAmplitude;
using envelope_math::amplitudeFromLog;
using envelope_math::plainCoefficient;
bool inRange(float value, float lower, float upper) noexcept {
  return std::isfinite(value) && value >= lower && value <= upper;
}
} // namespace

struct LegacyEnvelope::Tables {
  std::array<double, 8193> classic{};
  std::array<double, 8193> classicRelease{}, optoRelease{};
  const EnvelopeExponent &coefficients = EnvelopeExponent::prepare();
  Tables() {
    const adi::mix::compressor::detail::EnvelopeCurve classicCurve(0.f, .372f, .492f, .304f);
    const adi::mix::compressor::detail::EnvelopeCurve optoCurve(.07f, .438f, .771f, .84f);
    double position = -25.;
    double releasePosition = 0.;
    for (std::size_t i = 0; i < 8191; ++i) {
      classic[i] = std::exp(position);
      position += 25. / 8191.;
      classicRelease[i] = classicCurve.value(releasePosition);
      optoRelease[i] = optoCurve.value(releasePosition);
      releasePosition += 4. / 8191.;
    }
    classic[8191] = classic[8192] = 1.;
    classicRelease[8191] = classicRelease[8192] = classicCurve.value(4.);
    optoRelease[8191] = optoRelease[8192] = optoCurve.value(4.);
  }
  double interpolateClassic(double x) const noexcept {
    const double pos = std::clamp(x, -25., 0.) * (8191. / 25.) + 8191.;
    const auto index = static_cast<std::size_t>(pos);
    return classic[index] + (classic[index + 1] - classic[index]) *
                                (pos - static_cast<double>(index));
  }
  float exponential(float x) const noexcept { return coefficients.evaluate(x); }
};

bool LegacyEnvelope::prepare(double sampleRate, int rateMultiplier) noexcept {
  if (!adi::mix::filters::validProcessingRate(sampleRate, rateMultiplier))
    return false;
  static const Tables shared;
  tables = &shared;
  rate = sampleRate;
  const float fs = static_cast<float>(sampleRate);
  masteringWindow = static_cast<std::uint32_t>(static_cast<double>(fs * 10.f) * .001);
  constexpr float hz = 9.999999046325684f;
  const adi::mix::filters::MatchRequest lowPass{{0.,0.,1.}, {0.,1.,1.},
    static_cast<float>((hz + hz) * std::numbers::pi / fs),
    {2.827433388230814, .01413716694115407, .2827433388230814}, std::numbers::pi};
  masteringFilterReady = adi::mix::filters::design(lowPass, masteringLowPass) == adi::mix::filters::Status::Ok;
  valve.prepare(static_cast<float>(rate));
  const float at = attackControl < 0.f ? .5f : attackControl;
  const float rt = releaseControl < 0.f ? .5f : releaseControl;
  attackControl = -1.f;
  reset();
  return configure(currentStyle, threshold, compressionRatio, range, at, rt);
}

bool LegacyEnvelope::configure(Style style, float thresholdDb, float ratio,
                               float rangeDb, float attackNormalized,
                               float releaseNormalized, bool timingAtRest) noexcept {
  if (tables == nullptr ||
      (style != Style::Classic && style != Style::Bus &&
       style != Style::Pumping && style != Style::Valve && style != Style::Vocal && style != Style::Mastering &&
       style != Style::Opto && style != Style::Punch) ||
      !inRange(thresholdDb, -60, 0) || !inRange(ratio, 1, 100) ||
      !inRange(rangeDb, 0, 60) || !inRange(attackNormalized, 0, 1) ||
      !inRange(releaseNormalized, 0, 1))
    return false;
  if (style == Style::Mastering && (!masteringFilterReady || !masteringPeaks ||
      masteringPeaks->maximumFrames() < masteringWindow)) return false;
  if (currentStyle != style)
    reset();
  if (style == Style::Valve) {
    currentStyle = style;
    threshold = thresholdDb;
    compressionRatio = ratio;
    range = rangeDb;
    attackControl = attackNormalized;
    releaseControl = releaseNormalized;
    valve.configure(threshold, compressionRatio, range, attackControl, releaseControl, kneeWidth);
    return true;
  }
  const bool immediate = style == Style::Classic || style == Style::Opto || !hasProcessed;
  const float fs = static_cast<float>(rate);
  thresholdRamp.set(thresholdDb, 360.f, fs, immediate);
  ratioRamp.set(ratio, 99.f, fs, immediate);
  rangeRamp.set(rangeDb, 180.f, fs, immediate);
  movingFrames = std::max({thresholdRamp.remaining(), ratioRamp.remaining(),
                           rangeRamp.remaining()});
  if (movingFrames == 0) {
    threshold = thresholdDb;
    compressionRatio = ratio;
    range = rangeDb;
    slope = ratio == 100.f ? 1. : 1. - 1. / static_cast<double>(ratio);
    if (style == Style::Vocal) updateVocalCurve();
  } else
    ++movingFrames; // Publish the endpoint on the sample after the final increment.
  if (currentStyle == style && attackNormalized == attackControl &&
      releaseNormalized == releaseControl)
    return true;
  currentStyle = style;
  attackControl = attackNormalized;
  releaseControl = releaseNormalized;
  adaptiveSeconds = (releaseControl * releaseControl) * 3.6f + .1f;
  if (style == Style::Vocal) adaptiveSeconds *= .5f;
  const double unitAttack = attackControl;
  const float a = static_cast<float>(unitAttack * unitAttack * unitAttack);
  const float r = static_cast<float>(
      std::tan(static_cast<double>(releaseControl * releaseControl) * 1.2) *
      .38877956936820496);
  if (style == Style::Classic) {
    const double coupledAttack =
        .003 + .997 * std::max(0., static_cast<double>(a) - .001);
    const double coupledRelease =
        (.9 * std::sqrt((std::clamp(coupledAttack, .003, 1.) - .003) / .997)) *
        .13;
    attackSamples = (.003 + .997 * static_cast<double>(a)) * rate;
    attackSpan = (2. * rate - attackSamples) * 10.;
    slowRise = classicCoefficient(100. * attackSamples + .43 * rate);
    slowFall = classicCoefficient(2. * rate - 1.8 * attackSamples);
    releaseCoefficient = classicCoefficient(
        std::max(.004, .04 + 2.46 * static_cast<double>(r) - coupledRelease) *
        rate);
    cachedAttackSamples = -1.f;
  } else if (style == Style::Opto) {
    const double attackTime = .001 + .249 * a;
    const double coupled = .9 * std::sqrt((std::clamp(attackTime, .004, .25) - .004) / .246);
    attackSamples = attackTime * rate;
    attackSpan = .05 * rate - .2 * attackSamples;
    releaseCoefficient = classicCoefficient(std::max(.0005, .005 + 1.195 * r - coupled * .02) * rate);
    slowFall = classicCoefficient(.004 * rate);
    cachedAttackSamples = -1.f;
  } else {
    float attackTime, releaseTime, intermediateTime = 0.f;
    if (style == Style::Bus) {
      attackTime = static_cast<float>(static_cast<double>(a * .25f) + .0003);
      releaseTime = static_cast<float>(static_cast<double>(r * 2.5f) + .015);
      intermediateTime = static_cast<float>(static_cast<double>(r * 2.5f) * .1 + .015);
      plainRise = plainCoefficient(.35f, fs);
      plainFall = plainCoefficient(.8f, fs);
    } else if (style == Style::Mastering) {
      const float variableAttack = a * .25f, variableRelease = r * 2.5f;
      attackTime = static_cast<float>(static_cast<double>(variableAttack) + .00005);
      releaseTime = static_cast<float>(static_cast<double>(variableRelease) + .1);
      intermediateTime = static_cast<float>(std::max(0., .025 - .1 * variableRelease) + variableAttack + .025);
    } else if (style == Style::Vocal) {
      attackTime = static_cast<float>(static_cast<double>(a) * .4);
      releaseTime = std::min(1.f, static_cast<float>(std::sqrt(a) * .5f + static_cast<double>(r) + .005));
      plainRise = plainCoefficient(.25f, fs);
      plainFall = plainCoefficient(.5f, fs);
    } else if (style == Style::Punch) {
      attackTime = static_cast<float>(static_cast<double>(a * .25f) + .0001);
      releaseTime = static_cast<float>(static_cast<double>(r * 2.5f) + .05);
    } else {
      attackTime = a * .25f;
      const float half = (r * 2.5f) * .5f;
      releaseTime = static_cast<float>(static_cast<double>(half) + .025);
      intermediateTime = static_cast<float>(static_cast<double>(half) + .005);
    }
    const bool applyTimesNow = immediate || timingAtRest;
    attackRamp.set(attackTime, 10.f, fs, applyTimesNow);
    releaseRamp.set(releaseTime, style == Style::Vocal ? 1.f : 10.f, fs, applyTimesNow);
    intermediateRamp.set(intermediateTime, 10.f, fs, immediate);
    movingTimes = std::max({attackRamp.remaining(), releaseRamp.remaining(), intermediateRamp.remaining()});
    if (movingTimes != 0)
      ++movingTimes;
    else {
      attackSeconds = attackTime;
      releaseSeconds = releaseTime;
      intermediateRelease = intermediateTime;
      if (style == Style::Pumping || style == Style::Mastering) {
        plainRise = plainCoefficient(attackTime, fs);
        plainFall = plainCoefficient(releaseTime, fs);
      }
    }
  }
  return true;
}

void LegacyEnvelope::reset() noexcept {
  first = second = finalState = 0.;
  vocalTimingActive = false;
  masteringZ1 = masteringZ2 = 0.;
  appliedDb = 0.f;
  busFrame = 0;
  lastBusError = 0.f;
  lastBusCurve = 1.f;
  cachedAttackSamples = -1.f;
  valve.reset();
  valveMix.set(valveMix.target, 2.f, static_cast<float>(rate), true);
  if (hasProcessed && currentStyle != Style::Valve) {
    threshold = thresholdRamp.target;
    compressionRatio = ratioRamp.target;
    range = rangeRamp.target;
    if (currentStyle == Style::Vocal) updateVocalCurve();
    slope = compressionRatio == 100.f ? 1. : 1. - 1. / compressionRatio;
    thresholdRamp.set(threshold, 360.f, static_cast<float>(rate), true);
    ratioRamp.set(compressionRatio, 99.f, static_cast<float>(rate), true);
    rangeRamp.set(range, 180.f, static_cast<float>(rate), true);
    movingFrames = 0;
    if (movingTimes) {
      attackRamp.set(attackRamp.target, 10.f, static_cast<float>(rate), true);
      releaseRamp.set(releaseRamp.target, 10.f, static_cast<float>(rate), true);
      intermediateRamp.set(intermediateRamp.target, 10.f, static_cast<float>(rate), true);
      movingTimes = 1;
      tickTimes();
    }
  }
  hasProcessed = false;
}

void LegacyEnvelope::tickTimes() noexcept {
  const float at = attackRamp.next();
  const float rt = releaseRamp.next();
  if (currentStyle == Style::Pumping || currentStyle == Style::Mastering) {
    if (at != attackSeconds) plainRise = plainCoefficient(at, static_cast<float>(rate));
    if (rt != releaseSeconds) plainFall = plainCoefficient(rt, static_cast<float>(rate));
  }
  attackSeconds = at;
  releaseSeconds = rt;
  intermediateRelease = intermediateRamp.next();
  --movingTimes;
}

float LegacyEnvelope::detectDb(float key) const noexcept {
  return std::max(-180.f,
                  logAmplitude(std::max(key, 1e-10f)) * 8.68588924407959f);
}
void LegacyEnvelope::setTransfer(float widthDb, float amount, const void *curve,
                                 KneeFunction evaluate) noexcept {
  if (currentStyle == Style::Valve) {
    if (widthDb != kneeWidth)
      valve.configure(threshold, compressionRatio, range, attackControl, releaseControl, widthDb);
    valveMix.set(amount, 2.f, static_cast<float>(rate), !hasProcessed);
  }
  kneeWidth = widthDb;
  reductionMix = amount;
  kneeState = curve;
  kneeFunction = evaluate;
}
double LegacyEnvelope::excess(float key) const noexcept {
  return excessFromLevel(detectDb(key));
}
double LegacyEnvelope::excessFromLevel(float db) const noexcept {
  const double delta = static_cast<double>(db) - threshold;
  return kneeWidth > std::numeric_limits<float>::epsilon() && kneeFunction
             ? kneeFunction(kneeState, delta, kneeWidth)
             : delta;
}
float LegacyEnvelope::forwardTarget(float key) const noexcept {
  const float delta = static_cast<float>(excess(key));
  return std::clamp(delta * static_cast<float>(slope), 0.f, range);
}
double LegacyEnvelope::releaseFromReduction() const noexcept {
  const bool opto = currentStyle == Style::Opto;
  const auto& curve = opto ? tables->optoRelease : tables->classicRelease;
  const double position = (finalState * (1. / 48.)) * (8191. / 4.);
  const auto index = static_cast<std::size_t>(position) & 8191u;
  const double value = (curve[index + 1] - curve[index]) * (position - static_cast<double>(index)) + curve[index];
  const double seconds = opto ? .1 - .08 * value : .05 + .7 * value;
  return classicCoefficient((seconds * (.25 + 1.5 * static_cast<double>(releaseControl))) * rate);
}
double LegacyEnvelope::classicFollower(float key) noexcept {
  const float clipped =
      std::min(range, static_cast<float>(excess(key)));
  const double target = std::max(
      0.,
      ((static_cast<double>(clipped) - finalState) * compressionRatio) * slope);
  first += (target > first ? slowRise : slowFall) * (target - first);
  const double followed = std::max(first, target);
  double coeff;
  if (followed > second) {
    const float duration = static_cast<float>(
        attackSamples +
        attackSpan * tables->interpolateClassic(second - followed));
    coeff = attackCoefficient(duration);
  } else coeff = adaptiveRelease ? releaseFromReduction() : releaseCoefficient;
  second += coeff * (followed - second);
  return second + first;
}
double LegacyEnvelope::attackCoefficient(double samples) noexcept {
  const float duration = static_cast<float>(samples);
  if (duration != cachedAttackSamples) {
    cachedAttackCoefficient = classicCoefficient(duration);
    cachedAttackSamples = duration;
  }
  return cachedAttackCoefficient;
}
float LegacyEnvelope::shapedFollower(double &state, float target,
                                     float attackTime, float releaseTime,
                                     float attackShape, float releaseShape,
                                     float releaseCurve) const noexcept {
  const float delta = target - static_cast<float>(state);
  const bool rising = delta > 0.f;
  const float base = rising ? attackTime : releaseTime;
  const float deltaTime = (std::abs(delta) * base) * .1f;
  float duration =
      (rising ? attackShape : releaseShape) * (base - deltaTime) + deltaTime;
  if (!rising && releaseCurve != 0.f)
    duration += tables->exponential(-std::abs(delta)) * releaseCurve;
  const float samples =
      std::max(duration * static_cast<float>(rate), minDurationSamples);
  const float coeff = 1.f - tables->exponential(logTenPercent / samples);
  state += static_cast<double>(coeff * delta);
  return static_cast<float>(state);
}
float LegacyEnvelope::process(float selectedKeyMagnitude) noexcept {
  const double reduction = processReduction(selectedKeyMagnitude);
  const float mix = currentStyle == Style::Valve ? nextValveMix() : reductionMix;
  const float scaled = mix == 1.f ? appliedDb : static_cast<float>(reduction * mix);
  return amplitudeFromLog(-scaled * logGainPerDb);
}
float LegacyEnvelope::selectedFollower(double& state, float target, float attackTime, float releaseTime,
                                       float attackShape, float releaseShape) const noexcept {
  if (adaptiveRelease)
    return advanceAdaptiveFollower(state, target, static_cast<float>(rate), attackTime, adaptiveSeconds,
                                   attackShape, releaseShape, 0.f);
  return shapedFollower(state, target, attackTime, releaseTime, attackShape, releaseShape);
}
float LegacyEnvelope::busReleaseCurve(double error) noexcept {
  const bool anchor = (busFrame++ & 15u) == 0;
  if (error <= -10. || error > -std::numeric_limits<float>::epsilon()) return 0.f;
  const double squared = error * error;
  if (anchor || std::abs(static_cast<double>(lastBusError) - error) > squared * squared * .00001f + .00004f) {
    lastBusError = static_cast<float>(error);
    lastBusCurve = static_cast<float>(tables->interpolateClassic(error));
  }
  return lastBusCurve;
}
float LegacyEnvelope::masteringFraction(float target) noexcept {
  const float peak = masteringPeaks->push(masteringChannel, target, masteringWindow);
  const auto &lp = masteringLowPass;
  const double filtered = lp.b0 * peak + masteringZ1;
  masteringZ1 = lp.b1 * peak - lp.a1 * filtered + masteringZ2;
  masteringZ2 = lp.b2 * peak - lp.a2 * filtered;
  const float held = shapedFollower(first, static_cast<float>(filtered), intermediateRelease, 0.f, 1.f, 1.f, 1.f);
  const auto chosen = std::max(held, target);
  if (adaptiveRelease)
    advanceAdaptiveFollower(second, chosen, static_cast<float>(rate), attackSeconds, adaptiveSeconds, 1.f, 1.f, 0.f);
  else {
    const double delta = static_cast<double>(chosen) - second;
    second += (delta > 0. ? plainRise : plainFall) * delta;
  }
  return std::abs(1.f - static_cast<float>(second));
}

std::array<float, 2> LegacyEnvelope::masteringStereoGain(LegacyEnvelope& left, LegacyEnvelope& right,
                                                         float leftKey, float rightKey) noexcept {
  return fractionStereoGain<Style::Mastering>(left, right, leftKey, rightKey);
}
std::array<float, 2> LegacyEnvelope::vocalStereoGain(LegacyEnvelope& left, LegacyEnvelope& right,
                                                     float leftKey, float rightKey) noexcept {
  return fractionStereoGain<Style::Vocal>(left, right, leftKey, rightKey);
}
std::array<float, 2> LegacyEnvelope::vocalStereoReduction(LegacyEnvelope& left, LegacyEnvelope& right,
                                                          float leftKey, float rightKey) noexcept {
  return fractionStereoGain<Style::Vocal, true>(left, right, leftKey, rightKey);
}
std::array<float, 2> LegacyEnvelope::manualVocalStereoGain(LegacyEnvelope& left, LegacyEnvelope& right,
                                                          float leftKey, float rightKey) noexcept {
  return fractionStereoGain<Style::Vocal, false, true>(left, right, leftKey, rightKey);
}
std::array<float, 2> LegacyEnvelope::manualVocalStereoReduction(LegacyEnvelope& left, LegacyEnvelope& right,
                                                               float leftKey, float rightKey) noexcept {
  return fractionStereoGain<Style::Vocal, true, true>(left, right, leftKey, rightKey);
}
template<LegacyEnvelope::Style selected, bool rawReduction, bool manualVocal>
std::array<float, 2> LegacyEnvelope::fractionStereoGain(LegacyEnvelope& left, LegacyEnvelope& right,
                                                       float leftKey, float rightKey) noexcept {
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
  if (!(left.movingTimes || right.movingTimes || left.movingFrames || right.movingFrames)) {
    const auto pack = [](float l, float r) { return _mm_setr_ps(l, r, 0.f, 0.f); };
    const auto unpack = [](__m128 value) {
      return std::array{_mm_cvtss_f32(value), _mm_cvtss_f32(_mm_shuffle_ps(value, value, _MM_SHUFFLE(1,1,1,1)))};
    };
    const auto level = [](__m128 magnitude) {
      const auto logarithm = envelope_math::packedLogAmplitude(_mm_max_ps(magnitude, _mm_set1_ps(1.e-10f)));
      return _mm_max_ps(_mm_set1_ps(-180.f), _mm_mul_ps(logarithm, _mm_set1_ps(8.68588924407959f)));
    };
    const auto magnitude = [](float key) { return std::isfinite(key) ? std::abs(key) : 0.f; };
    float l, r;
    if constexpr (selected == Style::Vocal) {
      if constexpr (manualVocal) {
        const auto fractions = manualVocalStereoFraction(left, right, magnitude(leftKey), magnitude(rightKey));
        l = fractions[0];
        r = fractions[1];
      } else {
        l = left.vocalFraction(magnitude(leftKey));
        r = right.vocalFraction(magnitude(rightKey));
      }
    } else {
      const auto db = unpack(level(pack(magnitude(leftKey), magnitude(rightKey))));
      const auto target = [](const LegacyEnvelope& lane, float detectorDb) {
        const float delta = static_cast<float>(lane.excessFromLevel(detectorDb));
        return std::clamp(delta * static_cast<float>(lane.slope), 0.f, lane.range);
      };
      const auto reductions = pack(target(left, db[0]), target(right, db[1]));
      const auto gains = envelope_math::packedAmplitudeFromLog(_mm_mul_ps(reductions, _mm_set1_ps(-logGainPerDb)));
      const auto targets = unpack(_mm_sub_ps(_mm_set1_ps(1.f), gains));
      l = left.masteringFraction(targets[0]);
      r = right.masteringFraction(targets[1]);
    }
    const auto result = unpack(level(pack(l, r)));
    const auto apply = [](LegacyEnvelope& lane, float levelDb) {
      lane.hasProcessed = true;
      lane.appliedDb = -levelDb;
      lane.finalState = lane.appliedDb;
      if constexpr (rawReduction) {
        return lane.appliedDb;
      } else {
        const float scaled = lane.reductionMix == 1.f ? lane.appliedDb
                                                      : static_cast<float>(lane.finalState * lane.reductionMix);
        return -scaled * logGainPerDb;
      }
    };
    const auto lResult = apply(left, result[0]);
    const auto rResult = apply(right, result[1]);
    if constexpr (rawReduction)
      return {lResult, rResult};
    else
      return unpack(envelope_math::packedAmplitudeFromLog(pack(lResult, rResult)));
  }
#endif
  if constexpr (rawReduction)
    return {static_cast<float>(left.processReduction(leftKey)), static_cast<float>(right.processReduction(rightKey))};
  else
    return {left.process(leftKey), right.process(rightKey)};
}
double LegacyEnvelope::processReduction(float selectedKeyMagnitude) noexcept {
  if (tables == nullptr)
    return 0.;
  hasProcessed = true;
  if (currentStyle == Style::Valve) {
    appliedDb = valve.process(std::isfinite(selectedKeyMagnitude) ? selectedKeyMagnitude : 0.f);
    return appliedDb;
  }
  if (movingFrames) {
    threshold = thresholdRamp.next();
    range = rangeRamp.next();
    if (currentStyle == Style::Vocal) updateVocalCurve();
    const float ratio = ratioRamp.next();
    if (ratio != compressionRatio) {
      compressionRatio = ratio;
      slope = ratio == 100.f ? 1. : 1. - 1. / ratio;
    }
    --movingFrames;
  }
  const float mag = std::isfinite(selectedKeyMagnitude)
                        ? std::abs(selectedKeyMagnitude)
                        : 0.f;
  if (movingTimes) tickTimes();
  if (currentStyle == Style::Classic) {
    finalState = classicFollower(mag);
  } else if (currentStyle == Style::Opto) {
    const double target = std::clamp(static_cast<float>(excess(mag) * slope), 0.f, range);
    if (target > finalState) {
      const auto coefficient = attackCoefficient(attackSamples +
          attackSpan * tables->interpolateClassic(finalState - target));
      finalState += coefficient * (target - finalState);
      first = finalState;
    } else {
      const double error = target - first;
      const double coefficient = adaptiveRelease ? releaseFromReduction() : releaseCoefficient;
      first += coefficient * (error < -1. ? -std::sqrt(-error) : error);
      finalState += slowFall * (first - finalState);
    }
  } else if (currentStyle == Style::Mastering) {
    const float target = 1.f - amplitudeFromLog(-forwardTarget(mag) * logGainPerDb);
    finalState = -detectDb(masteringFraction(target));
  } else if (currentStyle == Style::Vocal) {
    finalState = -detectDb(vocalFraction(mag));
  } else if (currentStyle == Style::Punch) {
    selectedFollower(finalState, forwardTarget(mag), attackSeconds, releaseSeconds, .9f, 1.f);
  } else if (currentStyle == Style::Bus) {
    const float target = forwardTarget(mag);
    const double delta = static_cast<double>(target) - first;
    first += (delta > 0 ? plainRise : plainFall) * delta;
    const float slow = std::max(target, static_cast<float>(first));
    const float held =
        std::max(target, shapedFollower(second, slow, 0.f, intermediateRelease,
                                        1.f, 0.f));
    if (adaptiveRelease) {
      const float curve = busReleaseCurve(static_cast<double>(held) - finalState);
      advanceAdaptiveFollower(finalState, held, static_cast<float>(rate), attackSeconds, adaptiveSeconds,
                              .5f, .75f, .3f, curve);
    } else {
      shapedFollower(finalState, held, attackSeconds, releaseSeconds, .5f, .75f, .3f);
    }
  } else {
    const double delta = static_cast<double>(mag) - first;
    first += (delta > 0 ? 1.f : plainFall) * delta;
    const double nextDelta =
        static_cast<double>(static_cast<float>(first)) - second;
    second += (nextDelta > 0 ? plainRise : plainFall) * nextDelta;
    selectedFollower(finalState, forwardTarget(static_cast<float>(second)),
                   .00005f, intermediateRelease, 1.f, .25f);
  }
  appliedDb = static_cast<float>(finalState);
  return finalState;
}
void LegacyEnvelope::updateVocalCurve() noexcept {
  if (lastVocalThreshold != threshold) {
    vocalThreshold = static_cast<float>(std::exp(-static_cast<double>(threshold) * .1151292546497023)) - 1.f;
    lastVocalThreshold = threshold;
  }
  if (lastVocalRange != range) {
    vocalCeiling = static_cast<float>(std::exp(static_cast<double>(range) * .1151292546497023));
    lastVocalRange = range;
  }
}
// Both the scalar follower and the stereo pair consume this small first stage per sample.
#if defined(_MSC_VER)
__forceinline
#elif defined(__GNUC__)
[[gnu::always_inline]] inline
#endif
LegacyEnvelope::VocalTarget LegacyEnvelope::vocalTarget(float magnitude) noexcept {
  const float target = 1.f - 1.f / std::clamp(vocalThreshold * magnitude + 1.f, 1.f, vocalCeiling);
  if (target > vocalRestFloor) vocalTimingActive = true;
  const double delta = static_cast<double>(target) - first;
  first += (delta > 0. ? plainRise : plainFall) * delta;
  const float slow = static_cast<float>(first);
  return {slow, std::max(slow, target)};
}
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
std::array<float, 2> LegacyEnvelope::manualVocalStereoFraction(LegacyEnvelope& left, LegacyEnvelope& right,
                                                              float leftKey, float rightKey) noexcept {
  const auto a = left.vocalTarget(leftKey), b = right.vocalTarget(rightKey);
  const auto pack = [](float l, float r) { return _mm_setr_ps(l, r, 0.f, 0.f); };
  const auto blend = [](__m128 selectFirst, __m128 first, __m128 second) {
    return _mm_or_ps(_mm_and_ps(selectFirst, first), _mm_andnot_ps(selectFirst, second));
  };
  const auto slow = pack(a.slow, b.slow);
  const auto square = _mm_mul_ps(slow, slow);
  const auto power = _mm_mul_ps(_mm_mul_ps(_mm_mul_ps(square, square), slow), _mm_sqrt_ps(slow));
  const auto error = _mm_sub_ps(pack(a.chosen, b.chosen),
                                pack(static_cast<float>(left.second), static_cast<float>(right.second)));
  const auto rising = _mm_cmpgt_ps(error, _mm_setzero_ps());
  const auto release = _mm_add_ps(pack(left.releaseSeconds, right.releaseSeconds), _mm_mul_ps(_mm_set1_ps(10.f), power));
  const auto base = blend(rising, pack(left.attackSeconds, right.attackSeconds), release);
  const auto deltaTime = _mm_mul_ps(_mm_mul_ps(_mm_andnot_ps(_mm_set1_ps(-0.f), error), base), _mm_set1_ps(.1f));
  const auto shape = blend(rising, _mm_set1_ps(1.f), _mm_set1_ps(.25f));
  const auto time = _mm_add_ps(_mm_mul_ps(shape, _mm_sub_ps(base, deltaTime)), deltaTime);
  const auto samples = _mm_max_ps(_mm_mul_ps(time, pack(static_cast<float>(left.rate), static_cast<float>(right.rate))),
                                  _mm_set1_ps(minDurationSamples));
  const auto decay = left.tables->coefficients.evaluatePair(_mm_div_ps(_mm_set1_ps(logTenPercent), samples));
  const auto step = _mm_mul_ps(_mm_sub_ps(_mm_set1_ps(1.f), decay), error);
  left.second += static_cast<double>(_mm_cvtss_f32(step));
  right.second += static_cast<double>(_mm_cvtss_f32(_mm_shuffle_ps(step, step, _MM_SHUFFLE(1,1,1,1))));
  return {std::abs(1.f - static_cast<float>(left.second)), std::abs(1.f - static_cast<float>(right.second))};
}
#endif
float LegacyEnvelope::vocalFraction(float magnitude) noexcept {
  const auto [slow, chosen] = vocalTarget(magnitude);
  float fraction;
  if (adaptiveRelease) {
    const double error = static_cast<double>(chosen) - second;
    if (error > -std::numeric_limits<float>::epsilon()) {
      const float frames = attackSeconds * static_cast<float>(rate);
      if (previousVocalAttack != frames) {
        previousVocalAttack = frames;
        vocalAttackStep = frames > std::numeric_limits<float>::epsilon()
            ? 1. - static_cast<double>(amplitudeFromLog(-2.3025851249694824f / frames)) : 1.;
      }
      second += error * vocalAttackStep;
      fraction = static_cast<float>(second);
    } else {
      fraction = advanceAdaptiveFollower(second, chosen, static_cast<float>(rate), attackSeconds,
                                         adaptiveSeconds, 1.f, .25f, 0.f);
    }
  } else {
    const float square = slow * slow;
    const float power = (square * square * slow) * std::sqrt(slow);
    fraction = shapedFollower(second, chosen, attackSeconds, releaseSeconds + 10.f * power, 1.f, .25f);
  }
  return std::abs(1.f - fraction);
}
} // namespace adic
