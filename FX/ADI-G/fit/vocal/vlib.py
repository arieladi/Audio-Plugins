# Helpers of the Vocal style's fitting scripts: read the pack (through
# ADIG_RECORDINGS), gain traces under the probe, the sections of the test signals.
import json
import os
import sys

import numpy as np

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import gpack  # noqa: E402

_seg = {}


def segs(rate, name):
    if not _seg:
        for fn in ("segments.json", "segments_r2.json"):
            with open(os.path.join(gpack.pack_dir(), "signals", fn), encoding="utf-8") as f:
                d = json.load(f)
            for r, v in d.items():
                _seg.setdefault(r, {}).update(v)
    return _seg[str(rate)][name]["segments"]


def probe_db(setting, key, rate=48000):
    """Gain in dB per sample of a probe recording keyed by `key`."""
    rec = gpack.recording(rate, setting, "probe_quad__key-%s" % key)
    return gpack.db(gpack.probe_gain(rec))


def ratio_db(setting, name, rate=48000, latency=0):
    """Gain in dB per sample from out/in of the left channel (nan near zero crossings)."""
    rec = gpack.recording(rate, setting, name)[:, 0].astype(np.float64)
    x = gpack.signal(rate, name)[:, 0].astype(np.float64)
    n = min(len(x), len(rec) - latency)
    g = np.full(n, np.nan)
    ok = np.abs(x[:n]) > 1e-5
    g[ok] = np.abs(rec[latency:latency + n][ok] / x[:n][ok])
    return 20 * np.log10(np.maximum(g, 1e-30)), x[:n]


def typed(setting, name, rate=48000):
    return gpack.settings_of(gpack.find_row(rate, setting, name))


ON_MS = [0.0, 0.1, 0.2, 0.5, 1, 2, 5, 10, 20, 50, 100, 200, 400]
OFF_MS = [0, 5, 10, 20, 50, 100, 150, 200, 300, 500, 700, 1000, 1400]


def table(g, rate, seglist, kinds=("on", "burst"), on_ms=ON_MS, off_ms=OFF_MS, out=print):
    for s in seglist:
        if s["kind"] not in kinds:
            continue
        a, n = s["start"], s["length"]
        on = " ".join("%6.1f" % g[min(a + int(round(t * rate / 1000)), a + n - 1)] for t in on_ms)
        off = " ".join("%6.1f" % g[min(a + n + int(round(t * rate / 1000)), len(g) - 1)] for t in off_ms)
        out("%6s %7.1fms | on %s | off %s" % (s.get("level_dbfs"), n * 1000.0 / rate, on, off))
