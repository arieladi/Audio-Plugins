# Helpers of the Clean style's fits: read the pack's recordings as gain traces,
# run the style's simulator (ADIGGainChecksClean) on key signals with any set
# of numbers, and compare.
#
# Environment: ADIG_RECORDINGS (the pack), GATE_BUILD or GATE_SIM_OWN (where the
# simulator is), GATE_WORK (scratch), GATE_OUT (results).
import os
import subprocess
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import gpack  # noqa: E402

RATE = 48000
MS = RATE // 1000

# The layout of clean::Fit (GateGainClean.h): name, number of entries.
FIELDS = [("detRise", 1), ("detFall", 1), ("detFallPerHold", 1), ("window", 1), ("windowPerHold", 1), ("trim", 1),
          ("under1k", 1), ("offset", 1), ("hyst", 1), ("lift", 1),
          ("attTau", 10), ("attTau2", 10), ("relFast", 1), ("relFastPer", 1),
          ("relSlow", 1), ("relSlowPer", 1), ("relRound", 1), ("relRoundPer", 1), ("relWait", 1), ("relWaitPer", 1), ("chargeDelay", 1), ("chargeLeak", 1), ("chargeRise", 1), ("chargeRisePer", 1), ("relRatioExtra", 5), ("relRange", 8),
          ("tailShare", 1), ("tailSharePer", 1), ("tail", 1), ("tailPer", 1)]
ATTACK_GRID = [0.0, 0.1, 0.3, 1.0, 3.0, 10.0, 30.0, 100.0, 300.0, 1000.0]
RELEASE_GRID = [0.0, 3.0, 10.0, 30.0, 100.0, 300.0, 1000.0, 2500.0, 5000.0]
RATIO_GRID = [1.5, 2.0, 3.0, 4.0, 6.0]
RANGE_GRID = [3.0, 6.0, 12.0, 20.0, 35.0, 50.0, 70.0, 100.0]


def find_sim():
    p = os.environ.get("GATE_SIM_OWN")
    if p and os.path.exists(p):
        return p
    b = os.environ.get("GATE_BUILD")
    if b:
        for root, _dirs, files in os.walk(b):
            for f in sorted(files):
                if f in ("ADIGGainChecksClean.exe", "ADIGGainChecksClean"):
                    return os.path.join(root, f)
    raise SystemExit("the simulator ADIGGainChecksClean was not found (GATE_BUILD or GATE_SIM_OWN)")


def work_dir():
    p = os.environ.get("GATE_WORK") or os.path.join(gpack.out_dir(), "work")
    os.makedirs(p, exist_ok=True)
    return p


_signal = {}


def signal_left(name):
    if name not in _signal:
        _signal[name] = gpack.signal(RATE, name)[:, 0].astype(np.float32)
    return _signal[name]


_keyfile = {}


def key_file(name):
    """The left channel of a pack signal as raw float32, written once."""
    if name not in _keyfile:
        p = os.path.join(work_dir(), "key_%s_%d.f32" % (name, os.getpid()))
        signal_left(name).tofile(p)
        _keyfile[name] = p
    return _keyfile[name]


def per_ms(x):
    n = len(x) // MS
    return np.sqrt(np.mean(np.asarray(x[:n * MS], dtype=np.float64).reshape(n, MS) ** 2, axis=1))


_target = {}


def target(setting, recording):
    """The reference's gain of a 48 kHz recording: (per sample or None, per ms, key signal name).
    Probe recordings give the gain per sample; other recordings (a tone on the
    main input, Oversampling off, no look-ahead) give rms(out) / rms(in) per ms."""
    k = (setting, recording)
    if k not in _target:
        rec = gpack.recording(RATE, setting, recording)
        if recording.startswith("probe_quad__key-"):
            key = recording[len("probe_quad__key-"):]
            g = gpack.probe_gain(rec)[:len(signal_left(key))]
            _target[k] = (g, per_ms(g), key)
        else:
            x = signal_left(recording).astype(np.float64)
            n = min(len(x), len(rec))
            xin = per_ms(x[:n])
            _target[k] = (None, per_ms(rec[:n, 0]) / np.maximum(xin, 1e-12), recording)
    return _target[k]


