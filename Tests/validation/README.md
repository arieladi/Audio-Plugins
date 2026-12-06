# Release artifact validation

Run from the repository root with Python 3. The runner takes bundle paths from the build under test. It records each loaded module's SHA-256, each validator's SHA-256, the command line, exit code, logs and result in a new directory. Supply the whole VST3 bundle on Windows or macOS. Use a fresh output directory for each run.

```powershell
python Tests/validation/validate_formats.py --pluginval <pluginval.exe> --clap-validator <clap-validator.exe> --output <new-results-directory> <plugin.vst3> <plugin.clap>
```

The default VST3 run uses strictness 10, seed 1130 and `--skip-gui-tests`. The separate interactive testing session runs the same command with `--with-editor` for the full pluginval gate. CLAP runs all tests offered by the pinned validator, with one worker. Inspect any `warning` and `skipped` results in the JSON for the extensions the plug-in advertises.

| Windows x64 tool | Archive SHA-256 | Extracted executable SHA-256 |
| --- | --- | --- |
| [pluginval v1.0.4](https://github.com/Tracktion/pluginval/releases/tag/v1.0.4) | `c08e61ce3b96db41636f8ec7e76f4c7e2c13ebdac7fa1b5a1f52b4f32ec715ab` | `f4ac5c31c5544a434f73e686b816861d92c22ae849d69ad693681cbc9522fcd8` |
| [clap-validator 0.4.1](https://github.com/free-audio/clap-validator/releases/tag/0.4.1) | `d935c3af0a45c3911ea2e900f4aa5d6709dac82bb485f0c4ce28648ab2cd0c10` | `825439ad3ff98770a24656013eeb11591407687b97058e1db9549c4f7d53e38a` |

Use `Get-FileHash -Algorithm SHA256 <file>` to verify either file. The CLAP archive matches the upstream release asset digest. The pluginval digest is the local pin of the upstream archive.

Build the targets registered by `ctest --test-dir <build-dir> -N` before running `ctest --test-dir <build-dir> -C Release --output-on-failure -j1`. Check the render and state fixtures in `Tests/AudioParity` against the candidate modules as a separate gate. The allocation counts in `ADILWorkflowTests` cover selected engine operations. Wrapper calls, host automation, other plug-ins and contention require their own evidence.

### Callback probes on Windows x64

Use the Python environment from `Tests/AudioParity` and Microsoft's x64 console debugger. The probe warms the module, then makes two calls on the same thread with the same plug-in, passing 256 and 4096 silent stereo samples at 48 kHz and a block size of 256. It records direct plug-in calls to `RtlEnterCriticalSection` and Windows heap allocation, reallocation or release calls with a plug-in frame in the first 15 stack entries. It reports observations from the hosting process separately. A nonzero exit means a plug-in operation was observed or the probe could not complete.

```powershell
python Tests/validation/audit_windows_callbacks.py <plugin.vst3> --cdb <cdb.exe> --output <new-trace-directory>
```

For CLAP, build the diagnostic host in an x64 compiler environment, using the same CLAP headers as the wrapped effect. Pass the path to the executable in each run.

```powershell
cmake -S Tests/validation -B build/validation -DCLAP_INCLUDE_DIR=<path-to-clap/include>
cmake --build build/validation --config Release --parallel 1
python Tests/validation/audit_windows_callbacks.py <plugin.clap> --cdb <cdb.exe> --clap-host <suite-clap-audit.exe> --output <new-idle-directory>
python Tests/validation/audit_windows_callbacks.py <plugin.clap> --cdb <cdb.exe> --clap-host <suite-clap-audit.exe> --automate --output <new-automation-directory>
```

The CLAP host warms 32 silent blocks, then measures 1 block and 16 consecutive blocks. A host-owned lock and allocation/free pair verify that the probes fire in each interval. With `--automate`, the first parameter advertised as continuous and automatable alternates between 47% and 53% of its range once per callback. The result includes the tested parameter and test host digest.

The raw trace and JSON cover the indicated module, parameters and silent input. MIDI, other parameters, reconfiguration, live input, other synchronisation primitives and other platforms require additional coverage. Use a separate uninstrumented run to measure CPU.
