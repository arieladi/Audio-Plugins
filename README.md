# ADI Audio Plugins

Independent audio tools for ADI Suite. This source tree contains plugin implementations, mathematical tests and build scripts only. Measurement tooling, external plugin loaders, private recordings and local development archives are not part of this project.

| Product | Source | Processing |
| --- | --- | --- |
| ADI-Q | `FX/ADI-Q` | 24-band dynamic equalizer |
| ADI-L | `FX/ADI-L` | True-peak limiter |
| ADI-Clip | `FX/ADI-Clip` | Single-band and four-band clipper |
| ADI Still | `FX/ADI Still` | Spectral resonance suppression |

## Build

The root build defines VST3, CLAP and standalone targets for all four effects. On Windows x64 use Visual Studio 2022 with its C++ workload, the Windows SDK, Git and CMake 3.24 or later. From the source root run

```sh
cmake --preset windows
cmake --build --preset release
ctest --preset release
```

For an equalizer-only Windows build use `scripts/build-q.ps1`. For Still use `scripts/build.ps1`. The macOS Xcode configure presets are `macos-arm64` and `macos-universal`. Each has a matching build and test preset with the suffix `-release`.

All four effects use JUCE 9.0.6 at `654bdbc7a9db0dae90849b44abe91f339e9f0768` and the CLAP adapter specified in `cmake/SuiteDependencies.cmake`. Q selects its own host-gesture and Windows rendering patches at compile time. Use `ADI_JUCE_DIR` and `FETCHCONTENT_SOURCE_DIR_ADI_CLAP` to supply local dependency sources. The CLAP source must include both SDK submodules.

## Distribution

The project is distributed under AGPL-3.0-or-later, following the repository's open-source policy and JUCE's open-source licensing option. Dependency notices and their original licenses remain in `THIRD_PARTY.md` and the vendored source directories. Do not remove them. No external plugin, factory sample, preset bank or artwork is required or included.

Still release assets are prepared locally in `FX/ADI Still/Release` and ignored by Git. Keep the corresponding-source archive alongside the binary archive. Preparing local assets does not publish a GitHub release.

To prepare assets, use Python 3.11+ and run `python scripts/package-still.py --juce-dir <pinned-clean-JUCE-checkout> --build`. CMake must be on PATH, or pass its executable path using `--cmake`. This rebuilds and checks the Windows x64 release, records source/dependency/binary hashes, and creates both archives. Without `--build`, an unchanged successful build receipt is required. An existing release directory is never overwritten; choose a new `--destination` inside the Still product folder for another release.

The public test suite uses generated signals, analytical equations and state/UI invariants. Its scope is not third-party equivalence or universal real-time certification. See each product's README for controls and limitations.

## Contributing

Run `git config core.hooksPath .githooks` once after cloning. `scripts/word_guard.py` keeps a private list of words out of the files and the commit messages; the same check runs on every push and pull request. A `private/` folder, which git ignores, is the place for local notes.
