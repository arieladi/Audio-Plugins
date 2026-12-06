# Third-party software

ADI Audio Plugins uses the open-source JUCE option and is distributed under AGPL-3.0-or-later. The project-wide license does not replace the original notices or licensing terms of bundled dependencies.

## JUCE

- Source: https://github.com/juce-framework/JUCE
- The suite uses revision `654bdbc7a9db0dae90849b44abe91f339e9f0768` (9.0.6).
- Framework modules: AGPLv3 or commercial licensing; this project selects the open-source option.
- JUCE's `LICENSE.md` inventories the framework's own dependencies and their notices. The full pinned source, including those notices, accompanies the corresponding-source archive.
- CMake fetches the pinned revision or uses the explicitly supplied local checkout. No private SDK or commercial license is supplied by this project.
- Starting with ADI-Q 0.3.5, CMake stages a separate JUCE copy inside its build directory. `cmake/StageJuceForQ.cmake` applies a source-hash-checked VST3 host-gesture lifetime patch using `cmake/DeferredHostGestures.h`; the original checkout and upstream notices remain unchanged. Corresponding-source archives contain the pristine revision and these reproducible adaptations.
- Optional `ADI_Q_UI_TIMING=ON` diagnostic builds also apply `cmake/PatchJuceTiming.cmake`, `cmake/PatchJuceInputPriority.cmake` (with `PendingMouseMovePump.h`) and `cmake/PatchJuceComponentTiming.cmake` to the staged dependency. These add native timing, a bounded pre-paint input-dispatch experiment with vblank callback lifetime guards, and opt-in nested component timing. Normal release packaging forces that option OFF and validates all affected renderer/component files against the pristine revision. Each target selects the appropriate JUCE translation unit. Other products compile the upstream implementations.

## CLAP

The wrapper uses clap-juce-extensions at `3837f4a6ed2ab0ba46aba69ae5b7041c7c64ce74`, with clap at `195b42a004144fab0b3cf95e9c067187d15365b7` and clap-helpers at `a380c978f429103e08afc1d17e9efbf3e3c96ee2`. All three carry MIT licenses. Binary packages include the three notices and corresponding-source archives preserve each dependency's own files. [Adapter](https://github.com/free-audio/clap-juce-extensions) · [CLAP](https://github.com/free-audio/clap) · [CLAP helpers](https://github.com/free-audio/clap-helpers)

## PFFFT

- Source: https://github.com/marton78/pffft
- Revision: `aa16fd3db58de4ba5dae8b0438440bb9da46b6fa`.
- Location: `FX/ADI Still/ThirdParty/pffft`.
- UCAR/FFTPACK and per-file permissive terms; preserve `LICENSE.txt`, `NOTICES.txt` and per-file notices. Local allocation-failure guards are documented in `UPSTREAM.txt`.

## muFFT

- Source: https://github.com/Themaister/muFFT
- Revision: `47bb08652eab399c2c7d460abe5184857110f130`.
- Location: `FX/ADI Still/ThirdParty/mufft`.
- ADI added a padded real-transform schedule that shares the existing plan's work buffer and twiddle tables.
- The included core, dispatcher and x86 kernels are MIT licensed. `COPYING` and all source notices are retained. Upstream benchmark/test programs and their separate dependencies are not included.

## SSE math functions

- Source: the file-specific zlib-licensed derivative of Julien Pommier's math functions in https://github.com/VCVRack/Rack.
- Revision: `8ea470f343058ade6f75f16d503a1eb330e1700c`, file `include/simd/sse_mathfun.h`.
- Location: `FX/ADI Still/ThirdParty/sse_mathfun`.
- Only the documented intrinsic math subset is included, not the upstream application/framework. Preserve `LICENSE.txt`, the source notice and the adaptation record in `UPSTREAM.txt`.

## ZL Equalizer (ADI-Q)

- Source: https://github.com/ZL-Audio/ZLEqualizer
- Revision: `64f8364a3e640ad99ccc12f13702cb7343c82452`.
- Location: `FX/ADI-Q/ThirdParty/ZLEqualizer`.
- DSP, controller, parameter attachments and notifier subset, under the original AGPLv3 terms. The original `LICENSE.md`, per-file notices and `UPSTREAM.txt` are retained.
- No upstream editor, logo, font, preset bank or branding asset is included. ADI-Q uses its own editor and state implementation.

## zldsp_fft (ADI-Q)

- Source: https://github.com/ZL-Audio/zldsp_fft
- Revision: `b741fb7ac6ecdb9ea935730aa34fa89602f3e52f`.
- Location: `FX/ADI-Q/ThirdParty/ZLEqualizer/zldsp_fft`.
- Apache-2.0; full tracked source and original license retained.

## Highway (ADI-Q)

- Source: https://github.com/ZL-Audio/highway
- Revision: `2607d3b5b0113992fe84d3848859eae13b3b52c1`.
- Location: `FX/ADI-Q/ThirdParty/highway`.
- Apache-2.0 or BSD-3-Clause, with file-specific CC0 notices; preserve `LICENSE` and all original per-file notices. Full tracked source is retained.
- Windows x64 builds select static SSE2 dispatch, without requiring AVX2.

These libraries' mathematical constants are part of their attributed open-source implementations. They are not measured audio lookup tables. No dependency author endorses ADI Audio Plugins.

## Classic Scope and ADI-View

Classic Scope incorporates the open-source s(M)exoscope acquisition, controls and faceplate. The revision, author credits and modifications are recorded in `FX/ADI-View/Classic/NOTICE.md`. The upstream README, GPL license and image files accompany the sources. ADI-View also uses the suite�s pinned PFFFT library for spectrum analysis and display alignment.

## Analyzer colour maps

The named colour maps and associated license texts are listed in `FX/ADI-View/third_party_notices/analysis_palettes/`. The display generates its ADI colour map separately.
