# Prints the numbers that Tests/GainChecksUpward.cpp compares the style with:
# the reference's gain in dB, read sample by sample from the probe recording of
# the base setting keyed by `tstep` (48 kHz), at fixed times after the 0.5 s
# section at -10 dBFS starts and after it ends. Copy the two printed lines into
# the check.
#
#   ADIG_RECORDINGS=<recordings folder> python check_numbers.py
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ulib

RATE = 48000
ON_MS = [0.25, 0.5, 1.0, 2.0, 5.0, 20.0, 100.0, 400.0]
OFF_MS = [1.0, 5.0, 20.0, 50.0, 100.0, 200.0, 500.0, 1000.0]


def main():
    rows = [r for r in ulib.select("48000/upw_expon_scext/probe_quad__key-tstep[.]wav", RATE)]
    g = ulib.reference_gain(rows[0])
    with open(os.path.join(ulib.pack_dir(), "signals", "segments.json"), encoding="utf-8") as f:
        segs = json.load(f)[str(RATE)]["tstep"]["segments"]
    s = [x for x in segs if x["kind"] == "on" and x["level_dbfs"] == -10][0]
    on, off = s["start"], s["start"] + s["length"]
    print("section at -10 dBFS: starts at sample %d, %d samples long" % (on, s["length"]))
    print("onDb[]  = {" + ", ".join("%.4f" % ulib.db(g[on + int(round(t * RATE / 1000.0))]) for t in ON_MS) + "};  // at " + ", ".join("%g" % t for t in ON_MS) + " ms")
    print("offDb[] = {" + ", ".join("%.4f" % ulib.db(g[off + int(round(t * RATE / 1000.0))]) for t in OFF_MS) + "};  // at " + ", ".join("%g" % t for t in OFF_MS) + " ms")


if __name__ == "__main__":
    main()
