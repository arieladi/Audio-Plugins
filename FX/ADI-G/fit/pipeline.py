# The one command that makes every fitted number of the gain computer's common
# part (the styles Classic and Ducking). Clean, Vocal, Guitar
# and Upward each have a pipeline of their own (fit/clean/pipeline.py and so on).
#
#   ADIG_RECORDINGS=<recordings folder> GATE_BUILD=<build folder> python fit/pipeline.py [--write] [styles...]
#
# It reads the pack's recordings, measures the numbers described in
# Source/GateGainFit.h for Classic and Ducking and prints the text of
# Source/GateGainFitted.inc. The text is saved as GateGainFitted.inc in the
# output folder (GATE_OUT), together with fit_report.txt (what was measured
# from which recording). With --write it also replaces the file in the tree
# the script lives in.
#
# It needs the simulator ADIGGainChecks built from this tree (found through
# GATE_SIM or under GATE_BUILD): the timing numbers are adjusted until the
# gain computer itself, run on the key signal, comes as close as it can to the
# recorded gain. The simulator gets every fitted number on its command line,
# so the result does not depend on the numbers compiled into it.
#
# Everything is deterministic: no random numbers, fixed starting points.
# Naming styles (cla duck) fits only those, for trying things out; the file is
# then not complete and is not written into the tree.
import glob
import hashlib
import os
import subprocess
import sys
import zlib
from concurrent.futures import ThreadPoolExecutor

import numpy as np
from scipy.optimize import least_squares, minimize

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gpack  # noqa: E402

RATE = 48000
ATT_GRID = [0, 0.1, 0.3, 1, 3, 10, 30, 100, 300, 1000]
REL_GRID = [0, 3, 10, 30, 100, 300, 1000, 2500, 5000]
HOLD_GRID = [0, 2, 10, 20, 50, 100, 250]
STYLES = ["cla", "duck"]
GATES = ("cla", "cle", "voc", "gui")
STYLE_NUM = {"cla": 0, "cle": 1, "voc": 2, "gui": 3, "upw": 4, "duck": 5}
NAMES = {"cla": "Classic", "cle": "Clean", "voc": "Vocal", "gui": "Guitar", "upw": "Upward", "duck": "Ducking"}
THR = -30.0   # the pack's base Threshold
UTHR = -20.0  # the pack's base Threshold (Upward)
KNEE_MAX_SLOPE = 99.0  # the Ratio control ends at 100:1
SIM = None
JOBS = 7

report = []


def say(*a):
    line = " ".join(str(x) for x in a)
    report.append(line)
    print(line, flush=True)


def num(x):
    if x == int(x) and abs(x) < 1e6:
        return "%d" % int(x)
    return "%s" % float("%.6g" % x)


def gain_db(setting, key="tstep"):
    rec = gpack.recording(RATE, setting, "probe_quad__key-" + key)
    return gpack.db(gpack.probe_gain(rec))


def present(style, g):
    """The gain as 'amount of signal present': rises when the key gets loud."""
    return -g if style == "duck" else g


def seg_of(key, kind, level):
    for s in gpack.segments()[str(RATE)][key]["segments"]:
        if s["kind"] == kind and abs(s.get("level_dbfs", 99) - level) < 0.01:
            return s
    raise SystemExit("segment not found")


# ---------------------------------------------------------------- the simulator

def find_sim():
    p = os.environ.get("GATE_SIM")
    if p and os.path.exists(p):
        return p
    b = os.environ.get("GATE_BUILD")
    if b:
        for root, dirs, files in sorted(os.walk(b)):
            dirs.sort()
            for f in sorted(files):
                if f.lower() == "adiggainchecks.exe" or f == "ADIGGainChecks":
                    return os.path.join(root, f)
    return None


def work_dir():
    p = os.environ.get("GATE_WORK") or os.path.join(gpack.out_dir(), "work")
    os.makedirs(p, exist_ok=True)
    return p


def fit_args(style, f):
    return ["style=%d" % STYLE_NUM[style], "thr=%g" % THR, "uthr=%g" % UTHR,
            "f.detRise=%.9g" % f["det_rise"], "f.detFall=%.9g" % f["det_fall"], "f.trim=%.9g" % f["trim"],
            "f.offset=%.9g" % f["offset"], "f.hyst=%.9g" % f["hyst"], "f.lift=%.9g" % f["lift"], "f.kneeGain=%.9g" % f["knee_gain"],
            "f.kneeMax=%.9g" % KNEE_MAX_SLOPE, "f.kneeLead=%.9g" % f["knee_lead"], "f.weightGain=%.9g" % f["weight_gain"], "f.weightHz=%.9g" % f["weight_hz"],
            "f.linear=%d" % f["linear"], "f.midiLevel=0"]


def sim_tone(freq, args):
    out = subprocess.check_output([SIM, "tone", str(RATE), "%.9g" % freq, "-30", "0.3"] + args)
    return float(out.decode("ascii").strip())


def write_key(tag, key):
    key.astype(np.float32).tofile(os.path.join(work_dir(), "key_%s.f32" % tag))


def sim_key(tag, args):
    w = work_dir()
    gf = os.path.join(w, "gain_%s.f32" % tag)
    subprocess.check_call([SIM, "sim", str(RATE), os.path.join(w, "key_%s.f32" % tag), gf] + args)
    return np.fromfile(gf, dtype=np.float32).astype(np.float64)


def nelder(fun, x0, steps, maxfev):
    simplex = [np.array(x0, dtype=np.float64)]
    for i in range(len(x0)):
        v = np.array(x0, dtype=np.float64)
        v[i] += steps[i]
        simplex.append(v)
    r = minimize(fun, x0, method="Nelder-Mead",
                 options={"initial_simplex": np.array(simplex), "maxfev": maxfev, "xatol": 1e-5, "fatol": 1e-10})
    return r.x, r.fun


