# ADI-L

Independent limiter development for ADI Suite. This is a development build, not a production-qualified release. It includes eight processing programs, a JUCE plug-in processor, an original vector interface, state/preset workflows and independent meters. No equivalence, conformance certification or real-time performance guarantee is implied.

The eight character choices are Transparent, Impact, Adaptive, Versatile, Drive, Modern, Glue and Safety. They select separate processing programs, not cosmetic names for one algorithm. Public source is independently authored; external-plugin loaders, recordings and research tooling do not belong in this product.

Fresh instances default to Transparent, with oversampling and true-peak limiting off. Saved projects and presets retain their selected character and quality settings. Transparent occupies the same parameter position previously named Clear.

The VST3 and CLAP accept finite host rates from 1,000 to 768,000 Hz, including fractional rates. Manual oversampling uses the selected factor. At 768 kHz, 32× processes 24.576 million samples per second per channel before true-peak detection. Use offline export for settings that exceed the host's callback budget. ADI-L reports latency in samples at the project rate.

Enable **Options → Auto playback oversampling budget** to use the selected factor as a maximum. The caption shows the running factor. For example, a stereo instance requesting 32× uses 16× at 48 kHz, 8× at 96 kHz, 4× at 192 kHz, 2× at 384 kHz and 1× at 768 kHz. Larger speaker layouts share the same processing budget of 1.536 million oversampled channel-samples per second, with a floor of the native rate. Actual CPU cost also depends on style, true peak, and the rest of the session. This option belongs to the instance and is saved with the project. Its default is off. Audio presets and A/B comparisons keep the instance's playback budget.

Enable **Options → 32x oversampling on offline export** for full 32× when the host reports offline rendering, including when the playback budget is enabled. The export preference is saved in projects, presets and comparison banks. Earlier states recall it as off. Returning to playback restores its engine and latency. Hosts that export in real time follow the active playback settings.

## Isolated build

Build from the repository root with CMake, Visual Studio 2022 and the Windows SDK. The suite pins JUCE 9.0.6 and the CLAP wrapper. To supply a pristine local JUCE checkout, add `-DADI_JUCE_DIR=<checkout>` when configuring.

```sh
cmake --preset windows
cmake --build --preset release --target ADIL_VST3 ADIL_CLAP ADIL_Standalone ADILFoundationTests ADILWorkflowTests ADILDisplayHistoryTests
ctest --preset release -R "^ADIL"
```

Artifacts are under `build-suite/windows-x64/FX/ADI-L/ADIL_artefacts/Release/`. Install the whole VST3 bundle or the CLAP file for your host. The optional `ADILWorkflowTests --engine-benchmark` mode reports local processing cost.

Windows also supports Clang-CL with the Microsoft CRT and linker. From an x64 Visual Studio developer shell, with LLVM and Ninja on the command path, configure a separate tree using `cmake -S . -B build-clang -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DBUILD_TESTING=ON`. Build and test that tree with the same targets above. Clang-CL 23.1.4 has been tested; its build explicitly disables floating-point contraction and retains precise arithmetic. Do not enable fast-math or a global AVX target. Keep the standard MSVC build available for independent compiler checks.

MSVC x64 builds include an isolated AVX1 multirate-filter implementation. Preparation selects it only when both the CPU and operating system support AVX state; other systems retain the existing implementation. AVX2 and FMA are not required. Defining `ADI_DISABLE_MULTIRATE_AVX` at compile time exercises the fallback in a test build.

The suite's AGPL-3.0-or-later policy applies. See the repository `LICENSE` and `THIRD_PARTY.md` for JUCE licensing. No proprietary implementation or vendor artwork is distributed here.

## Controls and workflow

