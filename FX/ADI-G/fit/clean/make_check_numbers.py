# Prints the numbers Tests/GainChecksClean.cpp compares the Clean style with:
# the reference's gain at fixed times, read from probe recordings of the pack
# (48 kHz, base setting unless said). Paste the output over the block marked
# "reference numbers" in that file.
#
#   ADIG_RECORDINGS=<recordings folder> python make_check_numbers.py
import os
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import gpack  # noqa: E402

RATE = 48000


def gain_db(setting, key):
    return gpack.db(gpack.probe_gain(gpack.recording(RATE, setting, "probe_quad__key-" + key)))


def sections(key):
    return [s for s in gpack.segments()[str(RATE)][key]["segments"] if s["kind"] != "bed"]


def table(name, comment, setting, key, which, from_end, times_ms):
    g = gain_db(setting, key)
    s = sections(key)[which]
    origin = s["start"] + (s["length"] if from_end else 0)
    print("// %s (%s, key %s)" % (comment, setting, key))
    print("const Reading %s[] = {" % name)
    for t in times_ms:
        print("    {%.4g, %.3f}," % (t, g[origin + int(round(t * RATE / 1000.0))]))
    print("};")


def main():
    print("// ---- reference numbers: written by fit/clean/make_check_numbers.py from the recordings (see PROVENANCE.md) ----")
    off = [30, 50, 100, 200, 300, 500]
    table("afterLongSection", "after the 0.5 s section at -10 dBFS ends: ms, gain dB", "cle_expon_scext", "tstep", 2, True, off)
    table("afterHalfMsBurst", "after the 0.5 ms burst ends", "cle_expon_scext", "tburst", 0, True, [30, 50, 80, 100, 150])
    table("after50MsBurst", "after the 50 ms burst ends", "cle_expon_scext", "tburst", 6, True, [30, 50, 100, 150, 200])
    table("after200MsBurst", "after the 200 ms burst ends", "cle_expon_scext", "tburst", 8, True, [50, 100, 200, 300, 400])
    table("afterLongRelease0", "Release 0 ms, after the 0.5 s section", "cle_rel0_expon_scext", "tstep", 2, True, off)
    table("afterLongRelease1000", "Release 1000 ms, after the 0.5 s section", "cle_rel1000_expon_scext", "tstep", 2, True, [100, 200, 500, 1000])
    table("afterLongRatio2", "Ratio 2, Range 100, Release 0, after the 0.5 s section", "cle_rat2_rng100_rel0_expon_scext", "tstep", 2, True, [100, 200, 500, 1000])
    table("afterLongHold50", "Hold 50 ms, after the 0.5 s section", "cle_hold50_expon_scext", "tstep", 2, True, [50, 100, 200, 300, 500])
    table("opening", "the opening of the 0.5 s section at -10 dBFS", "cle_expon_scext", "tstep", 2, False, [0.125, 0.25, 0.5, 1.0])
    print("// the closed gate on the -50 dBFS bed: Ratio 2 Range 100; Range 6; base")
    print("const double closedRatio2 = %.4f, closedRange6 = %.4f, closedBase = %.4f;" % (
        gain_db("cle_rat2_rng100_rel0_expon_scext", "tstep")[47900], gain_db("cle_rng6_expon_scext", "tstep")[47900],
        gain_db("cle_expon_scext", "tstep")[47900]))
    print("// ---- end of the reference numbers ----")


if __name__ == "__main__":
    main()