# ---------------------------------------------------------------- static law

def fit_static(style):
    """offset, under-read of a 1 kHz tone, knee gain, the level at which an open gate lets go."""
    out = {"knee_gain": 1.0e9, "hyst": 0.0, "lift": 0.0, "knee_lead": 0.0}
    on0 = seg_of("tstep", "on", 0)
    bed_at = on0["start"] - 3000
    if style in GATES:
        # Two steady readings on the slope of the law, gain = offset + m * (level - under - thr):
        # the bed (1 kHz at -50 dBFS) at 2:1, and the level steps at -34 and -32 dBFS at the base
        # ratio 10:1 (0.4 s each, read at their end).
        g2 = np.median(gain_db(style + "_rat2_rng100_att0_expon_scext")[bed_at:bed_at + 2000])
        gs = gain_db(style + "_expon_scext", "steps1k")
        unders, offs = [], []
        for s in gpack.segments()[str(RATE)]["steps1k"]["segments"]:
            if s["kind"] == "level_step_up" and s["level_dbfs"] in (-34, -32):
                g10 = np.median(gs[s["start"] + s["length"] - 2000:s["start"] + s["length"] - 100])
                d = s["level_dbfs"] - THR
                # g2 = off - 20 - u ; g10 = off + 9 * (d - u)
                u = (g2 + 20.0 + 9.0 * d - g10) / 8.0
                unders.append(u)
                offs.append(g2 + 20.0 + u)
        under, off = float(np.mean(unders)), float(np.mean(offs))
        out["under"] = under
        out["offset"] = off
        # The closed gate: the lowest level steps of the same recording (Range 50 dB).
        low = [np.median(gs[s["start"] + s["length"] - 2000:s["start"] + s["length"] - 100])
               for s in gpack.segments()[str(RATE)]["steps1k"]["segments"] if s["kind"] == "level_step_up" and s["level_dbfs"] <= -60]
        out["lift"] = max(0.0, 50.0 + float(np.median(low)))
        say(style, "closed gate at Range 50: %.4f dB -> %.4f dB above -Range" % (float(np.median(low)), out["lift"]))
        say(style, "static: bed gain at 2:1 %.4f, steps at 10:1 -> offset %.4f dB (%s), a 1 kHz tone reads %.4f dB under its peak (%s)" % (g2, off, " ".join("%.4f" % v for v in offs), under, " ".join("%.4f" % v for v in unders)))
        # Knee: the bed with knee 12 at 2:1 lies on the straight part below the bend.
        gk = np.median(gain_db(style + "_rat2_rng20_knee12_expon_scext")[bed_at:bed_at + 2000])
        d = 20.0 + under
        steep = (off - gk) / (d - 6.0)
        if steep > 1.0005:
            out["knee_gain"] = 12.0 / (steep - 1.0)
        say(style, "knee: bed gain at 2:1 knee 12 %.4f -> slope there %.4f, knee gain %.2f" % (gk, steep, out["knee_gain"]))
        # Hysteresis: the level at which the open gate lets go on a falling level ramp, read at
        # two speeds (6 and 3 dB/s) and taken to a ramp that stands still.
        def let_go(key, kind):
            g = gain_db(style + "_expon_scext", key)
            dn = [s for s in gpack.segments()[str(RATE)][key]["segments"] if s["kind"] == kind][0]
            a = g[dn["start"]:dn["start"] + dn["length"]]
            return dn["start_dbfs"] + dn["db_per_second"] * int(np.argmax(a < -0.05)) / RATE
        l6, l3 = let_go("ramp1k", "level_ramp_down"), let_go("hyst", "slow_ramp_down")
        lvl = 2.0 * l3 - l6
        out["hyst"] = max(0.0, THR - (lvl - under))
        say(style, "falling ramps: gain leaves 0 dB at %.4f dBFS (6 dB/s) and %.4f dBFS (3 dB/s) -> at rest %.4f dBFS, %.4f dB below the threshold" % (l6, l3, lvl, out["hyst"]))
    elif style == "upw":
        # steps of the base setting (threshold -20, ratio 1.5): gain = c + 0.5 * (L - thr)
        g = gain_db("upw_expon_scext", "steps1k")
        pts = []
        for s in gpack.segments()[str(RATE)]["steps1k"]["segments"]:
            if s["kind"] == "level_step_up" and -14 <= s["level_dbfs"] <= -4:
                pts.append((s["level_dbfs"], np.median(g[s["start"] + s["length"] - 4000:s["start"] + s["length"] - 200])))
        L = np.array([p[0] for p in pts])
        G = np.array([p[1] for p in pts])
        slope, icpt = np.polyfit(L, G, 1)
        out["under"] = None  # filled from the detector
        out["c_at_thr"] = icpt + slope * UTHR
        out["slope"] = slope
        say(style, "static: steps -14..-4 dBFS give slope %.4f (ratio 1.5), gain at the threshold %.4f dB" % (slope, out["c_at_thr"]))
        # Knee: where the bend starts. At ratio 3:1 with Knee 12 a key right at the threshold
        # (-20 dBFS) is raised by m * (lead * 12 - under)^2 / (2 * 12), m = 2 (under-read is small
        # and is taken as Classic's when the offset is worked out; here it is left out).
        s = seg_of("tstep", "on", -20)
        gk = np.median(gain_db("upw_urat3_knee12_expon_scext")[s["start"] + s["length"] - 4000:s["start"] + s["length"] - 200])
        out["knee_gain_at_thr"] = float(gk)
    else:  # duck
        # The on-section at -27 dBFS at two slopes: reduction = off + m * (-27 - under - thr).
        s = seg_of("tstep", "on", -27)
        a, b = s["start"] + s["length"] - 4000, s["start"] + s["length"] - 200
        r2 = np.median(-gain_db("duck_rat2_rng100_att0_expon_scext")[a:b])
        r4 = np.median(-gain_db("duck_rat4_rng100_expon_scext")[a:b])
        under = 3.0 - (r4 - r2) / 2.0
        out["under"] = under
        out["offset"] = r2 - (3.0 - under)
        say(style, "static: reduction at -27 dBFS %.4f at 2:1, %.4f at 4:1 -> offset %.4f dB, a 1 kHz tone reads %.4f dB under its peak" % (r2, r4, out["offset"], under))
    return out


