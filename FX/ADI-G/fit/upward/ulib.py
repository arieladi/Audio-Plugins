# Helpers of the Upward style's fitting scripts: pick recordings of the pack,
# read the reference's gain from them sample by sample, run the style's
# simulator (ADIGGainChecksUpward, built with ADIGInterfaceChecks) on the same
# trigger and compare.
#
# Environment: ADIG_RECORDINGS (required), GATE_OUT, GATE_WORK,
# GATE_BUILD (or GATE_SIM_OWN for the simulator), GATE_JOBS.
import csv
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

import numpy as np
import soundfile as sf

PROBE_PEAK = 10.0 ** (-12.0 / 20.0)


def pack_dir():
    p = os.environ.get("ADIG_RECORDINGS")
    if not p:
        raise SystemExit("ADIG_RECORDINGS is not set")
    return p


def out_dir():
    p = os.environ.get("GATE_OUT") or os.path.join(os.getcwd(), "fit_out")
    os.makedirs(p, exist_ok=True)
    return p


def work_dir():
    p = os.environ.get("GATE_WORK") or os.path.join(out_dir(), "work")
    p = os.path.join(p, "upward")
    os.makedirs(p, exist_ok=True)
    return p


def jobs():
    return max(1, int(os.environ.get("GATE_JOBS", "3")))


def find_sim():
    p = os.environ.get("GATE_SIM_OWN")
    if p and os.path.exists(p):
        return p
    b = os.environ.get("GATE_BUILD")
    if b:
        for root, _dirs, files in os.walk(b):
            for f in files:
                if f in ("ADIGGainChecksUpward.exe", "ADIGGainChecksUpward"):
                    return os.path.join(root, f)
    raise SystemExit("the simulator ADIGGainChecksUpward was not found (GATE_BUILD or GATE_SIM_OWN)")


_index = None


def index():
    global _index
    if _index is None:
        with open(os.path.join(pack_dir(), "tables", "recordings_index.csv"), encoding="utf-8", newline="") as f:
            _index = [r for r in csv.DictReader(f) if r["style"] == "upw"]
    return _index


def db(x):
    return 20.0 * np.log10(np.maximum(np.abs(x), 1e-30))


def num(text, default=0.0):
    try:
        return float(text)
    except ValueError:
        return default


def readable(row):
    """True where the reference's gain can be read sample by sample and the
    trigger is the file as it is: Oversampling off, no key filter, Left/Right,
    wet only, no pans or levels, not bypassed, no events."""
    t = lambda k: row["typed:" + k]
    if row["condition"] != "fresh instance" or row["events"]:
        return False
    if t("Lookahead Enabled") not in ("Off", "Disabled", "Not Enabled", ""):
        return False  # the audio is late against the gain there: not compared
    if t("Oversampling") != "Off" or t("Channel Mode") != "Left/Right":
        return False
    if t("Bypass") != "Not Bypassed" or (t("Host Bypass") or "Not Bypassed") != "Not Bypassed":
        return False
    if t("Audition Side Chain") != "Off":
        return False
    expert = t("Expert Mode") == "On"
    if expert:
        if num(t("Low Pass Frequency")) != 30000 or num(t("High Pass Frequency")) != 5:
            return False
        if t("Dry Level") != "-INF" or num(t("Wet Level")) != 0 or num(t("Wet Pan")) != 0:
            return False
    if num(t("Input Level")) != 0 or num(t("Output Level")) != 0 or num(t("Input Pan")) != 0 or num(t("Output Pan")) != 0:
        return False
    if row["layout"] != "stereo":
        return False
    external = expert and t("Side Chain Input Signal") != "Normal input"
    if external:
        return os.path.basename(row["input"]) == "probe_quad.wav" and bool(row["key"]) and row["key"].endswith(".wav")
    return os.path.basename(row["input"]) not in ("probe_quad.wav", "impulse.wav", "impulse_neg.wav", "tsilence.wav", "sweeps.wav")


def select(pattern=None, rate=48000, runs=("1",), names=None):
    import re
    rx = re.compile(pattern) if pattern else None
    rows = []
    for r in index():
        if int(r["rate"]) != rate or r["run"] not in runs or not readable(r):
            continue
        if rx and not rx.search(r["recording"]):
            continue
        if names is not None and r["recording"] not in names:
            continue
        rows.append(r)
    return rows


_wav = {}


def read_wav(rel):
    if rel not in _wav:
        x, _fs = sf.read(os.path.join(pack_dir(), rel), dtype="float32", always_2d=True)
        if len(_wav) > 40:
            _wav.clear()
        _wav[rel] = x
    return _wav[rel]


def is_probe(row):
    return os.path.basename(row["input"]) == "probe_quad.wav"


