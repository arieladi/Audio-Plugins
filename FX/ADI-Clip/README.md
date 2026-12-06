# ADI-Clip

ADI-Clip is an original eight-mode stereo clipper in the ADI Audio Plugins suite.
Windows builds provide VST3 and CLAP formats. Live host validation is
performed separately from the headless audio and component checks.

## Processing

- Smooth, Crisp, Tube, Tape, Germanium, Silicon, Guitar Amp and Broken Speaker.
- Input/output gain, adjustable softening and threshold, output ceiling with
  Clip Guard, aligned dry/wet mixing, Delta monitoring and mid/side emphasis.
- Four phase-compensated bands with three adjustable crossovers. Each band has
  its own mode, gains, softening, mix, solo, bypass and reciprocal gain link.
- Off, 2x, 4x, 8x, 16x and 32x oversampling, with independent export quality.
  Export quality is selected when the host prepares for non-real-time processing. Mode history survives quality changes.
- Undo/redo, A/B comparison, portable presets, direct numeric entry and
  automatable processing parameters. Gain links operate on editor changes.
- BS.1770 integrated and momentary LUFS, resettable stereo peak holds and
  clipping metering, a target-loudness ceiling action, waveform display/zoom,
  display preferences and callback CPU readout.

Audio processing uses preallocated buffers. No external plugin or proprietary
runtime is required. All modes continue processing when internal bypass or dry
mix is selected, preserving their filter history and latency.

## Build

Build from the repository root with CMake, Visual Studio 2022 and the Windows SDK.

```powershell
cmake --preset windows
cmake --build --preset release --target ADIClip_VST3 ADIClip_CLAP ADIClipChecks
ctest --preset release -R "^ADIClip"
```

The suite pins JUCE 9.0.6. To use a local checkout, add `-DADI_JUCE_DIR=<checkout>` when configuring. Release artifacts are under `build-suite/windows-x64/FX/ADI-Clip/ADIClip_artefacts/Release/`. Install the entire `ADI-Clip.vst3` directory or the `ADI-Clip.clap` file for your host.

## License

ADI-Clip is covered by the suite's GNU Affero General Public License version 3.
JUCE is used under its AGPLv3 option; see the suite's `LICENSE`, this directory's
`THIRD_PARTY.md` and JUCE's license files. This is an independent implementation with original
source and graphics. Research tools and third-party reference material are not
part of this project or its distribution.
