"""Small helpers shared by the path fitting scripts.

The pack is found through the environment variable ADIG_RECORDINGS. Nothing here
holds a folder name.
"""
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
    """All index lines as dictionaries, keyed by recording path."""
    global _index
    if _index is None:
        path = os.path.join(pack_dir(), "tables", "recordings_index.csv")
        with open(path, newline="", encoding="utf-8") as f:
            _index = {r["recording"]: r for r in csv.DictReader(f)}
    return _index


def rec_path(rate, setting, name):
    return "recordings/%d/%s/%s.wav" % (rate, setting, name)


def has(rate, setting, name):
    return rec_path(rate, setting, name) in index()


def read(rel):
    """Read a file of the pack as float64, shape (frames, channels)."""
    data, rate = sf.read(os.path.join(pack_dir(), rel), dtype="float32", always_2d=True)
    return data.astype(np.float64), rate


def read32(rel):
    data, rate = sf.read(os.path.join(pack_dir(), rel), dtype="float32", always_2d=True)
    return data, rate


def recording(rate, setting, name):
    return read(rec_path(rate, setting, name))[0]


def signal(rate, name):
    return read("signals/%d/%s.wav" % (rate, name))[0]


def segments():
    with open(os.path.join(pack_dir(), "signals", "segments.json"), encoding="utf-8") as f:
        return json.load(f)


def latency(rate, setting, name):
    return int(index()[rec_path(rate, setting, name)]["reported_latency"])


def db(x):
    return 20.0 * np.log10(np.maximum(np.abs(x), 1e-300))


def rel_db(err, ref):
    """rms(err) / rms(ref) in dB."""
    e = np.sqrt(np.mean(np.square(err)))
    r = np.sqrt(np.mean(np.square(ref)))
    if r == 0.0:
        return -np.inf if e == 0.0 else np.inf
    if e == 0.0:
        return -np.inf
    return 20.0 * np.log10(e / r)
