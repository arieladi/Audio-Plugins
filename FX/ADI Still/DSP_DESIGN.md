# ADI Still DSP design

The public engine builds its response curves mathematically. It does not ship
captured coefficient banks, measured audio fingerprints, or third-party plug-in
loaders. Tests generate their own signals and expectations.

## Runtime generators

- Sensitivity responses use analytical peaking/shelving biquads and exponential
  first-order cuts. Higher-order cut sections calculate Butterworth pole quality
  as `1 / (2 cos((2 section + 1) pi / (2 order)))`.
- Complex unit delays use the C++ standard library sine and cosine functions.
- Attack/release and detector coefficients come from logarithmic control maps
  and exponential one-pole equations. Frequency smoothing uses logarithmic width
  maps and exponential poles, recomputed when the relevant controls change.
- Analysis windows, minimum-phase tapers, FFT twiddles and display-bin maps are
  generated at preparation. Preallocated arrays hold those generated values and
  audio history; they are not embedded response tables.
- Gain conversion derives its scale from `log(10) / 20`.

The named defaults, parameter bounds, design time constants and tuning exponents
are product settings, not sampled lookup curves. Normalized parameter IDs remain
stable for existing projects.

## Numerical and safety checks

The test executable compares trig and biquad responses with mathematical
expectations. Other tests cover generated envelope/filter coefficients,
finite output, silent input, latency, dry/bypass routing, stereo relationships,
sample-rate/quality transitions, reset/state serialization, FFT round trips,
SIMD/scalar consistency, concurrent independent engines, and UI interactions.
Maximum-size checks include 384 kHz and a 131072-point transform.

Historical external comparisons and their pass/fail results are not public
unit-test expectations. Removing those fixtures is a change in test scope, not
a claim that their old failures have been corrected.

An output difference below 0.2 dB is a bounded comparison criterion, not a
universal guarantee for every input, automation sequence, or near-silent bin.
Release notes identify any measured comparison scope separately.

For the 2026-10-18 mathematical-generator update, a bounded comparison against
the previously working ADI engine used six one-second generated stereo signals
at 44.1, 48 and 96 kHz. The cases included shape automation, steep/resonant cuts,
and unlinked/asymmetric Ultra/4x processing. Across 432 channel/window/band
measurements, the maximum absolute level difference was 0.004884 dB. The metric
used 125 ms windows after 250 ms, wideband plus five bands from 20 Hz to 20 kHz,
with an -80 dBFS silence floor; no measured windows were below that floor.
This is an engine-level, finite-signal comparison, not a host-compatibility or
universal perceptual guarantee.

## Dependencies

The FFT and SIMD mathematical libraries retain their upstream notices.
Their published numerical approximation coefficients are not response tables
and are intentionally preserved rather than replaced by less efficient code.