def fit_midi_level(duck):
    """The level a held MIDI note stands for: Ducking at Threshold 0 dB, ratio 10, a note held
    while the audio is far below the threshold. reduction = offset + 9 * (level + trim - 0)."""
    import json
    row = gpack.find_row(RATE, "duck_thr0_uthr0_notes", "probe_quad")
    ev = json.loads(row["events"])
    on = [e for e in ev if "noteOn" in e][0]["appliedBeforeBlockStartingAt"]
    off = [e for e in ev if "noteOff" in e][0]["appliedBeforeBlockStartingAt"]
    rec = gpack.recording(RATE, "duck_thr0_uthr0_notes", "probe_quad")  # events count from the first sample
    red = -np.median(gpack.db(gpack.probe_gain(rec))[on + 24000:off - 2400])
    level = (red - duck["offset"]) / 9.0 - duck["trim"]
    say("midi: Ducking at threshold 0 dB shows %.4f dB of reduction while a note is held -> a note stands for a level of %.4f dBFS" % (red, level))
    return level


# ---------------------------------------------------------------- detector

def measured_under_reads(style, st):
    """How far tones of other frequencies read below their peak: from the level ramps at the
    base setting (ratio 10), where the gain on the slope is offset + 9 * (level - threshold)."""
    files = [p for p in glob.glob(os.path.join(gpack.pack_dir(), "recordings", str(RATE), style + "_base", "rampq_f*.wav"))
             if "__" not in os.path.basename(p)]  # first runs only
    files.sort(key=lambda p: float(os.path.basename(p)[7:-4]))
    files.append(os.path.join(os.path.dirname(files[0]) if files else "", "rampq.wav"))  # the 1 kHz ramp, last
    out = []
    for p in files:
        name = os.path.basename(p)[:-4]
        freq = 1000.0 if name == "rampq" else float(name[7:])
        if freq < 450.0 or not os.path.exists(p):
            continue  # the ramp moves too far within one period down there
        x = gpack.signal(RATE, name)[:, 0].astype(np.float64)
        y = gpack.recording(RATE, style + "_base", name)[:len(x), 0].astype(np.float64)
        ok = np.abs(x) > 1e-4
        g = np.full(len(x), np.nan)
        g[ok] = y[ok] / x[ok]
        gd = 20 * np.log10(np.maximum(np.abs(g), 1e-9))
        segs = gpack.segments()[str(RATE)]
        seg = segs[name]["segments"] if name in segs else segs["rampq"]["segments"]
        up = [s for s in seg if s["kind"] == "level_ramp_up"][0]
        lev = up["start_dbfs"] + up["db_per_second"] * np.arange(up["length"]) / RATE
        gg = gd[up["start"]:up["start"] + up["length"]]
        vals = []
        for target in (-40.0, -25.0, -10.0):
            idx = np.where((gg[:-1] < target) & np.isfinite(gg[:-1]))[0]
            if len(idx):
                vals.append(lev[idx.max()] - (THR + (target - st["offset"]) / 9.0))
        if len(vals) == 3 and max(vals) - min(vals) < 0.05:
            out.append((freq, float(np.median(vals))))
    # The gain lags the ramp a little (the opening takes time). The 1 kHz ramp shows by how
    # much: its reading should be the steady under-read of 1 kHz. Take that lag off all.
    if out and out[-1][0] == 1000.0:
        lag = out[-1][1] - st["under"]
        out = [(f, v - lag) for f, v in out[:-1]]
    else:
        out = []
    return out


def detector_fall(style):
    """How fast the detected level falls: how much later the closing starts after the 0 dBFS
    section than after the -10 dBFS section (the level has further to fall to the threshold)."""
    g = gain_db("%s_rat4_rng100_expon_scext" % style)
    bed = 10.0 ** (-50.0 / 20.0)
    t = []
    for level in (-10, 0):
        s = seg_of("tstep", "on", level)
        en = s["start"] + s["length"]
        top = np.median(g[en - 3000:en - 100])
        bottom = np.median(g[s["start"] - 3000:s["start"] - 100])
        a = g[en:en + 60000]
        t.append(int(np.argmax(a < top + 0.05 * (bottom - top))))
    tau = (t[1] - t[0]) / np.log((1.0 - bed) / (10.0 ** -0.5 - bed))
    tau_ms = max(0.05, tau * 1000.0 / RATE)
    say(style, "detector fall: closing starts %d samples later from 0 dBFS than from -10 dBFS -> %.4f ms" % (t[1] - t[0], tau_ms))
    return tau_ms


