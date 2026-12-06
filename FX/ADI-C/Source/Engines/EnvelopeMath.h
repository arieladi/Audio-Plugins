// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace adic::envelope_math {
// Explicit Horner steps keep the scalar and packed implementations in the
// same arithmetic order, including when contraction is disabled.
template <typename T, typename Step>
inline T logPolynomial(T y, const Step& step) noexcept {
  y = step(y, -.11514610052108765f);
  y = step(y, .11676998436450958f);
  y = step(y, -.12420140951871872f);
  y = step(y, .14249323308467865f);
  y = step(y, -.16668057441711426f);
  y = step(y, .2000071406364441f);
  y = step(y, -.24999994039535522f);
  return step(y, .3333333134651184f);
}
template <typename T, typename Step>
inline T expPolynomial(T y, const Step& step) noexcept {
  y = step(y, .001398199936375022f);
  y = step(y, .008333452045917511f);
  y = step(y, .04166579619050026f);
  y = step(y, .1666666567325592f);
  return step(y, .5f);
}
// The detector and output evaluation use the same polynomial and operation
// order as the suite's opto and clean envelopes. Inputs to the logarithm are
// positive.
inline float logAmplitude(float x) noexcept {
  const auto bits = std::bit_cast<std::uint32_t>(x);
  float exponent = static_cast<float>(static_cast<int>(bits >> 23U) - 126);
  const float mantissa =
      std::bit_cast<float>((bits & 0x807fffffU) | 0x3f000000U);
  float r = mantissa - 1.f;
  if (mantissa < .7071067690849304f) {
    exponent -= 1.f;
    r += mantissa;
  }
  float y = logPolynomial(.07037683576345444f,
                          [r](float a, float c) { return a * r + c; });
  y = ((y * r) * r) * r;
  y += exponent * -.00021219444170128554f;
  y -= (r * r) * .5f;
  y += r;
  return y + exponent * .693359375f;
}
inline float amplitudeFromLog(float x) noexcept {
  x = std::clamp(x, -88.37625885009766f, 88.37625885009766f);
  const float scaled = x * 1.4426950216293335f + .5f;
  const int truncated = static_cast<int>(scaled);
  const int n = truncated - static_cast<int>(static_cast<float>(truncated) > scaled);
  const float nf = static_cast<float>(n);
  float r = x - nf * .693359375f;
  r -= nf * -.00021219444170128554f;
  float y = expPolynomial(.00019875691214110702f,
                          [r](float a, float c) { return a * r + c; });
  y = y * (r * r) + r;
  return (y + 1.f) *
         std::bit_cast<float>(static_cast<std::uint32_t>(n + 127) << 23U);
}
inline float plainCoefficient(float time, float sampleRate) noexcept {
  return time == 0
             ? 1.f
             : 1.f - amplitudeFromLog(-2.3025851249694824f / (time * sampleRate));
}
} // namespace adic::envelope_math
