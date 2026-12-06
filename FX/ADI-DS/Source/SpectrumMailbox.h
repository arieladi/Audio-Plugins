#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <juce_audio_basics/juce_audio_basics.h>

namespace adids {
inline int spectrumOrder(double rate) noexcept {
  int order = 9;
  while ((1 << order) < rate * 0.04 && order < 15)
    ++order;
  return order;
}

struct SpectrumFrame {
  static constexpr int capacity = 1 << 15;
  juce::AudioBuffer<float> samples{4, capacity};
  unsigned epoch = 0;
  int length = 0;
  double rate = 0;
  bool audible = false;
};

// Single producer and single consumer. The consumer owns its returned frame
// until its next successful exchange. A late consumer receives the newest
// complete window; a stalled consumer can never hold up the audio thread.
class SpectrumMailbox {
public:
  void prepare(double sampleRate) noexcept {
    rate = sampleRate;
    length = 1 << spectrumOrder(rate);
    partial = 0;
    containsAudio = false;
    publishedSilence = false;
  }

  void append(const float *const *planes, int count, bool audible,
              unsigned subscription) noexcept {
    if (subscription != epoch) {
      epoch = subscription;
      partial = 0;
      containsAudio = false;
      publishedSilence = false;
    }
    int consumed = 0;
    while (consumed < count) {
      auto &frame = slots[writer];
      const int n = std::min(count - consumed, length - partial);
      if (audible) {
        if (!containsAudio && partial > 0)
          frame.samples.clear(0, partial);
        for (int ch = 0; ch < 4; ++ch)
          frame.samples.copyFrom(ch, partial, planes[ch] + consumed, n);
        containsAudio = true;
      } else if (containsAudio) {
        frame.samples.clear(partial, n);
      }
      consumed += n;
      partial += n;
      if (partial == length) {
        if (containsAudio || !publishedSilence) {
          frame.epoch = epoch;
          frame.rate = rate;
          frame.length = length;
          frame.audible = containsAudio;
          writer = handoff.exchange(writer | ready, std::memory_order_acq_rel) &
                   mask;
          publishedSilence = !containsAudio;
        }
        partial = 0;
        containsAudio = false;
      }
    }
  }

  const SpectrumFrame *take(unsigned subscription) noexcept {
    if ((handoff.load(std::memory_order_acquire) & ready) == 0)
      return nullptr;
    reader = handoff.exchange(reader, std::memory_order_acq_rel) & mask;
    return slots[reader].epoch == subscription ? &slots[reader] : nullptr;
  }

private:
  static constexpr unsigned ready = 4, mask = 3;
  std::array<SpectrumFrame, 3> slots;
  static_assert(std::atomic<unsigned>::is_always_lock_free);
  std::atomic<unsigned> handoff{1};
  unsigned reader = 0, writer = 2;
  unsigned epoch = 0;
  double rate = 48000.;
  int length = 2048, partial = 0;
  bool containsAudio = false, publishedSilence = false;
};
} // namespace adids
