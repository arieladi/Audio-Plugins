# Makes every fitted number of the Guitar style from the measurement pack and
# writes Source/GateGainGuitarFitted.inc (the style's own chain, see
# the top of Source/GateGainGuitar.cpp).
#
#   ADIG_RECORDINGS=<recordings folder> GATE_BUILD=<build folder> python pipeline.py [--write]
#   (build ADIGInterfaceChecks in that build folder first)
#
# The text of the file is printed with its SHA-256 and saved in the output
# folder (GATE_OUT) together with fit_report.txt. Run directly inside a tree,
# "--write" copies it over Source/GateGainGuitarFitted.inc.
#
# Nothing in it is random; the simulator (ADIGGainChecksGuitar) is given every
# number on its command line, so the numbers compiled into it do not matter.
#
# What is measured, in this order:
#   1. gain, falling: the time constant of the last stretch of the closing,
#      at Release 0, 10, 100 and 1000 ms;
#   2. gain, rising: the time constant of the last stretch of the opening, at
#      eight Attack values;
#   3. envelope, rising: with 1 and 2 known the gain's aim is recovered from a
#      recording; at Ratio 2:1 the aim is the detected level, and its rise
#      toward the level of a section gives the time constant per Attack;
#   4. level, falling: the time constant of the fall under way over a bed at
#      -50 dBFS and over a bed at -70 dBFS; the two give the base time
#      constant and the level at which it has doubled;
#   5. peak window and envelope fall, per Hold value: searched with the
#      simulator on the closing after the sections of `tstep`, then a straight
#      line over Hold for each;
#   6. the knee constant: searched with the simulator on four knee recordings;
#   7. the level the law sees in digital silence: searched with the simulator
#      on the start of an ordinary recording with Ratio 1.5:1 and Range 100 dB;
#   8. the values with few digits next to the measured ones, kept only if
#      they fit 35 recordings better than the measured ones do;
#   9. how long Threshold, Ratio, Range and Knee take to reach a new value
#      when moved while audio plays (the recordings changed during playback).
import concurrent.futures
import hashlib
import json
import os
import sys

import numpy as np
from scipy.optimize import linprog, minimize_scalar

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gsim  # noqa: E402
from gsim import gpack  # noqa: E402

RATE = 48000
LN10 = float(np.log(10.0))
report = []


def say(text=""):
    print(text, flush=True)
    report.append(text)


def segments(name):
    for f in ("segments.json", "segments_r2.json"):
        with open(os.path.join(gpack.pack_dir(), "signals", f), encoding="utf-8") as fh:
            d = json.load(fh)[str(RATE)]
        if name in d:
            return d[name]["segments"]
    raise SystemExit("no segments for " + name)


def sections(name):
    return [s for s in segments(name) if s["kind"] != "bed"]


def probe_db(setting, key):
    return gsim.probe_db(RATE, setting, key)


def ratio_db(setting, name):
    """Gain in dB of an ordinary recording: output / input of the left channel, read where the
    input is not near a zero crossing and carried over the samples in between."""
    y = gpack.recording(RATE, setting, name)[:, 0].astype(np.float64)
    x = gpack.signal(RATE, name)[:, 0].astype(np.float64)
    n = min(len(x), len(y))
    x, y = x[:n], y[:n]
    local = np.convolve(np.abs(x), np.ones(49) / 49.0, mode="same") * (np.pi / 2.0)  # about the tone's amplitude
    ok = np.abs(x) > 0.25 * np.maximum(local, 1e-12)
    idx = np.arange(n)
    g = 20.0 * np.log10(np.maximum(np.abs(y[ok] / x[ok]), 1e-9))
    return np.interp(idx, idx[ok], g)


def pole(ms):
    return 1.0 - np.exp(-LN10 * 1000.0 / (ms * RATE))


def aim_of(g, rise_ms, fall_ms):
    """The aim the gain followed, from the gain in dB: one pole up, one pole down."""
    d = np.diff(g, prepend=g[0])
    prev = g - d
    return np.where(d > 0, prev + d / pole(rise_ms), prev + d / pole(fall_ms))


def exact_enough(ms):
    """The style keeps a pole's factor exp(-dt / tau) in single precision (GateGainGuitar.cpp), as the
    reference's slow poles show. A measured time constant then stands for the control's own value only
    where that rounding cannot move it by more than 1 part in 10000."""
    x = LN10 * 1000.0 / (ms * RATE)
    return 0.5 * 2.0 ** -24 / x < 1.0e-4


