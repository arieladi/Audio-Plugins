#include "../Source/DisplaySpectrum.h"
#include "adi/mix/deesser/ControlMapping.hpp"
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace adids;

void require(bool ok, const char *condition) {
  if (!ok)
    throw std::runtime_error(condition);
}
void write(Processor &p, Control id, float physical) {
  auto *param = p.state.getParameter(ids[id]);
  param->setValueNotifyingHost(param->convertTo0to1(physical));
}
void checkRate(double rate) {
  Processor p;
  using adi::mix::deesser::frequencyFromNormalized;
  require(p.state.getRawParameterValue(ids[highPass])->load() == *frequencyFromNormalized(.544068038463593f) &&
              p.state.getRawParameterValue(ids[lowPass])->load() == *frequencyFromNormalized(.845098316669464f),
          "Fresh key cutoff coordinates lost precision");
  write(p, range, 0.f);
  write(p, aheadOn, 0.f);
  write(p, bandMode, 0.f);
  p.setRateAndBufferSizeDetails(rate, 256);
  p.prepareToPlay(rate, 256);
  DisplaySpectrum spec;
  spec.prepare(rate);
  const int bin = juce::roundToInt(7500. * spec.size / rate);
  const float frequency =
      static_cast<float>(double(bin) * rate / double(spec.size));
  int at = 0;
  auto process = [&](int frames, float amplitude, float right) {
    juce::MidiBuffer events;
    for (int left = frames; left > 0;) {
      const int n = std::min(256, left);
      juce::AudioBuffer<float> block(2, n);
      for (int i = 0; i < n; ++i, ++at) {
        const float x =
            amplitude *
            static_cast<float>(std::sin(juce::MathConstants<double>::twoPi *
                                        bin * at / spec.size));
        block.setSample(0, i, x);
        block.setSample(1, i, right * x);
      }
      p.processBlock(block, events);
      left -= n;
    }
  };
  auto noData = [&] { return p.takeLatestSpectrum() == nullptr; };
  process(spec.size, .4f, -1.f);
  require(noData() && p.published.load() == 0,
          "A closed editor published display data");
  p.setDisplaySubscribed(true);
  process(spec.size, .4f, -1.f);
  require(spec.update(p), "Visible antiphase stereo produced no display data");
  const auto peak = spec.maximum(0, frequency, frequency);
  const auto out = spec.maximum(1, frequency, frequency);
  require(std::abs(peak - .4f) < .0001f,
          "Stereo FFT cancelled or mis-scaled opposite polarity channels");
  require(std::abs(out - .4f) < .0002f,
          "Stereo FFT failed post-process calibration");
  require(p.published.load() > 0 && noData(),
          "Failed to publish history or consume spectrum");
  process(spec.size, .4f, 0.f);
  require(spec.update(p), "Visible single channel produced no display data");
  require(std::abs(spec.maximum(0, frequency, frequency) -
                   .4f / std::sqrt(2.f)) < .0001f,
          "Single-channel FFT power incorrect");
  // No GUI calls for seventeen windows. The final window, not the original
  // fill of a capture queue, must supply the next spectrum.
  for (int i = 0; i < 16; ++i)
    process(spec.size, .19f, -1.f);
  process(spec.size, .61f, 1.f);
  require(spec.update(p) &&
              std::abs(spec.maximum(0, frequency, frequency) - .61f) < .0001f,
          "A late GUI tick read an old spectrum");
  require(!spec.update(p), "Paused processing repeated FFT work");
  process(spec.size, 0.f, 0.f);
  require(spec.update(p) && spec.maximum(0, frequency, frequency) == 0.f,
          "Silent spectrum did not clear");
  process(spec.size, 0.f, 0.f);
  require(!spec.update(p), "Silent spectrum requested another redraw");
  // Queue a complete tone and half a window before closing. Neither may
  // leak into the first spectrum after the window is reopened.
  process(spec.size + spec.size / 2, .9f, -1.f);
  p.setDisplaySubscribed(false);
  p.setDisplaySubscribed(true);
  require(noData(),
          "Reopen exposed a completed window from the previous editor");
  process(spec.size / 2, .21f, 1.f);
  require(noData(), "Reopen completed an old partial window");
  process(spec.size / 2, .21f, 1.f);
  require(spec.update(p) &&
              std::abs(spec.maximum(0, frequency, frequency) - .21f) < .0001f,
          "Reopened spectrum retained old samples");
  const auto previous = p.published.load();
  write(p, display, 0.f);
  process(spec.size, .4f, 1.f);
  require(noData() && p.published.load() == previous,
          "Show Display off continued producing UI data");
  write(p, display, 1.f);
  p.setDisplaySubscribed(false);
  process(spec.size, .4f, 1.f);
  require(noData() && p.published.load() == previous,
          "After editor close, UI data still accumulated");
  // Put a distinct impulse at the centre of each 1/120 s interval.
  p.reset();
  p.setDisplaySubscribed(true);
  const auto firstColumn = p.published.load();
  const int sampleRate = juce::roundToInt(rate);
  const int totalFrames = sampleRate / 10;
  juce::MidiBuffer meterEvents;
  int nextPeak = 0;
  for (int start = 0; start < totalFrames;) {
    const int length = std::min(103, totalFrames - start);
    juce::AudioBuffer<float> block(2, length);
    block.clear();
    while (nextPeak < 12) {
      const int sample = (2 * nextPeak + 1) * sampleRate / 240;
      if (sample >= start + length) break;
      block.setSample(0, sample - start, static_cast<float>(nextPeak + 1) / 32.f);
      ++nextPeak;
    }
    p.processBlock(block, meterEvents);
    start += length;
  }
  require(p.published.load() - firstColumn == 12,
          "A tenth of a second must publish twelve meter columns");
  for (unsigned i = 0; i < 12; ++i) {
    const auto& column = p.history[(firstColumn + i) % Processor::columns];
    require(column.inputL.load() == static_cast<float>(i + 1) / 32.f,
            "A fractional meter interval lost or misplaced its input peak");
  }
  std::cout << rate << " Hz: fft " << spec.size << ", opposite-polarity "
            << peak << ", output " << out << ", inactive publication zero\n";
}
} // namespace
int main() {
  try {
    const juce::ScopedJuceInitialiser_GUI juceEnvironment;
    for (double rate : {44100., 48000., 88200., 96000., 176400., 192000.,
                        352800., 384000., 705600., 768000.})
      checkRate(rate);
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
