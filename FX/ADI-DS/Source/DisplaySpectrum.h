#pragma once
#include "Processor.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <juce_dsp/juce_dsp.h>

namespace adids {
// Two real channels share one complex FFT. Summing conjugate-bin powers
// preserves both channels' energy, including opposite-polarity stereo.
struct DisplaySpectrum {
  using Complex = std::complex<float>;
  std::vector<Complex> transformed;
  std::array<std::vector<float>, 2> amplitudes;
  std::vector<Complex> work;
  std::vector<float> window;
  std::unique_ptr<juce::dsp::FFT> fft;
  double rate = 0.;
  int size = 0;
  bool hadSignal = false;

  void prepare(double sampleRate) {
    const int order = spectrumOrder(sampleRate);
    rate = sampleRate;
    size = 1 << order;
    fft = std::make_unique<juce::dsp::FFT>(order);
    transformed.resize(static_cast<std::size_t>(size));
    for (auto &values : amplitudes)
      values.assign(static_cast<std::size_t>(size / 2 + 1), 0.f);
    window.resize(static_cast<std::size_t>(size));
    work.resize(window.size());
    for (int i = 0; i < size; ++i)
      window[static_cast<std::size_t>(i)] =
          .5f - .5f * std::cos(juce::MathConstants<float>::twoPi * float(i) /
                               float(size));
    hadSignal = false;
  }
  bool update(Processor &processor) {
    const auto sampleRate = processor.getSampleRate();
    if (!(sampleRate > 0.))
      return false;
    const bool changedRate = sampleRate != rate;
    if (changedRate)
      prepare(sampleRate);
    const auto *frame = processor.takeLatestSpectrum();
    if (frame == nullptr || frame->rate != rate || frame->length != size)
      return changedRate;
    if (!frame->audible) {
      if (!hadSignal)
        return changedRate;
      for (auto &values : amplitudes)
        std::fill(values.begin(), values.end(), 0.f);
      hadSignal = false;
      return true;
    }
    hadSignal = true;
    const float normalization = 2.f / float(size);
    for (std::size_t stream = 0; stream < 2; ++stream) {
      const auto *left =
          frame->samples.getReadPointer(static_cast<int>(stream * 2));
      const auto *right =
          frame->samples.getReadPointer(static_cast<int>(stream * 2 + 1));
      for (std::size_t i = 0; i < work.size(); ++i)
        work[i] = Complex(left[i], right[i]) * window[i];
      fft->perform(work.data(), transformed.data(), false);
      const auto &out = transformed;
      auto &levels = amplitudes[stream];
      for (std::size_t k = 1; k < levels.size(); ++k)
        levels[k] = normalization * std::sqrt(std::norm(out[k]) +
                                              std::norm(out[work.size() - k]));
    }
    return true;
  }

  float maximum(std::size_t stream, float from, float to) const {
    if (size == 0 || from >= rate * .5)
      return 0.f;
    const auto &values = amplitudes[stream];
    const int lo =
        std::clamp(juce::roundToInt(from * size / rate), 1, size / 2);
    const int hi = std::clamp(juce::roundToInt(to * size / rate), lo, size / 2);
    return *std::max_element(values.begin() + lo, values.begin() + hi + 1);
  }
};
} // namespace adids