def trigger_file(row):
    return row["key"] if is_probe(row) else row["input"]


def reference_gain(row):
    """The reference's gain per trigger sample (linear; nan where it cannot be read)."""
    rec = read_wav(row["recording"]).astype(np.float64)
    lat = int(num(row["reported_latency"]))
    trig = read_wav(trigger_file(row))
    n = len(trig)
    if is_probe(row):
        used = int(num(row["input_frames_used"], n))
        n = min(n, used)
        g = np.sqrt(rec[:, 0] ** 2 + rec[:, 1] ** 2) / PROBE_PEAK
        g = g[lat:lat + n]
        out = np.full(n, np.nan)
        out[: len(g)] = g
        return out
    x = trig[:, 0].astype(np.float64)
    y = rec[lat:lat + n, 0]
    out = np.full(n, np.nan)
    m = len(y)
    peak = np.max(np.abs(x)) if n else 0.0
    ok = np.abs(x[:m]) > max(1.0e-4, 0.0)
    # keep away from zero crossings: the local size of the input decides
    out[:m][ok] = y[ok] / x[:m][ok]
    bad = np.abs(x[:m]) < 0.2 * np.maximum.reduce([np.abs(np.roll(x[:m], k)) for k in (-3, -2, -1, 0, 1, 2, 3)])
    out[:m][bad] = np.nan
    if peak <= 0.0:
        out[:] = np.nan
    return out


def sim_args(row):
    t = lambda k: row["typed:" + k]
    a = ["uthr=" + t("Threshold (Upward)"), "urat=" + t("Ratio (Upward)"), "rng=" + t("Range"), "knee=" + t("Knee"),
         "att=" + t("Attack"), "rel=" + t("Release"), "hold=" + t("Hold")]
    if t("Expert Mode") == "On":
        a += ["expert=1", "mixl=" + t("Left Side Chain Mix"), "mixr=" + t("Right Side Chain Mix"),
              "levl=" + t("Left Side Chain Level"), "levr=" + t("Right Side Chain Level")]
    return a


def key_path(rel):
    """The trigger file as raw 32-bit floats, two channels interleaved."""
    p = os.path.join(work_dir(), rel.replace("/", "_") + ".f32")
    if not os.path.exists(p):
        x = read_wav(rel)
        if x.shape[1] == 1:
            x = np.repeat(x, 2, axis=1)
        tmp = p + ".%d.tmp" % os.getpid()
        x.astype("<f4").tofile(tmp)
        os.replace(tmp, p)
    return p


_counter = [0]


def simulate(rows, extra=(), per_row_extra=None, tag="s"):
    """Runs the simulator for every row; returns the left gain of each (linear)."""
    sim = find_sim()
    n = len(rows)
    if n == 0:
        return []
    _counter[0] += 1
    stamp = "%s_%d_%d" % (tag, os.getpid(), _counter[0])
    outs = [os.path.join(work_dir(), "g_%s_%d.f32" % (stamp, i)) for i in range(n)]
    lines = []
    for i, r in enumerate(rows):
        a = [r["rate"], key_path(trigger_file(r)), outs[i], "stereo=1"] + sim_args(r) + list(extra)
        if per_row_extra is not None:
            a += list(per_row_extra[i])
        lines.append(" ".join(a))
    k = min(jobs(), n)
    chunks = [lines[i::k] for i in range(k)]

    def run(c):
        lst = os.path.join(work_dir(), "l_%s_%d.txt" % (stamp, c))
        with open(lst, "w", encoding="ascii", newline="\n") as f:
            f.write("\n".join(chunks[c]) + "\n")
        r = subprocess.run([sim, "batch", lst], capture_output=True, text=True)
        os.remove(lst)
        if r.returncode != 0:
            raise SystemExit("simulator failed (%d): %s" % (r.returncode, r.stderr[-400:]))

    with ThreadPoolExecutor(k) as ex:
        list(ex.map(run, range(k)))
    res = []
    for o in outs:
        g = np.fromfile(o, dtype="<f4").reshape(-1, 2)[:, 0].astype(np.float64)
        os.remove(o)
        res.append(g)
    return res


def compare(ref, got):
    """Difference in dB where the reference can be read: (rms, worst, seconds beyond 1 dB, seconds beyond 3 dB) per 48000."""
    n = min(len(ref), len(got))
    ok = np.isfinite(ref[:n]) & (ref[:n] > 0)
    if not ok.any():
        return None
    d = db(got[:n][ok]) - db(ref[:n][ok])
    return float(np.sqrt(np.mean(d * d))), float(np.max(np.abs(d))), int(np.sum(np.abs(d) > 1.0)), int(np.sum(np.abs(d) > 3.0)), d, np.nonzero(ok)[0]


def say(*a):
    print(*a)
    sys.stdout.flush()