# For readings of a steady tone the timing is made immediate, so that the reading has settled
# and none of the timing numbers compiled into the simulator can matter.
SETTLED = ["att=0", "rel=0", "hold=0", "f.attDelay=0", "f.attTau=0.0001", "f.attOver=0", "f.levelRise=0", "f.attTau2=0",
           "f.window=2", "f.tauA=1", "f.tauB=1", "f.tauS=1", "f.zone=0", "f.midiLevel=0", "f.kneeMax=99", "f.kneeLead=0"]


def tone_model(style, data, extra):
    base = ["style=%d" % STYLE_NUM[style], "thr=0", "rat=2", "rng=100", "f.trim=0", "f.offset=0", "f.hyst=0",
            "f.lift=0", "f.kneeGain=1e9", "f.linear=0"] + SETTLED + extra
    with ThreadPoolExecutor(max_workers=JOBS) as ex:
        g = list(ex.map(lambda fv: sim_tone(fv[0], base), data))
    return np.array([-30.0 - v for v in g])  # the under-read: gain = 0 + 1 * (-30 - under - 0)


def fit_detector(style, st, fall, cla):
    """Rise of the follower, or (where the level depends strongly on frequency) the weighting."""
    out = {"det_rise": cla["det_rise"] if cla else 0.03, "weight_gain": 0.0, "weight_hz": 0.0}
    data = measured_under_reads(style, st)
    if len(data) < 8:
        say(style, "detector: too few usable tones; rise %.5f ms is kept" % out["det_rise"])
        return out
    meas = np.array([v for _, v in data])
    spread = float(meas.max() - meas.min())
    if spread > 3.0:
        # a weighting: more than any follower can explain
        def cost(x):
            e = tone_model(style, data, ["f.detRise=%.9g" % out["det_rise"], "f.detFall=%.9g" % fall,
                                         "f.weightHz=%.9g" % np.exp(x[0]), "f.weightGain=%.9g" % abs(x[1])]) - meas
            return float(np.mean(e * e))
        x, c = nelder(cost, [np.log(5000.0), min(40.0, spread)], [0.2, 2.0], 160)
        out["weight_hz"], out["weight_gain"] = float(np.exp(x[0])), float(abs(x[1]))
        say(style, "detector: the level depends on frequency by %.1f dB -> weighting %.2f dB above %.1f Hz; rms %.3f dB over %d tones" % (spread, out["weight_gain"], out["weight_hz"], np.sqrt(c), len(data)))
        return out

    def cost1(x):
        e = tone_model(style, data, ["f.detRise=%.9g" % np.exp(x[0]), "f.detFall=%.9g" % fall]) - meas
        return float(np.mean(e * e))
    x, c = nelder(cost1, [np.log(0.03)], [0.3], 60)
    out["det_rise"] = float(np.exp(x[0]))
    m = tone_model(style, data, ["f.detRise=%.9g" % out["det_rise"], "f.detFall=%.9g" % fall])
    say(style, "detector: rise %.5f ms (fall %.4f ms); rms %.4f dB over %d tones (Hz:measured/model):" % (out["det_rise"], fall, np.sqrt(c), len(data)),
        " ".join("%g:%.3f/%.3f" % (f, a, b) for (f, a), b in zip(data, m)))
    return out


def model_under_1k(style, f):
    det = ["f.trim=0", "f.offset=0", "f.hyst=0", "f.lift=0", "f.kneeGain=1e9", "f.linear=0", "f.detRise=%.9g" % f["det_rise"],
           "f.detFall=%.9g" % f["det_fall"], "f.weightGain=%.9g" % f["weight_gain"], "f.weightHz=%.9g" % f["weight_hz"]] + SETTLED
    if style == "upw":
        return 30.0 - sim_tone(1000.0, ["style=4", "uthr=-60", "urat=2", "rng=100"] + det)   # gain = (-30 - under) + 60
    if style == "duck":
        return 30.0 + sim_tone(1000.0, ["style=5", "thr=-60", "rat=2", "rng=100"] + det)     # gain = -((-30 - under) + 60)
    return -30.0 - sim_tone(1000.0, ["style=%d" % STYLE_NUM[style], "thr=0", "rat=2", "rng=100"] + det)


# ---------------------------------------------------------------- timing: starting values from closed formulas

def attack_start(style, setting, plateau):
    g = present(style, gain_db(setting))
    s = seg_of("tstep", "on", 0)
    st = s["start"]
    y0 = np.median(g[st - 3000:st - 100])
    n = 23000
    y = g[st:st + n]
    span = plateau - y0
    if abs(span) < 1e-6:
        return 0.0, 0.01
    z = (y - y0) / span
    reach = int(np.argmax(z >= 1.0 - 1e-5)) if (z >= 1.0 - 1e-5).any() else n
    if reach <= 1:
        return 0.0, 1.0e-4
    m = min(n, max(8, int(reach * 1.5)))
    t = np.arange(m, dtype=np.float64)
    zz = z[:m]

    def model(p):
        u = np.maximum(t - p[0], 0.0)
        return np.minimum(1.0, (1.0 + p[2]) * (1.0 - np.exp(-u / p[1])))

    best = None
    for tau0 in (reach / 3.0, reach * 2.0):
        r = least_squares(lambda p: model(p) - zz, [0.0, tau0, 0.1], bounds=([0.0, 1e-3, 0.0], [max(1.0, reach), 1e7, 5.0]))
        if best is None or r.cost < best.cost:
            best = r
    return best.x[0] * 1000.0 / RATE, best.x[1] * 1000.0 / RATE


def two_pole(t, d, t1, t2):
    u = np.maximum(t - d, 0.0)
    if abs(t1 - t2) < 1e-6 * t2:
        t2 = t1 * 1.000001
    return 1.0 - (t2 * np.exp(-u / t2) - t1 * np.exp(-u / t1)) / (t2 - t1)


