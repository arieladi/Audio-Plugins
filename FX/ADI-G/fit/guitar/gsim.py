# Helpers of the Guitar style's fitting scripts: run the style's simulator
# (ADIGGainChecksGuitar, built from this tree) on a key signal of the pack and
# compare its gain with the gain read from a probe recording.
#
# The simulator is found through GATE_SIM_OWN, or under GATE_BUILD.
import glob
import os
import subprocess
import sys
import tempfile

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))  # fit/gpack.py (common)
import gpack  # noqa: E402

_sim = None


def sim_path():
    global _sim
    if _sim:
        return _sim
    p = os.environ.get("GATE_SIM_OWN")
    if not p:
        b = os.environ.get("GATE_BUILD")
        if not b:
            raise SystemExit("GATE_SIM_OWN or GATE_BUILD must be set")
        hits = sorted(glob.glob(os.path.join(b, "**", "ADIGGainChecksGuitar.exe"), recursive=True))
        hits += sorted(glob.glob(os.path.join(b, "**", "ADIGGainChecksGuitar"), recursive=True))
        if not hits:
            raise SystemExit("ADIGGainChecksGuitar not found under " + b)
        p = hits[0]
    _sim = p
    return p


def work_dir():
    p = os.environ.get("GATE_WORK") or tempfile.gettempdir()
    p = os.path.join(p, "guitar_fit")
    os.makedirs(p, exist_ok=True)
    return p


_keys = {}


def key_file(rate, name, stereo=False):
    """The key signal as a raw float file for the simulator (written once)."""
    tag = "%d_%s_%d" % (rate, name, 2 if stereo else 1)
    if tag not in _keys:
        path = os.path.join(work_dir(), "key_%s_%d.f32" % (tag, os.getpid()))
        x = gpack.signal(rate, name)
        (x if stereo else x[:, 0]).astype(np.float32).tofile(path)
        _keys[tag] = path
    return _keys[tag]


def settings_args(row):
    """The simulator's setting arguments for an index row of the pack."""
    t = gpack.settings_of(row)
    a = ["thr=%s" % t["Threshold"], "rat=%s" % t["Ratio"], "rng=%s" % t["Range"], "knee=%s" % t["Knee"],
         "att=%s" % t["Attack"], "rel=%s" % t["Release"], "hold=%s" % t["Hold"]]
    return a


def run(rate, keyname, args, numbers=None, tag="x", stereo=False):
    """The style's gain (linear, per sample) for a key signal of the pack."""
    out = os.path.join(work_dir(), "gain_%s_%d.f32" % (tag, os.getpid()))
    cmd = [sim_path(), "sim", str(rate), key_file(rate, keyname, stereo), out] + list(args)
    if stereo:
        cmd.append("stereo=1")
    for k, v in (numbers or {}).items():
        cmd.append("f.%s=%.17g" % (k, v))
    subprocess.run(cmd, check=True)
    g = np.fromfile(out, dtype=np.float32)
    return g.reshape(-1, 2) if stereo else g


def probe_db(rate, setting, keyname):
    """The reference's gain in dB from a probe recording keyed by `keyname`."""
    return gpack.db(gpack.probe_gain(gpack.recording(rate, setting, "probe_quad__key-" + keyname)))


def model_db(rate, setting, keyname, numbers=None, tag="x"):
    row = gpack.find_row(rate, setting, "probe_quad__key-" + keyname)
    return gpack.db(run(rate, keyname, settings_args(row), numbers, tag))


def compare(rate, setting, keyname, numbers=None, tag="x"):
    """(reference gain dB, model gain dB) over the length of the key."""
    ref = probe_db(rate, setting, keyname)
    mod = model_db(rate, setting, keyname, numbers, tag)
    n = min(len(ref), len(mod))
    return ref[:n], mod[:n]
