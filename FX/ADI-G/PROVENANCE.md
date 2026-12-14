# Where ADI-G's fitted numbers come from

Some constants of ADI-G are not written by hand. Scripts under `fit/` find them
by fitting the plug-in's model to recordings of a gate's output made for this
purpose. The recordings are kept privately and are not part of this
repository, so the scripts cannot be run from a plain checkout. They are
published so that anyone can see how each number was found.

## Generated files

| File | Written by | What it holds |
| --- | --- | --- |
| `Source/GatePathFitted.h` | `fit/path_pipeline.py` | the signal path: oversampling filters, look-ahead, key filters, bypass fades |
| `Source/GateGainFitted.inc` | `fit/pipeline.py` | the gain computer of the Classic and Ducking styles |
| `Source/GateGainCleanFitted.inc` | `fit/clean/pipeline.py` | the Clean style |
| `Source/GateGainVocalFitted.inc` | `fit/vocal/pipeline.py` | the Vocal style |
| `Source/GateGainGuitarFitted.inc` | `fit/guitar/pipeline.py` | the Guitar style |
| `Source/GateGainUpwardFitted.inc` | `fit/upward/pipeline.py` | the Upward style |
| `Tests/PathCheckData.h` | `fit/path_make_check_data.py` | the numbers `Tests/PathChecks.cpp` compares the path with |
| reference numbers in `Tests/GainChecks.cpp` | `fit/make_check_numbers.py` (prints them) | the values the gain checks compare with |
| reference numbers in `Tests/GainChecksClean.cpp` | `fit/clean/make_check_numbers.py` (prints them) | the same for the Clean style |
| reference numbers in `Tests/GainChecksUpward.cpp` | `fit/upward/check_numbers.py` (prints them) | the same for the Upward style |

The other scripts are shared helpers: `fit/gpack.py`, `fit/packlib.py`,
`fit/clean/cfit.py`, `fit/guitar/gsim.py`, `fit/vocal/vlib.py` and
`fit/upward/ulib.py`.

The checks themselves never read the recordings: they run from the numbers
written into the files above.

## Running a script

Python 3 with NumPy, SciPy and soundfile. The folder of recordings is given in
the environment variable `ADIG_RECORDINGS`; a script stops if it is not set.
The style pipelines also run this tree's check programs as simulators: build
`ADIGInterfaceChecks` first and name the build folder in `GATE_BUILD`.
Optional: `GATE_OUT` (where a copy of the result and a report are written),
`GATE_WORK` (scratch files) and `GATE_JOBS` (parallel jobs).

Each pipeline prints the text of its file and saves it in `GATE_OUT`. The path
scripts write their file into this tree; `fit/pipeline.py`,
`fit/clean/pipeline.py` and `fit/guitar/pipeline.py` do so only with `--write`;
the Vocal and Upward results are copied over by hand.