def release_start(style, setting):
    g = present(style, gain_db(setting))
    s = seg_of("tstep", "on", 0)
    en = s["start"] + s["length"]
    top = np.median(g[en - 3000:en - 100])
    bottom = np.median(g[s["start"] - 3000:s["start"] - 100])
    n, step = 71000, 8
    y = (g[en:en + n:step] - top) / (bottom - top)
    t = np.arange(len(y), dtype=np.float64) * step
    first = float(np.argmax(y > 0.002)) * step
    half = float(np.argmax(y > 0.5)) * step if (y > 0.5).any() else n
    width = max(50.0, half - first)
    r = least_squares(lambda p: two_pole(t, *p) - y, [max(0.0, first - 0.1 * width), 0.3 * width, 1.2 * width],
                      bounds=([0.0, 1.0, 1.0], [n, 1e7, 1e7]))
    t1, t2 = sorted(r.x[1:])
    return t1 * 1000.0 / RATE, t2 * 1000.0 / RATE


# ---------------------------------------------------------------- timing: by simulation

def series(style):
    """The probe series used for the timing of a style: (stem, simulator arguments)."""
    if style == "upw":
        return [("upw_urat3", ["urat=3", "rng=50"])]
    return [("%s_rat4_rng100" % style, ["rat=4", "rng=100"]), ("%s_rat2_rng100" % style, ["rat=2", "rng=100"])]


def series_setting(stem, what, value):
    """(setting name, attack of that recording) for control `what` at `value` in the series `stem`."""
    base_named = {"att": 1, "rel": 100, "hold": 2}[what]
    if value == base_named:
        if stem.endswith("rat2_rng100"):
            return stem + "_att0_expon_scext", 0.0   # this series has no recording at the plain base
        return stem + "_expon_scext", 1.0
    return "%s_%s%s_expon_scext" % (stem, what, num(value)), 1.0


# Limits for the timing numbers. A search that runs away to an absurd value (a pole of hours
# that aims a hundred dB past its target, a time constant that no longer matters because its
# zone has shrunk to nothing) would still fit its one recording, but the gain computer draws
# straight lines between neighbouring control values, so every number has to stay sensible.
MAX_TAU_MS = 20000.0
MAX_OVER_DB = 12.0
MAX_WINDOW_MS = 500.0
MAX_ZONE_DB = 40.0


def tau_of(x):
    return float(min(MAX_TAU_MS, np.exp(min(x, 50.0))))


def timing_job(job):
    style, f, kind, value, start = job
    s = seg_of("tstep", "on", 0)
    # the opening at long Attack times needs the whole file: a new instance starts fully
    # closed and creeps up to the gain of the bed
    if kind == "att":
        lead = s["start"] if value >= 30 else 14400
    else:
        lead = 4800 - s["length"]  # the closing: start 0.1 s before the section ends, the gate opens at once
    cut0 = s["start"] - lead
    key = gpack.signal(RATE, "tstep")[cut0:, 0]
    on_at, off_at = lead, lead + s["length"]
    sign = -1.0 if style == "duck" else 1.0
    # a name of its own for the files of this job (jobs run side by side)
    tag = "%s_%s_%s_%d_%08x" % (style, kind, num(value), f["linear"], zlib.crc32(repr(tuple(float(v) for v in start)).encode("ascii")))
    write_key(tag, key)
    sets = []
    for stem, sargs in series(style):
        if kind == "att" and stem.endswith("rat2_rng100"):
            continue  # one series is enough for the opening
        setting, att = series_setting(stem, kind, value)
        ref = present(style, gain_db(setting))[cut0:cut0 + len(key)]
        sets.append((setting, sargs, att, ref))
    common = fit_args(style, f)
    if kind == "att":
        lo, hi, step = on_at - 50, off_at - 500, 1
        fixed = ["rel=100", "hold=2", "f.window=2", "f.tauA=50", "f.tauB=40", "f.tauS=50", "f.zone=0"]  # the closing does not matter here
        names = ["attDelay", "attTau", "attOver", "levelRise", "attTau2"]
        if len(start) == 2:      # delay, pole, how far past the top; the level rises at once
            x0 = [start[0], np.log(max(start[1], 1e-4)), 0.0]
            steps = [0.02 + 0.2 * start[0], 0.3, 1.0]

            def unpack(x):
                return abs(x[0]), tau_of(x[1]), min(MAX_OVER_DB, abs(x[2])), 0.0, 0.0
        elif len(start) == 4:    # the same with a slow rise of the detected level
            x0 = [start[0], np.log(max(start[1], 1e-4)), start[2], np.log(max(start[3], 1e-4))]
            steps = [0.02 + 0.2 * start[0], 0.4, 1.0, 0.4]

            def unpack(x):
                return abs(x[0]), tau_of(x[1]), min(MAX_OVER_DB, abs(x[2])), tau_of(x[3]), 0.0
        else:                    # or with a second pole on the way up
            x0 = [start[0], np.log(max(start[1], 1e-4)), start[2], np.log(max(start[4], 1e-4))]
            steps = [0.02 + 0.2 * start[0], 0.4, 1.0, 0.4]

            def unpack(x):
                return abs(x[0]), tau_of(x[1]), min(MAX_OVER_DB, abs(x[2])), 0.0, tau_of(x[3])
    else:
        lo, hi, step = off_at - 200, len(key), 4
        a = f["att_base"]
        fixed = ["rel=%g" % (value if kind == "rel" else 100), "hold=%g" % (value if kind == "hold" else 2),
                 "f.attDelay=%.9g" % a[0], "f.attTau=%.9g" % a[1], "f.attOver=%.9g" % a[2], "f.levelRise=%.9g" % a[3],
                 "f.attTau2=%.9g" % a[4]]
        names = ["window", "tauA", "tauB", "tauS", "zone", "detFall"]
        x0 = [start[0], np.log(max(start[1], 1e-3)), np.log(max(start[2], 1e-3)), np.log(max(start[3], 1e-3)), start[4]]
        steps = [0.5 + 0.2 * abs(start[0]), 0.3, 0.3, 0.4, 1.0]
        if len(start) == 5:      # the detector's fall as measured

            def unpack(x):
                return min(MAX_WINDOW_MS, abs(x[0])), tau_of(x[1]), tau_of(x[2]), tau_of(x[3]), min(MAX_ZONE_DB, abs(x[4])), f["det_fall"]
        else:                    # with a factor on the detector's fall
            x0.append(np.log(start[5]))
            steps.append(0.2)

            def unpack(x):
                return (min(MAX_WINDOW_MS, abs(x[0])), tau_of(x[1]), tau_of(x[2]), tau_of(x[3]), min(MAX_ZONE_DB, abs(x[4])),
                        f["det_fall"] * float(np.exp(min(1.4, max(-1.4, x[5])))))

    pick = np.arange(lo, hi, step)

    def cost(x):
        vals = unpack(x)
        total, count = 0.0, 0
        for setting, sargs, att, ref in sets:
            args = common + sargs + fixed + ["f.%s=%.9g" % (n, v) for n, v in zip(names, vals)]
            args += ["att=%g" % (value if kind == "att" else att)]
            g = sign * gpack.db(sim_key(tag, args))[pick]
            e = np.clip(g - ref[pick], -60.0, 60.0)
            total += float(np.sum(e * e))
            count += len(e)
        return total / count

    x, c = nelder(cost, x0, steps, 260 if kind == "att" else 420)
    if kind == "att" and len(start) == 2:
        # the same without any delay (a delay is counted in whole samples, so the search
        # cannot reach "none" by itself)
        x2, c2 = nelder(lambda y: cost([0.0, y[0], y[1]]), [x0[1], 0.0], [0.3, 1.0], 200)
        if c2 <= c:
            x, c = [0.0, x2[0], x2[1]], c2
    vals = unpack(x)
    if kind != "att":
        vals = vals[:5] + (vals[5] / f["det_fall"],)
    return kind, value, vals, float(np.sqrt(c)), ", ".join(t[0] for t in sets)


