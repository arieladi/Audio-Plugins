# Small helpers shared by the fitting scripts: find the pack, read its index,
# read a recording and turn it into a gain trace.
#
# The pack is found through the environment variable ADIG_RECORDINGS.
import csv
import json
import os

import numpy as np
import soundfile as sf


def pack_dir():
    p = os.environ.get("ADIG_RECORDINGS")
    if not p:
        raise SystemExit("ADIG_RECORDINGS is not set")
    return p


def out_dir():
    p = os.environ.get("GATE_OUT") or os.path.join(os.getcwd(), "fit_out")
    os.makedirs(p, exist_ok=True)
    return p


_index = None


def index():
    global _index
    if _index is None:
        with open(os.path.join(pack_dir(), "tables", "recordings_index.csv"), encoding="utf-8", newline="") as f:
            _index = list(csv.DictReader(f))
    return _index


def segments():
    with open(os.path.join(pack_dir(), "signals", "segments.json"), encoding="utf-8") as f:
        return json.load(f)


def read_wav(rel):
    x, fs = sf.read(os.path.join(pack_dir(), rel), dtype="float32", always_2d=True)
    return x, fs


def signal(rate, name):
    x, fs = read_wav("signals/%d/%s.wav" % (rate, name))
    return x


def recording(rate, setting, name):
    x, fs = read_wav("recordings/%d/%s/%s.wav" % (rate, setting, name))
    return x


PROBE_PEAK = 10.0 ** (-12.0 / 20.0)


def probe_gain(rec):
    """Gain per sample from a probe_quad recording (left = sine, right = cosine)."""
    r = rec.astype(np.float64)
    return np.sqrt(r[:, 0] ** 2 + r[:, 1] ** 2) / PROBE_PEAK


def probe_gain_lr(rec, probe):
    """Per-channel gain from a probe recording, where the probe sample is not near zero."""
    r = rec.astype(np.float64)
    p = probe[: len(r)].astype(np.float64)
    g = np.full(r.shape, np.nan)
    n = min(len(p), len(r))
    ok = np.abs(p[:n]) > 0.05
    g[:n][ok] = r[:n][ok] / p[:n][ok]
    return g


def find_row(rate, setting, name):
    rel = "recordings/%d/%s/%s.wav" % (rate, setting, name)
    for r in index():
        if r["recording"] == rel:
            return r
    return None


def settings_of(row):
    """The typed settings of an index row as a dict of floats / strings."""
    d = {}
    for k, v in row.items():
        if k.startswith("typed:"):
            d[k[6:]] = v
    return d


def db(x):
    return 20.0 * np.log10(np.maximum(np.abs(x), 1e-30))