- Input Gain and Output Level occupy the left column. Drag to adjust; Shift-drag is eight times finer, except Input Gain which is one hundred times finer. Double-click a knob to type, or Ctrl-click to reset it. Alt-drag Input Gain adjusts Output inversely within its limits. Numeric fields reject malformed/nonfinite input, accept their displayed units, and accept seconds for time controls. Mouse-wheel changes accelerate with cadence and group one burst into one undo action; keyboard slider adjustments are supported.
- The horizontal advanced rack exposes Character, Lookahead, Attack, Release, Transient Link, Release Link and oversampling through 32x. True Peak Limiting, DC Removal, External Trigger and Removed Signal have explicit switches. Gain Compensation and latency-aligned bypass are independent controls.
- The top preset button browses user `.adi-l` files and provides Initialize and Load. Save writes this product's own JSON format. User presets live in `ADI/ADI-L/Presets` under the user application-data directory. Invalid/incomplete files are rejected before changing parameters.
- Undo/Redo records user parameter edits and groups a complete preset recall or knob drag into one action. Host automation and MIDI are not inserted into the user-edit history. Ctrl+Z and Ctrl+Shift+Z are shortcuts.
- A/B switches between processor-owned comparison banks; Copy transfers the current settings to the inactive bank. Banks survive editor close/reopen and host-state restoration.
- Output options contain dither Off/16/18/20/22/24 bit, four noise-shaping choices, output lock, Center/LFE linking, true-peak metering and transport-start meter reset. Output lock preserves Input Gain, Output Level, dither, noise shaping, True Peak Limiting, DC Removal and Gain Compensation during preset/Initialize/A-B recalls; it does not prevent manual edits, host automation or host-state restoration.
- Options contains MIDI enable/learn/cancel/clear, history speed and loudness target. Every parameter can be assigned to a MIDI CC; right-clicking a knob also offers learning. Assignments are retained in host state, not in presets. Incoming CC changes are applied at their sample positions; the effect does not emit MIDI.
- Resize the window from 850×540 through 1800×1100. Host state retains the size. The advanced rack can be hidden without changing its audio settings.

New instances start with Lookahead 0.180 ms, Attack 275 ms, Release 400 ms, Transient Link 75%, True Peak Limiting off, Output Lock on and Balanced noise shaping. These starting settings are separate from individual Ctrl-reset values. Stereo link controls stop at their effective 100% limit; the extended host parameter domain remains available for surround layouts and existing automation.

Structural changes prepare a replacement audio chain off the audio thread. A latency-changing replacement waits for host notification before it becomes audible. Hosts must service their message thread for these changes to complete; an unacknowledged request retains the previous audio path rather than switching to unreported latency.

## Metering

The default view shows output peak fill, input above the output, a gain-reduction band and a sine-referenced 370 ms RMS curve. History uses a fixed pixel speed, so wider graphs show more time. Display Mode selects Slow Down, Fast, Slow, Infinite or Off. Infinite compresses old history while preserving peaks. Reduction labels follow the event that produced them.

Display Scale selects 16, 32 or 48 dB, K-12, K-14, K-20 or Loudness. The Loudness scale adds its curve and an optional side panel with momentary, short-term and integrated values, a target, absolute/relative units and recording/reset controls. Loudness recording can pause independently of the waveform and channel meters. Pause Meters still pauses all metering; Reset meters clears accumulation/history.

Channel bars include RMS and an optional true-peak marker. More than eight channels are displayed in pages: click the channel-meter area to advance. Display settings survive project, preset and comparison-bank restores. Older states are migrated without changing audio parameter IDs or values. Meter display sampling is bounded and disabled when the editor is closed or history is Off.

Meters and their tests are independently implemented. See the source for supported channel layouts and numerical scope; no external loudness or true-peak certification is claimed.

## Acceptance status

Version 0.1.5 redesigns the metering display and adds independently controlled loudness recording. Audio processing settings and algorithms are retained. Audio preservation and CPU acceptance are separate release gates; live visual and open-editor CPU checks must pass before accepting the new display.

Self-contained tests exercise mathematical primitives, control mappings, channel grouping, engine lifecycle, state validation, presets, MIDI, history and peerless components. They do not open a host window or establish mouse feel, accessibility, host interoperability or visual correctness on a real display.

Live UI/host acceptance remains external to these automated checks. Additional release gates include audio under rapid automation, structural quality/style transitions, transport and latency changes in hosts, long-duration metering, sample-rate/buffer/layout coverage and worst-case CPU usage. This development build does not promise that every mode can run in real time on every system. Do not label a build production-ready solely because the component tests pass.