def choose_domain(style, f):
    """dB or linear factor for the timing: whichever lets the opening at Attack 100 ms fit better
    (a slow opening shows the curve's shape best)."""
    stem = series(style)[0][0]
    g = present(style, gain_db(stem + "_expon_scext"))
    s = seg_of("tstep", "on", 0)
    plateau = np.median(g[s["start"] + 20000:s["start"] + 23000])
    d, tau = attack_start(style, series_setting(stem, "att", 100)[0], plateau)

    def trial(linear):
        ff = dict(f)
        ff["linear"] = linear
        errs = [timing_job((style, ff, "att", 100, (d, tau)))[3]]
        for st in ((0.0, 0.3 * tau, 0.0, 3.0 * tau), (0.0, 0.1 * tau, 0.0, 10.0 * tau), (0.0, 0.7 * tau, 0.0, 0.0, 0.7 * tau)):
            errs.append(timing_job((style, ff, "att", 100, st))[3])
        return min(errs)

    with ThreadPoolExecutor(max_workers=2) as ex:
        score = dict(zip((0, 1), ex.map(trial, (0, 1))))
    f["linear"] = 1 if score[1] < score[0] else 0
    say(style, "timing in dB fits the opening at Attack 100 ms with rms %.4f dB, as a linear factor with %.4f dB -> %s" % (score[0], score[1], "linear" if f["linear"] else "dB"))


def run_jobs(jobs):
    seen, unique = set(), []
    for j in jobs:  # the same job twice would use the same files
        key = (j[0], j[2], j[3], j[1]["linear"], tuple(float(v) for v in j[4]))
        if key not in seen:
            seen.add(key)
            unique.append(j)
    with ThreadPoolExecutor(max_workers=JOBS) as ex:
        return list(ex.map(timing_job, unique))


