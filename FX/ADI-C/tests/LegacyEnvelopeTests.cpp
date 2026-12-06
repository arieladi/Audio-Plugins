// SPDX-License-Identifier: AGPL-3.0-or-later
#include "../Source/Engines/LegacyEnvelope.h"
#include "../Source/Engines/KeyMonitor.h"
#include <algorithm>
#include <bit>
#include <cstdint>
#include "../Source/Engines/EnvelopeRamp.h"
#include <array>
#include <cmath>
#include <iostream>
#include <limits>

namespace {
using Engine = adic::LegacyEnvelope;
int failures = 0;
void expect(bool ok, const char *description) {
  if (!ok) {
    std::cerr << description << '\n';
    ++failures;
  }
}
float stimulus(unsigned index) {
  const float magnitude = (index % 197u) < 61u ? .84f : .13f;
  return magnitude * std::sin(static_cast<float>(index) * .15f);
}
void checkIndependentSourceGains() {
  adic::AnchoredControlRamp internalGain, externalGain;
  internalGain.set(1.f, 1.f, 48000.f, true);
  externalGain.set(0.f, 1.f, 48000.f, true);
  internalGain.set(0.f, 1.f, 48000.f, false);
  externalGain.set(1.f, 1.f, 48000.f, false);
  for (int frame = 0; frame < 960; ++frame) {
    if (frame % 64 == 0) {
      internalGain.anchor();
      externalGain.anchor();
    }
    const float internal = internalGain.next();
    const float external = externalGain.next();
    if (frame == 217) {
      expect(std::bit_cast<std::uint32_t>(internal) == 0x3f462221u &&
             std::bit_cast<std::uint32_t>(external) == 0x3e677779u,
             "Independent source ramps retain their own block origin");
    }
  }
  expect(internalGain.next() == 0.f && externalGain.next() == 1.f,
         "Detector source transition settles exactly");
}
void checkValve(double rate) {
  Engine a, b;
  expect(a.prepare(rate) && b.prepare(rate), "Valve sample rate");
  const auto setup = [](Engine &e, float ratio) {
    return e.configure(Engine::Style::Valve, -24.f, ratio, 30.f, .14f, .46f);
  };
  expect(setup(a, 4.f) && setup(b, 4.f), "Valve controls");
  float least = 1.f;
  const auto frames = static_cast<unsigned>(rate * .13);
  for (unsigned i = 0; i < frames; ++i) {
    if (i == frames / 2) { setup(a, 8.f); setup(b, 8.f); }
    if (i % 73u == 0u) setup(b, i < frames / 2 ? 4.f : 8.f);
    const float key = stimulus(i);
    const float actual = a.process(key);
    expect(actual == b.process(-key), "Valve segmented controls and sign symmetry");
    expect(std::isfinite(actual) && actual >= .0316f, "Valve finite range cap");
    least = std::min(least, actual);
  }
  expect(least < .8f, "Valve active compression");
  expect(a.process(std::numeric_limits<float>::quiet_NaN()) == b.process(0.f), "Valve bad key");
  a.reset(); b.reset();
  for (unsigned i = 0; i < 128; ++i)
    expect(a.process(stimulus(i)) == b.process(stimulus(i)), "Valve restart determinism");
}
void checkAdaptiveRelease(Engine::Style style, double rate) {
  Engine automatic, manual;
  adi::mix::compressor::HoldStorage history;
  expect(automatic.prepare(rate) && manual.prepare(rate), "Adaptive release rate");
  if (style == Engine::Style::Mastering) {
    expect(history.prepare(rate, 10.f), "Adaptive mastering peak history");
    history.activate(&automatic, 1);
    automatic.attachMasteringHistory(history, 0);
    manual.attachMasteringHistory(history, 1);
  }
  automatic.setAdaptiveRelease(true);
  expect(automatic.configure(style, -30.f, 6.f, 48.f, .2f, .18f) &&
         manual.configure(style, -30.f, 6.f, 48.f, .2f, .18f), "Adaptive release setup");
  float difference = 0.f;
  const int frames = static_cast<int>(rate * .15);
  for (int frame = 0; frame < frames; ++frame) {
    const float level = frame < frames / 3 ? .71f : .05f;
    const auto a = automatic.process(level), b = manual.process(level);
    expect(std::isfinite(a) && a > 0.f, "Finite adaptive gain");
    difference = std::max(difference, std::abs(a - b));
  }
  expect(difference > .0001f, "Selectable automatic release changes recovery");
}
void checkVocalReleaseEndpoint(double rate) {
  Engine endpoint, nearby;
  expect(endpoint.prepare(rate) && nearby.prepare(rate), "Vocal endpoint rate");
  expect(endpoint.configure(Engine::Style::Vocal, -30.f, 4.f, 60.f, .2f, 1.f) &&
         nearby.configure(Engine::Style::Vocal, -30.f, 4.f, 60.f, .2f, .995f), "Vocal endpoint setup");
  for (unsigned frame = 0; frame < static_cast<unsigned>(.12 * rate); ++frame) {
    const auto sample = stimulus(frame);
    expect(endpoint.process(sample) == nearby.process(sample), "Vocal base release stops at its upper bound");
  }
}
void checkVocalCurveRefresh(double rate) {
  for (const bool resetDuringMove : {false, true}) {
    Engine changed, fresh;
    expect(changed.prepare(rate) && fresh.prepare(rate), "Vocal curve rate");
    const auto setup = [](Engine& lane, float threshold, float range) {
      return lane.configure(Engine::Style::Vocal, threshold, 4.f, range, .2f, .3f);
    };
    expect(setup(changed, -12.f, 4.f) && setup(fresh, -42.f, 18.f), "Initial Vocal curves");
    changed.process(0.f);
    expect(setup(changed, -42.f, 18.f), "Move Vocal threshold and range");
    if (resetDuringMove) {
      changed.reset();
    } else {
      for (unsigned i = 0; i < static_cast<unsigned>(rate * .12); ++i) changed.process(0.f);
    }
    for (unsigned i = 0; i < 1536; ++i) {
      const auto key = stimulus(i);
      if (changed.process(key) != fresh.process(key)) {
        expect(false, "A completed or reset Vocal curve uses the requested threshold and range");
        break;
      }
    }
  }
}
void checkStereoFractions(double rate, Engine::Style style) {
  std::array<adi::mix::compressor::HoldStorage, 2> histories;
  std::array<std::array<Engine, 2>, 2> engines;
  for (std::size_t group = 0; group < engines.size(); ++group) {
    if (style == Engine::Style::Mastering) {
      expect(histories[group].prepare(rate, 10.f), "Stereo Mastering history allocation");
      histories[group].activate(&engines[group], 1);
    }
    for (std::size_t ch = 0; ch < 2; ++ch) {
      auto& lane = engines[group][ch];
      if (style == Engine::Style::Mastering) lane.attachMasteringHistory(histories[group], ch);
      expect(lane.prepare(rate) && lane.configure(style, -30.f, 7.f, 36.f, .2f, .18f),
             "Independent stereo detector setup");
    }
  }
  const auto count = static_cast<unsigned>(rate * .14);
  bool manual = true;
  const auto compare = [&](float left, float right, bool raw) {
    std::array<float, 2> a, b;
    if (raw) {
      const auto pair = manual ? Engine::manualVocalStereoReduction : Engine::vocalStereoReduction;
      a = pair(engines[0][0], engines[0][1], left, right);
      b = {static_cast<float>(engines[1][0].processReduction(left)),
           static_cast<float>(engines[1][1].processReduction(right))};
    } else {
      a = style == Engine::Style::Mastering
          ? Engine::masteringStereoGain(engines[0][0], engines[0][1], left, right)
          : (manual ? Engine::manualVocalStereoGain : Engine::vocalStereoGain)(engines[0][0], engines[0][1], left, right);
      b = {engines[1][0].process(left), engines[1][1].process(right)};
    }
    for (std::size_t ch = 0; ch < 2; ++ch)
      if (std::bit_cast<std::uint32_t>(a[ch]) != std::bit_cast<std::uint32_t>(b[ch]) ||
          engines[0][ch].reductionDb() != engines[1][ch].reductionDb())
        return false;
    return true;
  };
  for (unsigned i = 0; i < count; ++i) {
    if (i == count / 5 || i == 2 * count / 5 || i == 3 * count / 5) {
      manual = i >= 3 * count / 5;
      for (auto& bank : engines) for (auto& lane : bank) {
        lane.setAdaptiveRelease(!manual);
        lane.setTransfer(5.f, i < 2 * count / 5 ? .65f : 1.f, nullptr,
                         [](const void*, double delta, float width) noexcept {
                           return std::max(0., delta + .25 * width);
                         });
        if (i == 2 * count / 5)
          expect(lane.configure(style, -23.f, 3.f, 43.f, .32f, .71f), "Stereo detector ramp");
      }
    }
    const float left = i == 1 ? std::numeric_limits<float>::infinity() : stimulus(i);
    const float right = i == 2 ? std::numeric_limits<float>::quiet_NaN() : -stimulus(i * 3u + 9u);
    if (!compare(left, right, style == Engine::Style::Vocal && i % 3 == 1)) {
      expect(false, "Paired gains retain both independent detector histories");
      return;
    }
  }
}

void checkMastering(double rate) {
  Engine firstLane, secondLane;
  adi::mix::compressor::HoldStorage peaks;
  expect(peaks.prepare(rate,10.f), "Mastering history prepared");
  peaks.activate(&firstLane,1);
  expect(firstLane.prepare(rate) && secondLane.prepare(rate), "Mastering rate");
  const auto set = [&](Engine &engine, float attack) {
    return engine.configure(Engine::Style::Mastering, -30.f, 4.f, 24.f, attack, .46f);
  };
  expect(!set(firstLane,.2f), "Mastering requires prepared detector history");
  firstLane.attachMasteringHistory(peaks,0);
  secondLane.attachMasteringHistory(peaks,1);
  expect(set(firstLane,.2f) && set(secondLane,.2f), "Mastering configured");
  float minimumGain = 1.f;
  const auto length = static_cast<unsigned>(rate * .19);
  for (unsigned i=0;i<length;++i) {
    const float attack = i < length/2 ? .2f : .45f;
    if (i==length/2) set(firstLane,attack);
    if (i%73==0 || i==length/2) set(secondLane,attack);
    const float signal = stimulus(i);
    const float gain = firstLane.process(signal);
    expect(gain == secondLane.process(-signal), "Mastering lane history and updates");
    expect(std::isfinite(gain) && gain <= 1.f && gain > .062f, "Mastering bounded output");
    minimumGain=std::min(minimumGain,gain);
  }
  expect(minimumGain < .8f, "Mastering detects sustained audio");
  peaks.activate(&firstLane,2);
  firstLane.reset();
  for (unsigned i=0;i<512u;++i) expect(firstLane.process(0.f)==1.f, "Mastering released history after reset");
}
void checkKeyMonitor(double rate) {
  adic::KeyMonitor monitor;
  expect(monitor.prepare(rate), "Key monitor prepares on the host clock");
  auto at = [&](float sample) {
    float left = sample, right = -.25f * sample;
    monitor.apply(left,right);
    expect(right == -.25f * left, "Key monitor preserves stereo image");
    return left;
  };
  expect(at(.7f) == .7f, "Quiet key passes exactly");
  const auto frames = static_cast<unsigned>(rate * .02);
  float loud = 0.f;
  for (unsigned i=0; i<frames; ++i) loud = at(2.f);
  expect(std::abs(loud - .89125094f) < 1.e-5f, "Loud key settles to the monitor ceiling");
  float quiet = at(.5f);
  const auto holdFrames = static_cast<unsigned>(rate * .048);
  for (unsigned i=0; i<holdFrames; ++i) quiet = at(.5f);
  expect(std::abs(quiet - .25f * loud) < 1.e-5f, "Monitor retains loud peak through 48 ms");
  const auto releaseFrames = static_cast<unsigned>(rate * .505);
  for (unsigned i=0; i<releaseFrames; ++i) quiet = at(.5f);
  expect(quiet > .47f && quiet < .48f, "Monitor releases over a half second");
  monitor.reset();
  expect(at(.7f) == .7f, "Reset clears key monitor reduction");
}
void verify(Engine::Style style, double rate) {
  Engine a, b;
  expect(a.process(.5f) == 1.f, "Unprepared gain");
  expect(a.prepare(rate) && b.prepare(rate), "Valid rate accepted");
  auto setup = [&](Engine &e) {
    return e.configure(style, -30.f, 4.f, 60.f, .22f, .31f);
  };
  expect(setup(a) && setup(b), "Valid configuration");
  const auto length = static_cast<unsigned>(rate * .09);
  float minimum = 1.f;
  for (unsigned i = 0; i < length; ++i) {
    // Reapplying the same controls at arbitrary host segment boundaries must be
    // inert.
    if (i % 113u == 0u)
      expect(setup(b), "Segment controls");
    const auto signal = stimulus(i);
    const auto gain = a.process(signal);
    minimum = std::min(minimum, gain);
    expect(gain == b.process(-signal),
           "Segment boundaries and detector polarity");
    expect(std::isfinite(gain) && gain > 0.f && gain <= 1.f, "Finite gain");
  }
  expect(minimum < .89f, "Programme reaches gain reduction");
  expect(!a.prepare(std::numeric_limits<double>::infinity()),
         "Infinite rate refused");
  expect(!a.configure(style, -30, 4, 60, -.01f, .3f),
         "Invalid settings refused");
  expect(a.process(std::numeric_limits<float>::quiet_NaN()) == b.process(0.f),
         "Nonfinite key handled as silence");
  expect(a.process(.3f) == b.process(.3f),
         "Invalid edit preserves audible state");
  a.reset();
  b.reset();
  for (int i = 0; i < 400; ++i)
    expect(a.process(0.f) == 1.f, "Reset and silence");
  a.reset();
  expect(a.configure(style, -55.f, 1.f, 60.f, .1f, .1f), "Unity ratio");
  for (int i = 0; i < 2400; ++i)
    expect(a.process(.9f) == 1.f, "Unity ratio produces unity from reset");
  a.reset();
  expect(a.configure(style, -40.f, 10.f, 0.f, .1f, .1f), "Zero range");
  for (int i = 0; i < 200; ++i)
    expect(a.process(.9f) == 1.f, "Zero range produces unity from reset");

  a.reset();
  b.reset();
  setup(a);
  setup(b);
  for (unsigned i = 0; i < length; ++i) {
    const float threshold = i < 145u ? -30.f : i < 699u ? -42.f : -21.f;
    const float ratio = i < 145u ? 4.f : i < 699u ? 7.f : 2.f;
    const float range = i < 145u ? 60.f : i < 699u ? 3.f : 8.f;
    if (i == 145u || i == 699u)
      a.configure(style, threshold, ratio, range, .22f, .31f);
    b.configure(style, threshold, ratio, range, .22f, .31f);
    const auto signal = stimulus(i);
    expect(a.process(signal) == b.process(signal), "Interrupted ramps survive repeated controls");
  }
}
} // namespace
int main() {
  checkIndependentSourceGains();
  checkVocalCurveRefresh(48000.);
  checkVocalCurveRefresh(768000.);
  constexpr std::array rates{44100.,  48000.,  88200.,  96000.,  176400.,
                             192000., 352800., 384000., 705600., 768000.};
  for (const auto rate : rates) {
    checkStereoFractions(rate, Engine::Style::Mastering);
    checkStereoFractions(rate, Engine::Style::Vocal);
  }
  for (const auto rate : rates) {
    checkValve(rate); checkMastering(rate); checkKeyMonitor(rate); checkVocalReleaseEndpoint(rate);
  }
  for (const auto rate : rates)
    for (const auto style : {Engine::Style::Classic, Engine::Style::Opto, Engine::Style::Punch,
                             Engine::Style::Bus, Engine::Style::Pumping, Engine::Style::Vocal, Engine::Style::Mastering})
      checkAdaptiveRelease(style, rate);
  for (const auto rate : rates)
    for (const auto style :
         {Engine::Style::Classic, Engine::Style::Bus, Engine::Style::Pumping,
          Engine::Style::Opto, Engine::Style::Punch})
      verify(style, rate);
  if (failures == 0)
    std::cout << "Legacy envelopes passed ten base rates\n";
  return failures == 0 ? 0 : 1;
}
