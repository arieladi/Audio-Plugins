# ADI Still 0.9.1

Spectral suppression for ADI Suite, available as Windows x64 VST3 and CLAP effects and a standalone application. The interface uses a full-width spectrum, six sensitivity nodes, a top utility strip and a horizontal dynamics/stereo rack.

## Install

Close your audio host before replacing an earlier build. Extract the Windows archive, then copy the entire `ADI Still.vst3` directory to your host's VST3 location, normally `C:\Program Files\Common Files\VST3`. Do not copy only the inner module. For CLAP, copy `ADI Still.clap` to a CLAP folder scanned by the host. Rescan plugins in your host. The optional application is in `Standalone/ADI Still.exe`.

Hosts list this effect as `ADI Still` so existing sessions can resolve the saved name. The editor shows `ADI-Still`. The plug-in IDs and all 49 parameter IDs, their order and their ranges are preserved. A host that caches the older parameter labels may need a rescan to display the current labels.

## Controls

- **Amount, Focus, Bias:** suppression intensity, spectral focus and selection bias.
- **Smooth / Surgical:** two suppression response modes.
- **Attack / Release:** response speed, from fast to slow.
- **Input / Mix / Trim:** input level, wet/dry balance and output level.
- **Diff:** listen to the removed signal; the host parameter is named Solo Removed.
- **Resolution / Oversampling:** independent time-resolution and 1x/2x/4x spectral-quality choices. Higher settings need more CPU and may increase latency. Latency remains reported to the host, without an on-screen footer.
- **L/R / M/S, Link, Balance:** stereo processing, channel coupling and weighting.
- **External Sidechain:** use the host's auxiliary input for detection when routed.

Drag a spectral node to adjust frequency and sensitivity. Use the mouse wheel over a node to adjust its Q, and double-click to enable or disable it. Select a node to access its exact controls below the spectrum. Cut nodes expose slope instead of sensitivity.

## Presets

The header browser contains Init and your saved presets. Save and Load open file dialogs for the versioned `.adistill` format. On Windows the default browser folder is `%APPDATA%\ADI\Still\Presets`. Saving elsewhere is supported; an externally loaded preset appears in the current editor's browser. Only the default folder is rediscovered when opening a new editor.

Presets store all sound parameters, not window geometry or undo history. Loading a preset is one undoable action. Invalid, incomplete or unsupported preset files leave the current sound unchanged. Saving writes a temporary file before replacing the chosen destination; keep the `.adistill` extension in the save dialog. This release includes Init, not a separate factory preset bank.

## Undo and window size

Undo and Redo apply to edits made in this plugin's interface, including multi-parameter node drags and preset loads. They do not record host automation. History survives closing and reopening the editor while the instance remains loaded; restoring host session state clears it.

Drag the lower-right resize grip, or use your host's window resizing support. The editor supports 1120 x 760 through 1792 x 1216 logical pixels and remembers its size while the instance remains loaded. UI size is independent of presets and is not stored in a DAW session. Host and operating-system display scaling may change the physical pixel dimensions.

## Build and validation

From the repository root, run `cmake --preset windows`, `cmake --build --preset release --target Still_VST3 Still_CLAP Still_Standalone StillDspTests` and `ctest --preset release -R "^Still"`. Tests are self-contained and use generated audio, analytical expectations and parameter/UI checks. See `DSP_DESIGN.md` for mathematical generators and the bounded sound-drift comparison. Extreme quality settings are not a guarantee of real-time performance on every computer or buffer size.

The binary archive is paired with `ADI-Still-0.9.1-Source.zip`, which includes the pinned JUCE dependency, build scripts and original dependency notices. SHA-256 checksums accompany both assets. See the source-root `LICENSE` and `THIRD_PARTY.md`; the combined project uses AGPL-3.0-or-later.