def fit_timing(style, f):
    choose_domain(style, f)
    stem = series(style)[0][0]
    base = stem + "_expon_scext"
    g = present(style, gain_db(base))
    s = seg_of("tstep", "on", 0)
    plateau = np.median(g[s["start"] + 20000:s["start"] + 23000])

    # Opening. First with the level rising at once; where that leaves more than 0.03 dB,
    # also with a slow rise of the detected level, kept if it is clearly better.
    starts = {a: attack_start(style, series_setting(stem, "att", a)[0], plateau) for a in ATT_GRID}
    best = {r[1]: r for r in run_jobs([(style, f, "att", a, starts[a]) for a in ATT_GRID])}
    poor = [a for a in ATT_GRID if best[a][3] > 0.03]
    jobs = []
    for a in poor:
        tau = max(best[a][2][1], 0.02)
        for st in ((0.0, 0.3 * tau, 0.0, 3.0 * tau), (0.0, 0.1 * tau, 0.0, 10.0 * tau), (0.0, tau, 0.0, 0.3 * tau),
                   (0.0, tau, 0.0, 0.0, 0.3 * tau), (0.0, 0.7 * tau, 0.0, 0.0, 0.7 * tau)):
            jobs.append((style, f, "att", a, st))
    for r in run_jobs(jobs):
        if r[3] < 0.8 * best[r[1]][3]:
            best[r[1]] = r
    # Third try where the fit is still poor: a start on the straight line through the answers
    # of the two nearest smaller Attack values that fit well (several of the laws found are
    # straight lines in the control value).
    for third_pass in range(4):  # a value fitted in one pass can be a neighbour in the next
        jobs = []
        for i, a in enumerate(ATT_GRID):
            if best[a][3] > 0.03:
                good = [b for b in ATT_GRID[:i] if best[b][3] <= 0.03 and b > 0]
                if len(good) >= 2:
                    a1, a2 = good[-2], good[-1]
                    v1, v2 = best[a1][2], best[a2][2]
                    line = tuple(max(0.0, v1[k] + (v2[k] - v1[k]) * (a - a1) / (a2 - a1)) for k in range(5))
                    if line[3] > 1e-6:
                        jobs.append((style, f, "att", a, line[:4]))
                    elif line[4] > 1e-6:
                        jobs.append((style, f, "att", a, line))
        improved = False
        for r in run_jobs(jobs):
            if r[3] < 0.8 * best[r[1]][3]:
                best[r[1]] = r
                improved = True
        if not improved:
            break
    # One structure per style: if the slow level rise fits well at two or more Attack values,
    # it is tried at all the others too, started on the straight line through the two nearest
    # values that have it, and kept where it fits to 0.03 dB or better than what was there.
    # (A fit to one key level can look good without the slow rise and still be wrong at other
    # levels: with the rise, a louder key opens the gate sooner.)
    for fourth_pass in range(3):
        have = [a for a in ATT_GRID if best[a][2][3] > 1e-6 and best[a][3] <= 0.03]
        if len(have) < 2:
            break
        jobs = []
        for a in ATT_GRID:
            if best[a][2][3] > 1e-6 and best[a][3] <= 0.03:
                continue
            near = sorted(have, key=lambda b: abs(np.sqrt(b) - np.sqrt(a)))[:2]
            a1, a2 = min(near), max(near)
            v1, v2 = best[a1][2], best[a2][2]
            line = tuple(max(0.0, v1[k] + (v2[k] - v1[k]) * (a - a1) / (a2 - a1)) for k in range(4))
            if line[3] > 1e-6 and line[1] > 1e-6:
                jobs.append((style, f, "att", a, line))
        changed = False
        for r in run_jobs(jobs):
            if r[3] <= 0.03 or r[3] < best[r[1]][3]:
                best[r[1]] = r
                changed = True
        if not changed:
            break
    for a in ATT_GRID:
        kind, value, vals, err, used = best[a]
        say(style, "attack %s ms: delay %.4f ms, pole %.5f ms, top %.3f dB above the offset, level rise %.4f ms, second pole %.4f ms; rms %.4f dB (%s)" % (num(value), vals[0], vals[1], vals[2], vals[3], vals[4], err, used))
    f["att"] = [best[a][2] for a in ATT_GRID]
    f["att_base"] = best[1][2]

    # Closing: along Release, then along Hold.
    jobs = []
    for r in REL_GRID:
        t1, t2 = release_start(style, series_setting(stem, "rel", r)[0])
        jobs.append((style, f, "rel", r, (2.0, t1, t2, 2.5 * t1, 3.0)))
    for h in HOLD_GRID:
        t1, t2 = release_start(style, series_setting(stem, "hold", h)[0])
        jobs.append((style, f, "hold", h, (1.0 + 0.5 * h, t1, t2, 2.5 * t1, 3.0)))
    best = {(r[0], r[1]): r for r in run_jobs(jobs)}

    def retry(starts2, gain_needed=1.0):
        for r in run_jobs([(style, f, kind, value, st) for (kind, value), st in starts2]):
            if r[3] < gain_needed * best[(r[0], r[1])][3]:
                best[(r[0], r[1])] = r

    # Second tries where the first is poor: the two poles the other way round, and a start
    # half-way between the answers of the neighbouring control values.
    retry([((k, v), (b[2][0], b[2][2], b[2][1], 2.5 * b[2][2], 3.0)) for (k, v), b in sorted(best.items()) if b[3] > 0.05])
    starts2 = []
    for kind, grid in (("rel", REL_GRID), ("hold", HOLD_GRID)):
        for i, v in enumerate(grid):
            if best[(kind, v)][3] > 0.03 and 0 < i < len(grid) - 1:
                a, b = best[(kind, grid[i - 1])][2], best[(kind, grid[i + 1])][2]
                starts2.append(((kind, v), (0.5 * (a[0] + b[0]), np.sqrt(a[1] * b[1]), np.sqrt(a[2] * b[2]), np.sqrt(a[3] * b[3]), 0.5 * (a[4] + b[4]))))
    retry(starts2)
    # Along Hold, where more than 0.05 dB is left: let Hold also stretch the detector's fall;
    # kept if it is clearly better.
    starts2 = []
    for h in HOLD_GRID:
        b = best[("hold", h)]
        if b[3] > 0.05:
            starts2.append((("hold", h), b[2][:5] + (1.0,)))
            starts2.append((("hold", h), b[2][:5] + (1.1 + 0.003 * h,)))
    retry(starts2, 0.7)
    rel, hold = {}, {}
    for (kind, value), r in sorted(best.items()):
        vals, err, used = r[2], r[3], r[4]
        if vals[4] < 0.01:  # a slow zone of no width: its time constant means nothing; use the fast one
            vals = vals[:3] + (vals[1], 0.0) + vals[5:]
        (rel if kind == "rel" else hold)[value] = vals
    for kind, grid, table in (("release", REL_GRID, rel), ("hold", HOLD_GRID, hold)):
        for v in grid:
            vals, err, used = table[v], best[("rel" if kind == "release" else "hold", v)][3], best[("rel" if kind == "release" else "hold", v)][4]
            say(style, "%s %s ms: window %.4f ms, pole before the cut %.4f ms (slowing to %.4f ms over the last %.3f dB), pole after %.4f ms, detector fall x %.4f; rms %.4f dB (%s)" % (kind, num(v), vals[0], vals[1], vals[3], vals[4], vals[2], vals[5], err, used))
    f["rel"] = [rel[r] for r in REL_GRID]
    h2 = hold[2]
    # relative to Hold 2 ms: the window and the slow time constant as differences, the rest as factors
    f["hold"] = [(hold[h][0] - h2[0], hold[h][1] / h2[1], hold[h][2] / h2[2], hold[h][3] - h2[3],
                  hold[h][4] / h2[4] if h2[4] > 1e-6 else 1.0, hold[h][5] / h2[5]) for h in HOLD_GRID]