def tail_ms(g, target):
    """Time constant x ln 10, in ms, of an exponential approach of g to `target` (per-sample ratio, median)."""
    d = np.abs(g - target)
    r = d[1:] / d[:-1]
    r = r[(r > 0) & (r < 1)]
    return float(-1000.0 * LN10 / (np.median(np.log(r)) * RATE))


# ---------------------------------------------------------------- 1. gain, falling
def gain_fall():
    say("1. Gain, falling (after the 0 dBFS section of tstep, the stretch from -42 to -49.5 dB of a 50 dB range)")
    values = {}
    for rel, setting in ((0.0, "gui_rel0_expon_scext"), (10.0, "gui_rel10_expon_scext"), (100.0, "gui_expon_scext"), (1000.0, "gui_rel1000_expon_scext")):
        g = probe_db(setting, "tstep")
        s = sections("tstep")[3]
        end = s["start"] + s["length"]
        seg = g[end:end + int(1.5 * RATE)]
        idx = np.where((seg < -42.0) & (seg > -49.5))[0]
        half = idx[len(idx) // 2:]
        values[rel] = tail_ms(seg[half[0]:half[-1] + 1], -50.0)
        say("   Release %6.0f ms: %.4f ms" % (rel, values[rel]))
    least = values[0.0]
    used = [r for r in (10.0, 100.0, 1000.0) if exact_enough(values[r])]
    say("   (Release %s: single precision moves the pole too far to count; see exact_enough)" % ", ".join("%.0f" % r for r in (10.0, 100.0, 1000.0) if r not in used))
    add = float(np.mean([values[r] - r for r in used]))
    say("   -> time constant x ln 10 = max(%.4f, Release + %.4f) ms" % (least, add))
    return least, add


# ---------------------------------------------------------------- 2. gain, rising
ATTACK_SETTINGS = ((0.0, "gui_att0_expon_scext"), (0.1, "gui_att0.1_expon_scext"), (0.3, "gui_rat2_rng100_att0.3_expon_scext"),
                   (1.0, "gui_expon_scext"), (3.0, "gui_rat2_rng100_att3_expon_scext"), (10.0, "gui_att10_expon_scext"),
                   (30.0, "gui_rat2_rng100_att30_expon_scext"), (100.0, "gui_att100_expon_scext"))


def line(xs, ys, relative=True):
    """Least squares straight line y = a + b x (relative errors when asked)."""
    xs, ys = np.asarray(xs, float), np.asarray(ys, float)
    w = 1.0 / ys if relative else np.ones_like(ys)
    A = np.stack([w, w * xs], axis=1)
    a, b = np.linalg.lstsq(A, w * ys, rcond=None)[0]
    worst = float(np.max(np.abs(a + b * xs - ys) / (ys if relative else 1.0)))
    return float(a), float(b), worst


def gain_rise():
    say("2. Gain, rising (after the start of the 0 dBFS section of tstep, the last stretch from -3 to -0.02 dB)")
    xs, ys = [], []
    for att, setting in ATTACK_SETTINGS:
        g = probe_db(setting, "tstep")
        s = sections("tstep")[3]
        seg = g[s["start"]:s["start"] + s["length"]]
        idx = np.where((seg < -0.02) & (seg > -3.0))[0]
        late = idx[int(len(idx) * 0.6):]
        v = tail_ms(seg[late[0]:late[-1] + 1], 0.0)
        say("   Attack %6.1f ms: %.4f ms" % (att, v))
        xs.append(att)
        ys.append(v)
    keep = [i for i, v in enumerate(ys) if exact_enough(v)]
    a, b, worst = line([xs[i] for i in keep], [ys[i] for i in keep])
    say("   -> time constant x ln 10 = %.4f + %.4f x Attack ms (from Attack up to %.1f ms; largest relative error %.4f)" % (a, b, xs[keep[-1]], worst))
    return a, b


# ---------------------------------------------------------------- 3. envelope, rising
LEVEL_SETTINGS = ((0.0, "gui_rat2_rng100_att0_expon_scext"), (0.1, "gui_rat2_rng100_att0.1_expon_scext"),
                  (0.3, "gui_rat2_rng100_att0.3_expon_scext"), (1.0, "gui_rat2_rng100_hold10_expon_scext"),
                  (3.0, "gui_rat2_rng100_att3_expon_scext"), (10.0, "gui_rat2_rng100_att10_expon_scext"),
                  (30.0, "gui_rat2_rng100_att30_expon_scext"), (100.0, "gui_rat2_rng100_att100_expon_scext"))


def level_of(setting, key, rise, fall_ms, att):
    """The detected level in dB from a Ratio 2:1, Range 100 dB probe recording (Threshold -30 dB)."""
    g = probe_db(setting, key)
    return -30.0 + aim_of(g, rise[0] + rise[1] * att, fall_ms)


def envelope_rise(rise, fall):
    say("3. Envelope, rising (Ratio 2:1, Range 100 dB: level = Threshold + aim; the -27 dBFS section of tstep)")
    s = sections("tstep")[0]
    top = 10.0 ** (s["level_dbfs"] / 20.0)
    xs, ys = [], []
    for att, setting in LEVEL_SETTINGS:
        level = level_of(setting, "tstep", rise, max(fall[0], 100.0 + fall[1]), att)
        seg = level[s["start"]:s["start"] + s["length"]]
        first = RATE // 4000 + 2  # after the first crest of the 1 kHz tone
        above = np.where(seg[first:] > -30.3)[0]
        last = first + (int(above[0]) if len(above) else len(seg) - first)
        n = np.arange(first, last)
        y = np.log(top - 10.0 ** (seg[first:last] / 20.0))
        slope = np.polyfit(n, y, 1)[0]
        v = float(-1000.0 * LN10 / (slope * RATE))
        say("   Attack %6.1f ms: %.4f ms (%d samples)" % (att, v, len(n)))
        xs.append(att)
        ys.append(v)
    keep = [i for i, v in enumerate(ys) if exact_enough(v)]
    a, b, worst = line([xs[i] for i in keep], [ys[i] for i in keep])
    say("   -> time constant x ln 10 = %.4f + %.4f x Attack ms (from Attack up to %.1f ms; largest relative error %.4f)" % (a, b, xs[keep[-1]], worst))
    return a, b


# ---------------------------------------------------------------- 4. level, falling
def level_fall(rise, fall):
    say("4. Level, falling: time constant of the fall under way after the 200 ms burst at the base setting")
    taus, beds = [], []
    for name in ("tburst", "tb3k"):
        g = ratio_db("gui_base", name)
        level = -30.0 + aim_of(g, rise[0] + rise[1] * 1.0, max(fall[0], 100.0 + fall[1])) / 9.0
        s = [q for q in sections(name) if q["length"] == int(0.2 * RATE)][0]
        bed = 10.0 ** (s["bed_dbfs"] / 20.0)
        end = s["start"] + s["length"]
        seg = level[end:end + RATE // 2]
        idx = np.where((seg < -30.2) & (seg > -35.3))[0]
        i0, i1 = int(idx[0]), int(idx[-1])
        lin = 10.0 ** (seg / 20.0) - bed
        tau = -(i1 - i0) * 1000.0 / RATE / np.log(lin[i1] / lin[i0])
        say("   %-7s bed %.0f dBFS: %.4f ms" % (name, s["bed_dbfs"], tau))
        taus.append(float(tau))
        beds.append(bed)
    tau0 = (taus[1] * beds[0] - taus[0] * beds[1]) / (beds[0] - beds[1])
    ref = tau0 * (beds[0] - beds[1]) / (taus[0] - taus[1])
    base_ms, ref_db = tau0 * LN10, 20.0 * np.log10(ref)
    say("   -> time constant x ln 10 = %.4f ms x (1 + envelope / ref), ref = %.4f dBFS" % (base_ms, ref_db))
    return float(base_ms), float(ref_db)


# ---------------------------------------------------------------- 5. peak window and envelope fall per Hold
HOLDS = (0.0, 10.0, 20.0, 50.0, 100.0, 250.0)


class Probe:
    def __init__(self, setting, key, tag):
        self.setting, self.key, self.tag = setting, key, tag
        self.row = gpack.find_row(RATE, setting, "probe_quad__key-" + key)
        self.args = gsim.settings_args(self.row)
        self.ref = np.maximum(probe_db(setting, key), -120.0)
        gsim.key_file(RATE, key)

    def rms(self, numbers):
        mod = np.maximum(gpack.db(gsim.run(RATE, self.key, self.args, numbers, self.tag)), -120.0)
        n = min(len(mod), len(self.ref))
        d = mod[:n] - self.ref[:n]
        return float(np.sqrt(np.mean(d * d)))


def hold_search(hold, numbers, tag):
    """The window (in samples at 48 kHz) and the envelope fall for one Hold value."""
    case = Probe("gui_rat2_rng100_hold%d_expon_scext" % int(hold), "tstep", tag)
    cache = {}

    def best_fall(n):
        if n not in cache:
            def f(v):
                m = dict(numbers)
                # the style's window is floor(ms x rate / 1000) + 1 samples
                m.update({"peakWindowBaseMs": (n - 0.5) * 1000.0 / RATE, "peakWindowPerHold": 0.0, "envFallBaseMs": v, "envFallPerHold": 0.0})
                return case.rms(m)
            r = minimize_scalar(f, bounds=(2.0, 400.0), method="bounded", options={"xatol": 1e-4})
            cache[n] = (float(r.fun), float(r.x))
        return cache[n]

    lo, hi = 1, int(0.03 * RATE)  # windows of one sample to 30 ms
    while hi - lo > 2:
        a = lo + (hi - lo) // 3
        b = hi - (hi - lo) // 3
        if best_fall(a)[0] <= best_fall(b)[0]:
            hi = b
        else:
            lo = a
    n = min(range(max(1, lo - 2), hi + 3), key=lambda q: best_fall(q)[0])
    return hold, n, best_fall(n)[1], best_fall(n)[0]


def hold_numbers(numbers):
    say("5. Peak window and envelope fall per Hold (simulator against Ratio 2:1, Range 100 dB, key tstep)")
    workers = max(1, int(os.environ.get("GATE_JOBS", "3")))
    with concurrent.futures.ThreadPoolExecutor(workers) as pool:
        found = list(pool.map(lambda h: hold_search(h, numbers, "h%d" % int(h)), HOLDS))
    for hold, n, fallms, err in found:
        say("   Hold %5.0f ms: window %4d samples = %.4f ms, envelope fall %.4f ms, rms %.4f dB" % (hold, n, n * 1000.0 / RATE, fallms, err))
    hs = [f[0] for f in found]
    # A window of n samples spans (n - 1) to just under n sample periods (both ends counted; the style
    # takes floor(ms x rate / 1000) + 1 samples), so every count gives a span the time must lie in.
    # Four of the six counts are met with a time that is a whole number of sample periods, the lower
    # end of its span, so the line is taken as low as the counts allow: the smallest total height
    # above the lower ends, no count missed (a linear program).
    lo = np.array([(f[1] - 1) * 1000.0 / RATE for f in found])
    hi = np.array([f[1] * 1000.0 / RATE for f in found])
    h = np.array(hs)
    margin = 1.0e-7
    r = linprog(c=[len(h), float(h.sum())],
                A_ub=np.vstack([np.stack([-np.ones_like(h), -h], axis=1), np.stack([np.ones_like(h), h], axis=1)]),
                b_ub=np.concatenate([-lo, hi - margin]), bounds=[(0.0, 10.0), (0.0, 1.0)], method="highs")
    if not r.success:
        raise SystemExit("no straight line gives all six window counts")
    wa, wb = float(r.x[0]), float(r.x[1])
    counts = [int(np.floor((wa + wb * q) * RATE / 1000.0 + 1.0e-6)) + 1 for q in h]
    if counts != [f[1] for f in found]:
        raise SystemExit("the line does not give the window counts back: %s" % counts)
    werr = float(np.max(wa + wb * h - lo))
    ea, eb, eerr = line(hs, [f[2] for f in found], relative=False)
    say("   -> window = %.6f + %.6f x Hold ms (at most %.4f ms above the lower end of a span; all six counts given back)" % (wa, wb, werr))
    say("   -> envelope fall, time constant x ln 10 = %.4f + %.5f x Hold ms (largest error %.4f ms)" % (ea, eb, eerr))
    return wa, wb, ea, eb


# ---------------------------------------------------------------- 6. knee
KNEE_CASES = (("gui_knee30_expon_scext", "rampq"), ("gui_rat2_rng20_knee12_expon_scext", "rampq_f3150"),
              ("gui_rat100_rng12_knee30_expon_scext", "rampq"), ("gui_thr-12_knee6_expon_scext", "tstep"))


def knee(numbers):
    say("6. Knee constant (simulator against four knee recordings)")
    cases = [Probe(s, k, "k%d" % i) for i, (s, k) in enumerate(KNEE_CASES)]
    workers = max(1, int(os.environ.get("GATE_JOBS", "3")))
    with concurrent.futures.ThreadPoolExecutor(workers) as pool:
        def f(v):
            m = dict(numbers)
            m["kneeGain"] = v
            return float(np.sqrt(np.mean([e * e for e in pool.map(lambda c: c.rms(m), cases)])))
        r = minimize_scalar(f, bounds=(20.0, 1000.0), method="bounded", options={"xatol": 1e-3})
        m = dict(numbers)
        m["kneeGain"] = float(r.x)
        each = list(pool.map(lambda c: c.rms(m), cases))
    for c, e in zip(cases, each):
        say("   %-45s %-12s rms %.4f dB" % (c.setting, c.key, e))
    say("   -> knee constant %.4f" % r.x)
    return float(r.x)


# ---------------------------------------------------------------- 7. the level of digital silence
FLOOR_CASE = ("gui_rat1.5_rng100", "rampq")


def level_floor(numbers):
    say("7. The level the law sees in digital silence (an ordinary recording with Ratio 1.5:1 and Range 100 dB:")
    say("   the closed gate does not reach -Range, and the first tenth of a second of the level ramp, which")
    say("   follows half a second of silence, shows the gain the silence left)")
    setting, name = FLOOR_CASE
    case = Plain(setting, name, "floor")
    start = int(np.argmax(np.abs(gpack.signal(RATE, name)[:, 0]) > 0.0))
    idx = np.arange(len(case.ok))[case.ok]
    span = (idx >= start) & (idx < start + RATE // 10)

    def f(v):
        m = dict(numbers)
        m["levelFloorDb"] = v
        mod = gpack.db(gsim.run(RATE, name, case.args, m, "floor"))
        d = np.maximum(mod[idx[span]], -120.0) - case.ref[span]
        return float(np.sqrt(np.mean(d * d)))
    r = minimize_scalar(f, bounds=(-240.0, -140.0), method="bounded", options={"xatol": 1e-4})
    say("   -> %.4f dBFS (rms %.5f dB over that tenth of a second; with -240: %.4f dB)" % (r.x, r.fun, f(-240.0)))
    return float(r.x)


# ---------------------------------------------------------------- 8. plain values where the recordings allow them
class Plain:
    """An ordinary recording: gain = output / input where the input is not near a zero crossing."""

    def __init__(self, setting, name, tag):
        self.setting, self.key, self.tag = setting, name, tag
        self.row = gpack.find_row(RATE, setting, name)
        self.args = gsim.settings_args(self.row)
        y = gpack.recording(RATE, setting, name)[:, 0].astype(np.float64)
        x = gpack.signal(RATE, name)[:, 0].astype(np.float64)
        n = min(len(x), len(y))
        x, y = x[:n], y[:n]
        local = np.convolve(np.abs(x), np.ones(97) / 97.0, mode="same") * (np.pi / 2.0)
        self.ok = (np.abs(x) > 0.5 * np.maximum(local, 1e-12)) & (np.abs(x) > 1e-5)
        self.ref = np.maximum(20.0 * np.log10(np.maximum(np.abs(y[self.ok] / x[self.ok]), 1e-9)), -120.0)
        gsim.key_file(RATE, name)

    def rms(self, numbers):
        mod = gpack.db(gsim.run(RATE, self.key, self.args, numbers, self.tag))
        mod = np.maximum(mod[:len(self.ok)][self.ok[:len(mod)]], -120.0)
        n = min(len(mod), len(self.ref))
        d = mod[:n] - self.ref[:n]
        return float(np.sqrt(np.mean(d * d)))


JUDGE_PROBES = (("gui_expon_scext", "tstep"), ("gui_expon_scext", "tburst"), ("gui_expon_scext", "tburst5k"), ("gui_expon_scext", "music_drums"),
                ("gui_expon_scext", "music_vocal"), ("gui_expon_scext", "noise_steps"), ("gui_expon_scext", "rampq_f50"),
                ("gui_expon_scext", "rampq_f125"), ("gui_expon_scext", "rampq_f3150"), ("gui_expon_scext", "freqtones"),
                ("gui_hold250_expon_scext", "tburst"), ("gui_att100_rel1000_hold100_expon_scext", "tburst"), ("gui_thr-45_expon_scext", "tstep"),
                ("gui_thr-12_rel10_expon_scext", "tstep"), ("gui_att0_rel0_hold0_expon_scext", "tburst"), ("gui_rat4_rng100_expon_scext", "tburst"),
                ("gui_knee30_expon_scext", "tburst"), ("gui_rel1000_expon_scext", "tburst5k"), ("gui_att10_rel300_hold20_expon_scext", "tburst"),
                ("gui_thr-29.6_rat5.58_rng45.5_att1.6_rel357.8_hold201.8_expon_scext", "tburst"))
JUDGE_PLAIN = (("gui_base", "music_pinkbursts"), ("gui_base", "tb100"), ("gui_base", "tb3k"), ("gui_base", "steps100"), ("gui_base", "hyst"),
               ("gui_hold50", "tburst"), ("gui_att19.61_rel2860.1_hold105.2", "tburst"), ("gui_thr-19.9_rat48.71_rng83.1", "music_drums"),
               ("gui_rat100_urat3_rng100_att0_rel0_hold0", "music_drums"), ("gui_att0_rel0_hold0", "music_drums"),
               ("gui_rat2_rng20_knee12", "rampq_f50"), ("gui_thr-45_rel10", "tburst"), ("gui_att141.75_rel131.2_hold246.6", "music_drums"),
               ("gui_rat4_rng100_att10_rel300_hold20", "tburst"), ("gui_rel0_hold0", "hyst"))


def plain_value(v, tolerance=1.0e-3):
    """The number with the fewest significant digits that is within `tolerance` (relative) of v."""
    for digits in range(1, 8):
        w = float("%.*g" % (digits, v))
        if abs(w - v) <= tolerance * abs(v):
            return w
    return v


def judge(numbers, cases, pool):
    each = list(pool.map(lambda c: c.rms(numbers), cases))
    return float(np.sqrt(np.mean(np.square(each)))), each


def plain_values(numbers):
    say("8. Plain values. Every number above came out within 1 part in 1000 of a value with one to three digits")
    say("   (levels read as amplitudes). Both sets are run against 35 recordings (20 probe, 15 ordinary; rms of the")
    say("   gain difference in dB); the plain set is kept only if it is the closer one.")
    tidy = {}
    for name, v in numbers.items():
        if name.endswith("Db"):
            tidy[name] = float(20.0 * np.log10(plain_value(10.0 ** (v / 20.0))))
        else:
            tidy[name] = plain_value(v)
        say("   %-20s measured %-12.6g plain %.6g%s" % (name, v, tidy[name], "" if tidy[name] != v else "  (kept as measured)"))
    cases = [Probe(s, k, "j%d" % i) for i, (s, k) in enumerate(JUDGE_PROBES)]
    cases += [Plain(s, k, "q%d" % i) for i, (s, k) in enumerate(JUDGE_PLAIN)]
    with concurrent.futures.ThreadPoolExecutor(max(1, int(os.environ.get("GATE_JOBS", "3")))) as pool:
        e0, each0 = judge(numbers, cases, pool)
        e1, each1 = judge(tidy, cases, pool)
    say("   %-66s %-16s %9s %9s" % ("recording", "", "measured", "plain"))
    for c, a, b in zip(cases, each0, each1):
        say("   %-66s %-16s %9.5f %9.5f" % (c.setting, c.key, a, b))
    say("   all 35: measured set %.5f dB, plain set %.5f dB; closer in %d of 35 -> the %s set is written" % (
        e0, e1, sum(1 for a, b in zip(each0, each1) if b < a), "plain" if e1 < e0 else "measured"))
    return tidy if e1 < e0 else numbers


# ---------------------------------------------------------------- 9. controls moved while audio plays
LIVE = (("gui_base_live_thr", "Threshold"), ("gui_thr0_live_rng", "Range"), ("gui_thr-6_rng100_live_ratknee", "Ratio"),
        ("gui_thr-6_rng100_live_ratknee", "Knee"))


def glide(numbers):
    say("9. Controls of the law moved while audio plays (recordings_live: the steady probe on the main input, no key;")
    say("   the aim recovered from the gain gives the control's own course: a straight line from the sample of the")
    say("   change, a whole number of samples long)")
    level = float(20.0 * np.log10(np.abs(gpack.signal(RATE, "probe_quad")[:, 0]).max()))
    rise = numbers["gainRiseBaseMs"] + numbers["gainRisePerAttack"] * 1.0
    fall = max(numbers["gainFallMinMs"], 100.0 + numbers["gainFallAddMs"])
    rows = []
    for setting, control in LIVE:
        rel = "recordings_live/%d/%s/probe_quad.wav" % (RATE, setting)
        row = [q for q in gpack.index() if q["recording"] == rel][0]
        aim = aim_of(gpack.db(gpack.probe_gain(gpack.read_wav(rel)[0])), rise, fall)
        t = gpack.settings_of(row)
        now = {k: float(t[k]) for k in ("Threshold", "Range", "Ratio", "Knee")}
        for event in json.loads(row["events"]):
            at = int(event["appliedBeforeBlockStartingAt"])
            for name, text in (event.get("setText") or {}).items():
                old, new = now[name], float(text)
                now[name] = new
                if name != control:
                    continue
                seg = aim[at:at + RATE // 4]
                if control == "Knee":
                    final = float(np.median(seg[-RATE // 20:]))
                    away = np.where(np.abs(seg - final) > 0.01)[0]
                    arrived = int(away[-1]) + 1 if len(away) else 0
                    rows.append((name, abs(new - old), float(arrived), True))
                    say("   Knee      %6g -> %-6g: the aim (level 6 dB under the threshold) has arrived after %d samples" % (old, new, arrived))
                    continue
                if control == "Threshold":
                    course = level - seg / (now["Ratio"] - 1.0)
                    seen = (seg < -0.05) & (seg > -now["Range"] + 0.05)
                elif control == "Range":
                    course, seen = -seg, np.ones(len(seg), bool)
                else:
                    course, seen = 1.0 - seg / (now["Threshold"] - level), np.ones(len(seg), bool)
                lo, hi = min(old, new), max(old, new)
                idx = np.where(seen & (course > lo + 0.02 * (hi - lo)) & (course < hi - 0.02 * (hi - lo)))[0]
                if len(idx) < 20:
                    say("   %s %g -> %g: not seen (the gain does not move)" % (name, old, new))
                    continue
                gap = np.where(np.diff(idx) > 1)[0]
                if len(gap):
                    idx = idx[:gap[0] + 1]
                slope, offset = np.polyfit(idx, course[idx], 1)
                length = (new - old) / slope
                say("   %-9s %6g -> %-6g: %8.2f samples (line fitted over %d samples, starts %+.1f samples from the change)" % (
                    name, old, new, length, len(idx), (old - offset) / slope))
                rows.append((name, abs(new - old), float(round(length)), False))  # a whole number of samples
    measured = [r for r in rows if not r[3]]
    shortest = min(r[2] for r in measured)
    names = ["Threshold", "Ratio", "Range"]
    use = [r for r in measured if r[2] > 1.02 * shortest]
    A = np.zeros((len(use), 4))
    y = np.zeros(len(use))
    for i, (name, step, length, _) in enumerate(use):
        y[i] = 1.0 / length
        A[i, 0] = 1.0
        A[i, 1 + names.index(name)] = step * step
    w = 1.0 / y
    sol = np.linalg.lstsq(A * w[:, None], y * w, rcond=None)[0]
    longest = 1.0 / sol[0]
    size = {n: float(np.sqrt(sol[0] / sol[1 + i])) for i, n in enumerate(names)}
    say("   -> length = long / (1 + (step / size)^2), not under short: short %.3f ms, long %.3f ms; size: Threshold %.3f dB, Ratio %.3f, Range %.3f dB" % (
        shortest * 1000.0 / RATE, longest * 1000.0 / RATE, size["Threshold"], size["Ratio"], size["Range"]))
    worst = 0.0
    for name, step, length, _ in measured:
        model = max(shortest, 1.0 / (sol[0] + sol[1 + names.index(name)] * step * step))
        worst = max(worst, abs(model / length - 1.0))
        say("      %-9s step %6.2f: measured %8.1f, this rule %8.1f samples (%+.1f %%)" % (name, step, length, model, 100.0 * (model / length - 1.0)))
    say("   (largest error of that rule %.1f %%: a description, not the reference's own rule, which was not found)" % (100.0 * worst))
    say("   The style therefore keeps the measured lengths themselves: per control the steps and their lengths, and")
    say("   between them the rate 1 / length as a straight line over the square of the step, from 1 / long at no")
    say("   step through the measured points (GateGainGuitar.cpp, glideMs). Knee: both changes (0 -> 30 and back)")
    say("   arrive within the shortest length; that step is listed with the shortest length.")
    out = {"glideShortMs": shortest * 1000.0 / RATE, "glideLongMs": longest * 1000.0 / RATE}
    table = {}
    for name, step, length, knee_row in rows:
        table.setdefault(name, {}).setdefault(step, []).append(shortest if knee_row else length)
    for name in ("Threshold", "Ratio", "Range", "Knee"):
        points = sorted((step, float(np.mean(v))) for step, v in table[name].items())
        for i, (step, length) in enumerate(points):
            out["glide%sStep%d" % (name, i + 1)] = step
            out["glide%sMs%d" % (name, i + 1)] = length * 1000.0 / RATE
            say("      glide%s %d: step %g, %.4f ms" % (name, i + 1, step, length * 1000.0 / RATE))
    return out


# ---------------------------------------------------------------- the file
ORDER = ("peakWindowBaseMs", "peakWindowPerHold", "envFallBaseMs", "envFallPerHold", "levelRiseBaseMs", "levelRisePerAttack",
         "levelFallBaseMs", "levelFallRefDb", "gainRiseBaseMs", "gainRisePerAttack", "gainFallMinMs", "gainFallAddMs", "kneeGain", "levelFloorDb", "glideShortMs", "glideLongMs")


def main():
    say("Guitar style: numbers from the pack (48 kHz probe recordings unless said)")
    fall = gain_fall()
    rise = gain_rise()
    env = envelope_rise(rise, fall)
    lf = level_fall(rise, fall)
    numbers = {"levelRiseBaseMs": env[0], "levelRisePerAttack": env[1], "levelFallBaseMs": lf[0], "levelFallRefDb": lf[1],
               "gainRiseBaseMs": rise[0], "gainRisePerAttack": rise[1], "gainFallMinMs": fall[0], "gainFallAddMs": fall[1],
               "kneeGain": 150.0,  # plays no part in step 5 (Knee 0 there); searched in step 6
               "levelFloorDb": -240.0}  # plays no part in steps 5 and 6 (the gate reaches -Range there); searched in step 7
    wa, wb, ea, eb = hold_numbers(numbers)
    numbers.update({"peakWindowBaseMs": wa, "peakWindowPerHold": wb, "envFallBaseMs": ea, "envFallPerHold": eb})
    numbers["kneeGain"] = knee(numbers)
    numbers["levelFloorDb"] = level_floor(numbers)

    numbers = plain_values(numbers)
    numbers.update(glide(numbers))

    text = "// Written by fit/guitar/pipeline.py from the recordings (see PROVENANCE.md). Do not edit by hand.\n"
    text += "// The fitted numbers of the Guitar style, by name (see GateGainGuitar.cpp).\n"
    for name in ORDER:
        text += '    {"%s", %.6g},\n' % (name, numbers[name])
    for control in ("Threshold", "Ratio", "Range", "Knee"):
        i = 1
        while "glide%sStep%d" % (control, i) in numbers:
            for kind in ("Step", "Ms"):
                name = "glide%s%s%d" % (control, kind, i)
                text += '    {"%s", %.6g},\n' % (name, numbers[name])
            i += 1
    out = gpack.out_dir()
    with open(os.path.join(out, "GateGainGuitarFitted.inc"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)
    print(text)
    digest = hashlib.sha256(text.encode("utf-8")).hexdigest()
    say("sha256 of GateGainGuitarFitted.inc: " + digest)
    with open(os.path.join(out, "fit_report.txt"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write("\n".join(report) + "\n")
    if "--write" in sys.argv:
        dst = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "Source", "GateGainGuitarFitted.inc")
        with open(dst, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(text)
        print("written to Source/GateGainGuitarFitted.inc")


if __name__ == "__main__":
    main()
