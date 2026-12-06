# Released audio and state fixtures

### Opening a project saved with the original Still name

Build the editor-free Windows VST3 project reader by setting `ADI_RECALL_JUCE_SOURCE` to the suite's JUCE source directory when configuring this test project. Build the `suite-project-recall` target with the same x64 compiler as the plug-in. To compare a replacement whose only changes are metadata or visual changes, run the command below with a fresh evidence directory.

```powershell
python Tests/AudioParity/project_recall.py --host <suite-project-recall.exe> --original "<original/ADI Still.vst3>" --candidate "<new/ADI Still.vst3>" --output <new-directory>
```

The test saves an edited instance from the released plug-in as a standard JUCE .filtergraph file. It reopens the file once with that release, replaces the temporary bundle at the same path, and opens the same file in a fresh process. It checks parameter values, latency and rendered samples. The report records whether the saved name and class opened directly or whether the reader had to rescan and recover by class ID. Direct recall is required by default. Use `--allow-rescan` to evaluate hosts that recover by ID after refreshing their plug-in list. A changed DSP algorithm needs a separate audio comparison on the same state.

For a build combining a verified DSP change with editor work, pass `--audio-baseline "<DSP-only/ADI Still.vst3>"`. The test opens the same archived project with all three binaries. It requires identical restored parameters and latency in all three. It reports the original audio hash and checks the candidate audio against the approved DSP build.

Run this comparison after changing the build, wrappers or editor of an existing effect. The fixtures come from the normal Windows x64 VST3 releases of ADI-Q 0.3.18, ADI-L 0.1.6, ADI-Clip 0.1.3 and ADI Still 0.9.1. Each module's SHA-256 is in `cases.json`. The generator refuses to overwrite the fixtures with output from another module.

Each effect saved three VST3 presets using its own state serializer. They cover the factory default and two edited settings. Each edited preset produces distinct audio. The saved states belong to this test and can be distributed with it.

| Effect | Edited states |
| --- | --- |
| ADI-Q | A boosted bell, then a cut filter and a second band |
| ADI-L | Drive with gain and output trim, then Adaptive with oversampling, true peak and partial transient linking |
| ADI-Clip | A coloured single band, then a four-band configuration with different gains |
| ADI Still | Amount, mix and sensitivity, then mode, stereo link, focus and another active band |

ADI-Clip also restores the same coloured preset after the instance has processed a silent buffer in Smooth. The archived DSP retains mode history across processing setup, so this yields a different reference from loading the coloured preset into a fresh instance. The host makes both histories explicit for both formats.

ADI-Q also has an active-instance recall fixture for each edited preset. Its coefficient smoothing starts differently when a host prepares the processor again after applying a preset. With two bands at 48 kHz, the shipping VST3 itself differed by up to 0.1033522 between host sequences during the first 1,626 frames. An independent VST3 host applying the preset at frame zero matched the uninterrupted-activation fixture sample for sample. The VST3 test covers both host sequences. The CLAP test compares recall before and after activation to the single-activation reference. Each result lists its reference filename.

At each of 44.1 kHz / 127 samples and 48 kHz / 512 samples the runner sends identical stereo float32 input through a fresh instance. Each channel contains an impulse, silence, integer-generated periodic tones and noise at two levels, isolated over-ceiling transients, and a silent tail. The expected output stores 24,576 latency-compensated frames and the latency reported by the processor. All samples, including signed zero, must match. The report gives the number of differing samples, maximum absolute difference and RMS difference, in full-scale linear units.

## Replay

Use a Python environment with the packages in `requirements.txt`. Put copies of the four **whole** VST3 bundles in one directory and the CLAP modules in another. Use the path to each directory below. The archived name of ADI Still contains a space.

```sh
python -m pip install -r Tests/AudioParity/requirements.txt
python Tests/AudioParity/parity.py --root /path/to/vst3 --report vst3-results.json
cmake -S Tests/AudioParity -B build/parity -DCLAP_INCLUDE_DIR=/path/to/clap/include
cmake --build build/parity --config Release
python Tests/AudioParity/parity.py --root /path/to/clap --clap-runner /path/to/suite-clap-render --report clap-results.json
```

Add `--plugin ADI-Q` to replay a single effect. A nonzero exit status indicates a failed comparison or a host error. The CLAP host uses the public CLAP headers that the suite already fetches. For a multi-configuration generator select the executable under `Release`.

Use `--save-renders /path/to/results` to keep candidate audio under its module hash. A later build can be checked against that exact candidate by passing `--plugin <name> --compare-renders /path/to/results/<module-sha256>`. The result still checks the original saved parameters and actual latency.

For the revised ADI-Q bell, low-cut and preset-recall behaviour, add `--corrected-q` to the VST3 and CLAP replay commands. This uses the released default and the revised response for the two edited presets. The file `fixtures/ADI-Q/corrected-bell/reference.json` identifies the source binaries. Omitting the flag selects the original migration comparison.

The revised EQ applies a full preset at the next audio block. Its knob automation has a separate smoothing path. The CLAP host loads each edited state before activation, after activation before audio, and after processing one silent block. The last case stops and restarts processing while the plug-in stays active and preserves its sample clock. The corresponding VST3 host events occur at sample zero or immediately after one silent block. Both formats restore independently saved processor state. The VST3 suite also exercises hosts that prepare the plug-in again after setting a preset.

VST3 comparisons use the released VST3 preset, including its processor class ID. CLAP comparisons extract its native processor state, load it through the CLAP state extension, and deliver audio through the CLAP audio ports. Both paths compare the returned state, audio and reported latency and repeat save/reload on a fresh instance. The default is also rendered from a fresh, untouched instance. This is a float32 offline processing test. The host transport stays stopped, the sidechain is silent, and editor code never runs.

To regenerate the shipped Windows fixtures intentionally, use the four archived binaries pinned in `cases.json` and run `parity.py --root /path/to/archives --capture`. Review any fixture changes alongside code changes.

## CLAP state result

Run the state extension check with the product name, headless host and built module. Repeat for ADI-Q, ADI-L, ADI-Clip and ADI Still.

```sh
python Tests/AudioParity/state_contract.py ADI-Q build/parity/suite-clap-render /path/to/ADI-Q.clap
```

The host loads a saved edit, then checks that empty, random, truncated and other-product payloads each return false and preserve the saved bytes. It also restores the factory state and the edit, loads a supported older layout, and verifies the upgraded values and a second save/load.

## Project sample-rate changes

`reactivate_rates.py` keeps a single processor per format through eleven preparations, alternating the ten supported project rates and finally returning to 44.1 kHz. It compares every render with a fresh instance in the same format at the new rate. The default programme and settings must give identical audio and latency, retain the saved state and produce a finite, non-silent output. Both wrappers must report the same latency. Each descriptor in a multi-effect module gets its own run.

```sh
python Tests/AudioParity/reactivate_rates.py --vst3 "/plugins/ADI-View.vst3" --clap "/plugins/ADI-View.clap" --clap-runner build/parity/suite-clap-render --vst-name "ADI-View Send" --clap-id audio.adi.view-send --report send-clock-changes.json
```