def fit_words(f):
    words = []
    for name, count in FIELDS:
        v = f[name]
        if count == 1:
            words.append("f.%s=%.9g" % (name, float(v)))
        else:
            for i in range(count):
                words.append("f.%s.%d=%.9g" % (name, i, float(v[i])))
    return words


def setting_words(s):
    return ["%s=%.9g" % (k, float(v)) for k, v in sorted(s.items())]


_run = [0]


def simulate(f, jobs):
    """jobs: list of (key signal name, settings dict). Returns the gain per sample of each.
    The runs are shared out over up to three simulator processes (GATE_JOBS)."""
    w = work_dir()
    _run[0] += 1
    tag = "%d_%d" % (os.getpid(), _run[0] % 4)
    fw = " ".join(fit_words(f))
    parts = max(1, min(3, int(os.environ.get("GATE_JOBS", "3")), len(jobs)))
    outs = []
    lines = [[] for _ in range(parts)]
    for i, (key, s) in enumerate(jobs):
        o = os.path.join(w, "g_%s_%d.f32" % (tag, i))
        outs.append(o)
        lines[i % parts].append("%s %s %s %s" % (key_file(key), o, " ".join(setting_words(s)), fw))
    procs = []
    for k in range(parts):
        lst = os.path.join(w, "list_%s_%d.txt" % (tag, k))
        with open(lst, "w") as fh:
            fh.write("\n".join(lines[k]) + "\n")
        procs.append(subprocess.Popen([find_sim(), "simlist", str(RATE), lst]))
    for p in procs:
        if p.wait() != 0:
            raise SystemExit("the simulator failed")
    return [np.fromfile(o, dtype=np.float32).astype(np.float64) for o in outs]


def model_ms(gain, key, probe):
    """What the pack's reading of this simulated gain would be, per ms."""
    if probe:
        return per_ms(gain)
    x = signal_left(key).astype(np.float64)
    n = min(len(x), len(gain))
    return per_ms(gain[:n] * x[:n]) / np.maximum(per_ms(x[:n]), 1e-12)


def db(x):
    return 20.0 * np.log10(np.maximum(np.abs(x), 1e-7))


def segments(name):
    return gpack.segments()[str(RATE)][name]["segments"]


def loud_sections(name):
    """(start sample, end sample, level) of the loud sections of a timing signal."""
    return [(s["start"], s["start"] + s["length"], s.get("level_dbfs", 0.0)) for s in segments(name) if s["kind"] != "bed"]


# The settings a pack setting name stands for (only what the fits use).
def parse_setting(name):
    s = {"thr": -30.0, "rat": 10.0, "rng": 50.0, "knee": 0.0, "att": 1.0, "rel": 100.0, "hold": 2.0}
    for part in name.split("_")[1:]:
        for k in ("thr", "rat", "rng", "knee", "att", "rel", "hold"):
            if part.startswith(k) and (part[len(k):].replace(".", "").replace("-", "").isdigit()):
                s[k] = float(part[len(k):])
    return s


def default_fit():
    """Starting values only; every number is replaced by the pipeline."""
    return {"detRise": 0.05, "detFall": 4.7, "detFallPerHold": 0.14, "window": 1.0, "windowPerHold": 0.75, "trim": 0.0,
            "under1k": 0.14, "offset": 4.36, "hyst": 10.0, "lift": 0.347,
            "attTau": [0.2, 0.5, 0.6, 0.7, 2.0, 6.0, 20.0, 66.0, 200.0, 660.0], "attTau2": [0.08] * 10,
            "relFast": 13.7, "relFastPer": 0.0863, "relSlow": 88.0, "relSlowPer": 0.127, "relRound": 7.0, "relRoundPer": 0.02, "relWait": 2.0, "relWaitPer": 0.04, "chargeDelay": 66.0, "chargeLeak": 200.0,
            "chargeRise": 290.0, "chargeRisePer": 0.07, "relRatioExtra": [945.0, 770.0, 420.0, 70.0, 0.0],
            "relRange": [1.6, 1.29, 1.12, 1.056, 1.01, 1.0, 1.0, 1.0],
            "tailShare": 0.0, "tailSharePer": 0.0, "tail": 400.0, "tailPer": 1.0}