# ---------------------------------------------------------------- output

def arr(values):
    out = []
    for v in values:
        t = "%.7g" % v
        out.append(t + ("f" if ("." in t or "e" in t) else ".f"))
    return "{" + ", ".join(out) + "}"


def one(v):
    return arr([v])[1:-1]


def style_text(name, f):
    lines = ["    // %s" % name, "    {"]
    lines.append("        %s, %s, %s, %s, // detector: rise ms, fall ms, trim dB; a 1 kHz tone reads this far under its peak" % (one(f["det_rise"]), one(f["det_fall"]), one(f["trim"]), one(f["under"])))
    lines.append("        %s, %s, %s, %s, // weighting: dB, corner Hz; timing as a linear factor (1) or in dB (0); MIDI note level dBFS" % (one(f["weight_gain"]), one(f["weight_hz"]), one(f["linear"]), one(f["midi_level"])))
    lines.append("        %s, %s, %s, %s, %s, // offset dB, hysteresis dB, closed gate above -Range dB, knee gain, steepest slope" % (one(f["offset"]), one(f["hyst"]), one(f["lift"]), one(f["knee_gain"]), one(KNEE_MAX_SLOPE)))
    lines.append("        %s, // the bend of the knee starts this fraction of its width before the threshold" % one(f["knee_lead"]))
    for i in range(5):
        lines.append("        %s," % arr([r[i] for r in f["att"]]))
    for i in range(5):
        lines.append("        %s," % arr([r[i] for r in f["rel"]]))
    for i in range(6):
        lines.append("        %s," % arr([r[i] for r in f["hold"]]))
    lines.append("    },")
    return lines


def main():
    global SIM, JOBS
    SIM = find_sim()
    if SIM is None:
        raise SystemExit("the simulator ADIGGainChecks was not found (GATE_SIM or GATE_BUILD)")
    JOBS = int(os.environ.get("GATE_JOBS", "7"))
    only = [a for a in sys.argv[1:] if a in STYLES]
    fits = {}
    for style in STYLES:
        if only and style not in only and style != "cla":
            continue
        f = fit_static(style)
        f["linear"] = 0
        if style in GATES:
            f["det_fall"] = detector_fall(style)
            f.update(fit_detector(style, f, f["det_fall"], fits.get("cla")))
        else:
            f["det_fall"], f["det_rise"] = fits["cla"]["det_fall"], fits["cla"]["det_rise"]
            f["weight_gain"], f["weight_hz"] = 0.0, 0.0
            say(style, "detector: no recordings isolate it in this style; Classic's is used (rise %.5f ms, fall %.4f ms)" % (f["det_rise"], f["det_fall"]))
        mu = model_under_1k(style, f)
        if style == "upw":
            # Below the threshold Upward leaves the gain at exactly 0 dB, so its law has no
            # offset: what the steps show at the threshold is a level reading. gain there =
            # -slope * under-read.
            f["offset"] = 0.0
            f["under"] = -f["c_at_thr"] / f["slope"]
            say(style, "static: no offset; a 1 kHz tone reads %.4f dB under its peak" % f["under"])
            f["knee_lead"] = (np.sqrt(max(0.0, f["knee_gain_at_thr"]) * 24.0 / 2.0) + f["under"]) / 12.0
            say(style, "knee: a key at the threshold is raised by %.4f dB at 3:1 with Knee 12 -> the bend starts %.4f of the knee width before the threshold" % (f["knee_gain_at_thr"], f["knee_lead"]))
        f["trim"] = mu - f["under"]
        say(style, "detector model reads a 1 kHz tone %.4f dB under its peak -> trim %.4f dB" % (mu, f["trim"]))
        fits[style] = f
        if only and style not in only:
            continue
        fit_timing(style, f)
    midi = fit_midi_level(fits["duck"]) if "duck" in fits else 0.0
    for f in fits.values():
        f["midi_level"] = midi
    lines = ["// Written by fit/pipeline.py from the recordings (see PROVENANCE.md). Do not edit by hand.",
             "// The StyleFit of Classic and of Ducking, in this order; see GateGainFit.h."]
    for style in STYLES:
        if style in fits and "att" in fits[style]:
            lines += style_text(NAMES[style], fits[style])
    text = "\n".join(lines) + "\n"
    out = gpack.out_dir()
    with open(os.path.join(out, "GateGainFitted.inc"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)
    with open(os.path.join(out, "fit_report.txt"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write("\n".join(report) + "\n")
    print(text)
    print("sha256 of GateGainFitted.inc:", hashlib.sha256(text.encode("utf-8")).hexdigest())
    if "--write" in sys.argv and not only:
        dst = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "Source", "GateGainFitted.inc")
        with open(dst, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(text)
        print("written to Source/GateGainFitted.inc")


if __name__ == "__main__":
    main()
