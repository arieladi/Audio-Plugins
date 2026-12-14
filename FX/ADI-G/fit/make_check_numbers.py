# Prints the reference numbers that Tests/GainChecks.cpp compares with, read
# from the pack's probe recordings (ADIG_RECORDINGS). Run it when the pack changes
# and copy the numbers into the check by hand; the check itself never reads
# the pack.
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gpack  # noqa: E402

RATE = 48000


def main():
    seg = gpack.segments()[str(RATE)]
    g = gpack.db(gpack.probe_gain(gpack.recording(RATE, "cla_expon_scext", "probe_quad__key-tstep")))
    on = [s for s in seg["tstep"]["segments"] if s["kind"] == "on" and s["level_dbfs"] == 0][0]
    st, en = on["start"], on["start"] + on["length"]
    print("Classic base, key tstep, the section at 0 dBFS:")
    print("  10 ms before the start      %8.2f dB" % g[st - 480])
    print("  1 ms after the start        %8.2f dB" % g[st + 48])
    print("  0.4 s after the start       %8.2f dB" % g[st + 19200])
    print("  100 ms after the end        %8.2f dB" % g[en + 4800])
    print("  300 ms after the end        %8.2f dB" % g[en + 14400])
    g = gpack.db(gpack.probe_gain(gpack.recording(RATE, "cla_expon_scext", "probe_quad__key-steps1k")))
    print("Classic base, key steps1k, gain at the end of each step:")
    for s in seg["steps1k"]["segments"]:
        if -40 <= s["level_dbfs"] <= -28:
            n = s["start"] + s["length"] - 200
            print("  %-16s %4d dBFS  %8.2f dB" % (s["kind"], s["level_dbfs"], np.median(g[n - 2000:n])))


if __name__ == "__main__":
    main()
