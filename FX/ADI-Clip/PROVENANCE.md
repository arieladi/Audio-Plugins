# Where ADI-Clip's fitted numbers come from

Some files of ADI-Clip are not written by hand. Scripts under `fit/` find
their numbers by fitting the plug-in's model to recordings of a clipper's
output made for this purpose. The recordings are kept privately and are not
part of this repository, so the scripts cannot be run from a plain checkout.
They are published so that anyone can see how each number was found.

## Generated files

| File | Written by | What it holds |
| --- | --- | --- |
| `Source/ClipShapes.cpp` (the block between the `BEGIN GENERATED` and `END GENERATED` lines) | `fit/shapes/run_pipeline.py`, which ends with `fit/shapes/gen_cpp.py` | the eight clipping shapes: the Soft curve's constant, the filters in front of and after the curves, and the anchor curves of the other seven modes |
| `Source/RoutingConstants.h` | `fit/routing/run_all.py`, which ends with `fit/routing/gen_constants.py` | the routing around the shapes: crossover Q, Mid Side, Delta, Mix and the output limit |
| `Tests/ShapePackPoints.h` | `fit/shapes/gen_checks.py` (run by `fit/shapes/run_pipeline.py`) | the points `Tests/ShapeChecks.h` compares the shapes with |

The other scripts are steps and helpers of these two pipelines. In
`fit/shapes`: `fit_linear.py`, `fit_band_linear.py`, `fit_smooth.py`,
`fit_notch.py`, `build_ramp_mode.py`, `fit_filtered_mode.py` (the fitting
steps), and `fitlib.py`, `anchors.py`, `curves.py`, `filtered.py`, `lsfit.py`,
`lsherm.py`, `polish.py`, `rbj.py`, `shapemodel.py`. In `fit/routing`:
`fit_split.py`, `fit_midside.py`, `fit_output.py` and `common.py`.

The rest of the code around these files (`ClipShapes.h`, `ClipRouting.*`,
`Engine.*`) is written by hand. The checks never read the recordings: they run
from the numbers written into the files above and into `Tests/RoutingChecks.h`.

## Running a script

Python 3 with NumPy, SciPy and soundfile. The folder of recordings is given in
the environment variable `ADICLIP_RECORDINGS`; a script stops if it is not set.

The shapes pipeline also needs the impulse responses of the JUCE oversampler
the plug-in uses. `fit/shapes/tools` builds a small program, `OsDump`, that
writes them (`cmake -S fit/shapes/tools -B <build folder> -DJUCE_DIR=<JUCE 9.0.6>`);
name the built program in `ADICLIP_OSDUMP`. Optional: `ADICLIP_FIT_WORK`
(scratch files, default `fit/shapes/work`), `FIT_OUT` (the intermediate
results, default `fit/shapes/gen`), `FIT_CPP` and `FIT_TESTH` (where the two
generated files are written, default this tree).

`fit/routing/run_all.py` writes its intermediate results and logs to
`fit/routing/out` and rewrites `Source/RoutingConstants.h`.
