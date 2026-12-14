# Fits every number of the Clean style from the measurement pack and writes
# Source/GateGainCleanFitted.inc.
#
#   ADIG_RECORDINGS=<recordings folder> GATE_BUILD=<build folder> python pipeline.py [--write]
#
# (build ADIGInterfaceChecks in that build folder first)
#
# It prints the text of the file and its SHA-256 and saves it, with
# fit_report.txt, in GATE_OUT. --write also copies it over the file in the tree
# the script is run from. Nothing in it is random and no number of the tree is
# read: every fitted number is handed to the simulator (ADIGGainChecksClean) on
# its command line, so a second run gives the same file byte for byte.
#
# What is measured from what (all at 48 kHz; "probe" = the reference's gain read
# sample by sample from a recording with the steady probe on the main input):
#
#  A. Statics, from the gain of a closed gate on the -50 dBFS bed of tstep
#     (probe): Ratio 2 and Ratio 4 at Range 100 give the law's offset and how
#     far a 1 kHz tone reads under its peak; Range 6 gives how far a closed
#     gate stands above -Range. The detector's rise time is the one that
#     makes the simulator read 1 kHz that far under its peak. Ratio 2,
#     Range 20, Knee 12 and the rising level ramp at Ratio 100, Knee 12 (pack
#     table static_curve) show the slope beyond the knee.
#  B. Opening, per Attack value: the first milliseconds of every loud section
#     of tstep (and of the bursts of tburst) at that Attack (probe).
#  C. Closing: everything after the loud sections of tstep, tburst and tlong at
#     Release 0, 10, 100, 1000, 5000, at Ratio 1.5, 2, 3, 4 and 10, at Range 6,
#     20, 50 and 100 (probe where the pack has one, else output / input of the
#     ordinary recording): the two poles and how they grow with Release, the
#     extra release of the low ratios, the charge delay and pole, the level at
#     which an open gate lets go, the detector's fall and look-back window.
#  D. Hold: the same after tstep and tburst at Hold 0, 10, 20, 50, 100, 250:
#     how the detector's fall and window grow with Hold.
#  E. Range: the falling level ramp (rampq) at Range 3, 6, 12, 20, 35, 70, 100:
#     the factor on the slow pole.
#  W. Low tones: the detector's look-back window at Hold 0, scanned on the
#     level steps at 100 Hz and the falling ramps at 50, 80 and 125 Hz (at
#     which level the gate lets go there). Then C (without the window) and D
#     once more.
#  T. The tail far down (45 dB and more), last: the same closings of stage C
#     at Release 0, 10, 100 compared all the way down.
# A held MIDI note needs no number: the gate is fully open while a note is held
# (pack README, section 5), at any threshold. The knee needs none either: the
# two readings of stage A are printed to show that the line beyond the knee has
# the ratio's own slope.
import hashlib
import os
import subprocess
import sys
import time

import numpy as np
from scipy.optimize import brentq, least_squares

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cfit  # noqa: E402
from cfit import db  # noqa: E402

T0 = time.time()
REPORT = []


def say(*a):
    line = " ".join(str(x) for x in a)
    print(line, flush=True)
    REPORT.append(line)


def closed_gain(setting, key="tstep"):
    g, _gms, _ = cfit.target(setting, "probe_quad__key-" + key)
    return float(db(g[47900]))


# ---------------------------------------------------------------- residuals

def after_windows(key, last_ms=1400, step=5):
    """Times (ms) after every loud section of a timing signal, up to the next one."""
    w = []
    secs = cfit.loud_sections(key)
    for i, (_a, b, _lev) in enumerate(secs):
        nxt = secs[i + 1][0] if i + 1 < len(secs) else b + (last_ms + 100) * cfit.MS
        e = min(b // cfit.MS + last_ms, nxt // cfit.MS - 2)
        w.append(np.arange(b // cfit.MS, e, step))
    return np.concatenate(w)


BLOCK = 20  # ms: the blocks of the "all" comparison


def blocks(x, n):
    k = len(x) // n
    return np.sqrt(np.mean(np.asarray(x[:k * n], dtype=np.float64).reshape(k, n) ** 2, axis=1))


def on_samples(key, attack_ms):
    """Sample indices around the start of every loud section."""
    span = int(max(20.0, 6.0 * attack_ms) * cfit.MS)
    offs = np.unique(np.concatenate([np.arange(-4, 96), np.round(np.geomspace(96, span, 60)).astype(int)]))
    idx = []
    secs = cfit.loud_sections(key)
    for (a, b, _lev) in secs:
        o = offs[offs < (b - a) + 24]
        idx.append(a + o)
    return np.concatenate(idx)


class Case:
    def __init__(self, setting, recording, kind="after", weight=1.0, deep=False, **kw):
        self.setting, self.recording, self.kind, self.weight, self.kw = setting, recording, kind, weight, kw
        self.deep = deep
        self.g, self.gms, self.key = cfit.target(setting, recording)
        self.s = cfit.parse_setting(setting)
        # below -42 dB the reference has a slow tail the style does not have
        self.floor = max(-42.0, -self.s["rng"] - 1.0)
        if deep:  # for the tail: all the way down, nothing weighted down
            self.floor = -90.0
        if kind == "after":
            self.idx = after_windows(self.key, **kw)
        elif kind == "all":
            # the whole file in blocks of 20 ms: output level over input level
            n = BLOCK * cfit.MS
            if self.g is not None:
                self.ref = blocks(self.g, n)
                self.x = None
            else:
                rec = cfit.gpack.recording(cfit.RATE, setting, recording)[:, 0].astype(np.float64)
                self.x = cfit.signal_left(self.key).astype(np.float64)[:len(rec)]
                self.xb = np.maximum(blocks(self.x, n), 1e-12)
                self.ref = blocks(rec[:len(self.x)], n) / self.xb
        elif kind == "on":
            self.idx = on_samples(self.key, self.s["att"])
        if kind == "after":
            self.idx = self.idx[self.idx < len(self.gms)]

    def error(self, gain):
        if self.kind == "on":
            idx = self.idx[self.idx < min(len(gain), len(self.g))]
            m, r = gain[idx], self.g[idx]
        elif self.kind == "all":
            n = BLOCK * cfit.MS
            if self.x is None:
                m = blocks(gain, n)
            else:
                k = min(len(gain), len(self.x))
                m = blocks(gain[:k] * self.x[:k], n) / self.xb[:k // n]
            k = min(len(m), len(self.ref))
            m, r = m[1:k], self.ref[1:k]
        else:
            mm = cfit.model_ms(gain, self.key, self.g is not None)
            idx = self.idx[self.idx < len(mm)]
            m, r = mm[idx], self.gms[idx]
        # what is loud counts in full, what is far down counts less
        rdb = np.maximum(db(r), self.floor)
        loud = 1.0 if self.deep else np.clip((rdb + 50.0) / 30.0, 0.2, 1.0)
        return self.weight * loud * (np.maximum(db(m), self.floor) - rdb)


def residual(f, cases):
    gains = cfit.simulate(f, [(c.key, c.s) for c in cases])
    return [c.error(g) for c, g in zip(cases, gains)]


def describe(f, cases, title):
    errs = residual(f, cases)
    say("  " + title + ":")
    for c, e in zip(cases, errs):
        say("    %-44s %-28s rms %6.3f dB, worst %+6.2f dB" % (c.setting, c.recording, np.sqrt(np.mean(e ** 2)), e[np.argmax(np.abs(e))]))
    allv = np.concatenate(errs)
    say("    all: rms %.3f dB" % np.sqrt(np.mean(allv ** 2)))


def fit(f, cases, names, lo, hi, nfev, title):
    """Least squares over the named numbers ((name, index or None), ...)."""
    def get():
        return np.array([f[n] if i is None else f[n][i] for n, i in names], dtype=float)

    def put(x):
        for (n, i), v in zip(names, x):
            if i is None:
                f[n] = float(v)
            else:
                f[n][i] = float(v)

    def fun(x):
        put(x)
        return np.concatenate(residual(f, cases))

    x0 = np.clip(get(), lo, hi)
    start = np.sqrt(np.mean(fun(x0) ** 2))
    r = least_squares(fun, x0, bounds=(np.array(lo, dtype=float), np.array(hi, dtype=float)),
                      x_scale=np.maximum(np.abs(x0), 0.05), diff_step=2e-2, max_nfev=nfev, xtol=1e-5, ftol=1e-6)
    put(r.x)
    say("%s: rms %.3f -> %.3f dB (%d evaluations, %.0f s since start)" % (title, start, np.sqrt(np.mean(r.fun ** 2)), r.nfev, time.time() - T0))
    for (n, i), v in zip(names, r.x):
        say("    %s%s = %.6g" % (n, "" if i is None else "[%d]" % i, v))


# ---------------------------------------------------------------- stages

def stage_statics(f):
    g1 = closed_gain("cle_rat2_rng100_rel0_expon_scext")   # slope 1, bed 20 dB under the threshold
    g3 = closed_gain("cle_rat4_rng100_expon_scext")        # slope 3
    under = (g1 - g3) / 2.0 - 20.0
    offset = g1 + 20.0 + under
    lift = 6.0 + closed_gain("cle_rng6_expon_scext")
    f["offset"], f["under1k"], f["lift"], f["trim"] = offset, under, lift, 0.0
    say("A. closed gate on the bed: Ratio 2 %.5f dB, Ratio 4 %.5f dB -> offset %.5f dB, 1 kHz reads %.5f dB under its peak" % (g1, g3, offset, under))
    say("   Range 6: %.5f dB -> a closed gate stands %.5f dB above -Range (Range 50: %.5f)" % (lift - 6.0, lift, 50.0 + closed_gain("cle_expon_scext")))
    # Knee constant: slope 1, Knee 12, the bed is beyond the knee.
    gk = closed_gain("cle_rat2_rng20_knee12_expon_scext")
    steep = (offset - gk) / (20.0 + under - 6.0)
    say("   Ratio 2, Knee 12: %.5f dB -> slope beyond the knee %.5f (the ratio's own slope is 1: the knee does not steepen the line)" % (gk, steep))
    # Steepest knee slope: the rising ramp at Ratio 100, Knee 12 inside the knee,
    # gain = offset - steep * d^2 / (2 * 12), d = dB under the threshold (as read).
    import csv
    rows = list(csv.DictReader(open(os.path.join(gpack_dir(), "tables", "static_curve", "48000", "cle_rat100_knee12__rampq.csv"))))
    est = []
    for r in rows:
        if not r["gain_db_rising"]:
            continue
        lev, g = float(r["level_dbfs"]), float(r["gain_db_rising"])
        d = -30.0 - (lev - under)
        if -40.0 < g < -3.0 and 0.5 < d < 12.0:
            est.append((offset - g) * 24.0 / (d * d))
    say("   Ratio 100, Knee 12, rising ramp: slope at the knee's end %.2f (median of %d readings; the ratio's own slope is 99)" % (float(np.median(est)), len(est)))
    # Detector rise: the simulator's own reading of the bed must give g1.
    case = ("tstep", cfit.parse_setting("cle_rat2_rng100_rel0_expon_scext"))

    def miss(rise):
        f["detRise"] = rise
        g = cfit.simulate(f, [case])[0]
        return float(db(g[47900])) - g1

    f["detRise"] = brentq(miss, 0.005, 0.3, xtol=1e-7)
    say("   detector rise %.6f ms (the simulated closed gain then differs by %.6f dB)" % (f["detRise"], miss(f["detRise"])))


def gpack_dir():
    return cfit.gpack.pack_dir()


def stage_opening(f, quick=False):
    say("B. opening, per Attack value")
    P = "probe_quad__key-"
    sets = {0.0: ["cle_att0_expon_scext", "cle_rat2_rng100_att0_expon_scext", "cle_rat4_rng100_att0_expon_scext"],
            0.1: ["cle_att0.1_expon_scext", "cle_rat2_rng100_att0.1_expon_scext", "cle_rat4_rng100_att0.1_expon_scext"],
            0.3: ["cle_rat2_rng100_att0.3_expon_scext", "cle_rat4_rng100_att0.3_expon_scext"],
            1.0: ["cle_expon_scext", "cle_rat4_rng100_expon_scext", "cle_rat1.5_expon_scext"],
            3.0: ["cle_rat2_rng100_att3_expon_scext", "cle_rat4_rng100_att3_expon_scext"],
            10.0: ["cle_att10_expon_scext", "cle_rat2_rng100_att10_expon_scext", "cle_rat4_rng100_att10_expon_scext"],
            30.0: ["cle_rat2_rng100_att30_expon_scext", "cle_rat4_rng100_att30_expon_scext"],
            100.0: ["cle_att100_expon_scext", "cle_rat2_rng100_att100_expon_scext", "cle_rat4_rng100_att100_expon_scext"],
            300.0: ["cle_rat2_rng100_att300_expon_scext", "cle_rat4_rng100_att300_expon_scext"],
            1000.0: ["cle_att1000_expon_scext", "cle_rat2_rng100_att1000_expon_scext", "cle_rat4_rng100_att1000_expon_scext"]}
    for i, att in enumerate(cfit.ATTACK_GRID):
        cases = [Case(s, P + "tstep", kind="on") for s in sets[att]]
        if att in (0.0, 0.1, 1.0, 10.0, 100.0, 1000.0):
            cases.append(Case(sets[att][0], P + "tburst", kind="on"))
        f["attTau"][i] = max(0.2, att * 0.66)
        f["attTau2"][i] = 0.08
        fit(f, cases, [("attTau", i), ("attTau2", i)], [0.02, 0.0], [max(5.0, 4.0 * att), 0.5 + 0.2 * att], 10 if quick else 25, "   Attack %g ms" % att)


def closing_cases():
    P = "probe_quad__key-"
    c = []
    for s in ("cle_expon_scext", "cle_rel0_expon_scext", "cle_rel1000_expon_scext", "cle_rel10_expon_scext", "cle_rel5000_expon_scext"):
        c.append(Case(s, P + "tstep"))
        c.append(Case(s, P + "tburst"))
        c.append(Case(s, P + "tlong", last_ms=3000, step=10))
    for s in ("cle_rat1.5_expon_scext", "cle_rat4_rng100_expon_scext", "cle_rng6_expon_scext"):
        c.append(Case(s, P + "tstep"))
        c.append(Case(s, P + "tburst"))
    for s in ("cle_rat2_rng100_rel0_expon_scext", "cle_rat2_rng100_rel1000_expon_scext", "cle_rat4_rng100_rel0_expon_scext", "cle_rat4_rng100_rel1000_expon_scext",
              "cle_rat2_rng100_rel300_expon_scext", "cle_rat4_rng100_rel30_expon_scext"):
        c.append(Case(s, P + "tstep"))
    for s in ("cle_rat2", "cle_rat3", "cle_rng20", "cle_rat3_rng20"):
        c.append(Case(s, "tstep"))
    # falling levels: where an open gate lets go, at 1 kHz and at low frequencies
    c.append(Case("cle_base", "rampslow", kind="all", weight=0.5))
    c.append(Case("cle_base", "rampq", kind="all"))
    c.append(Case("cle_base", "steps1k", kind="all"))
    c.append(Case("cle_expon_scext", P + "hyst", kind="all"))
    c.append(Case("cle_rel0_hold0", "rampq", kind="all"))
    c.append(Case("cle_rat2_rel0_hold0", "steps1k", kind="all"))
    c.append(Case("cle_base", "rampq_f50", kind="all", weight=2.0))
    c.append(Case("cle_base", "rampq_f80", kind="all", weight=2.0))
    c.append(Case("cle_base", "rampq_f125", kind="all", weight=2.0))
    c.append(Case("cle_base", "steps100", kind="all", weight=2.0))
    # a key that stays under the threshold (the gate only partly open), and noise
    c.append(Case("cle_thr-26.7_rat23.82_rng61.7", "tstep"))
    c.append(Case("cle_base", "noise_steps", kind="all", weight=0.5))
    return c


def stage_low_tones(f):
    """The look-back window at Hold 0 decides how far the detected level dips
    between the peaks of a low tone, and with it at which level step of
    steps100 the gate lets go: a yes-or-no that least squares cannot follow.
    So the window is scanned and the best value taken (the other numbers
    stay); the closing after tstep and tburst is in the sum so that the timing
    is not given away."""
    P = "probe_quad__key-"
    cases = [Case("cle_base", "steps100", kind="all"), Case("cle_base", "rampq_f50", kind="all"), Case("cle_base", "rampq_f80", kind="all"),
             Case("cle_base", "rampq_f125", kind="all"), Case("cle_base", "steps1k", kind="all"), Case("cle_base", "rampslow", kind="all"),
             Case("cle_expon_scext", P + "tstep"), Case("cle_expon_scext", P + "tburst"), Case("cle_hold0_expon_scext", P + "tburst")]
    best = None
    for w in [0.02, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 1.0, 1.2, 1.5, 2.0]:
        f["window"] = w
        e = np.sqrt(np.mean(np.concatenate(residual(f, cases)) ** 2))
        say("    window %.2f ms: rms %.3f dB" % (w, e))
        if best is None or e < best[0]:
            best = (e, w)
    f["window"] = best[1]
    say("W. low tones: look-back window at Hold 0 = %.2f ms (rms %.3f dB)" % (best[1], best[0]))


def stage_closing(f, nfev, with_window=True):
    names = [("detFall", None), ("window", None), ("hyst", None), ("relFast", None), ("relFastPer", None), ("relSlow", None),
             ("relSlowPer", None), ("relRound", None), ("relRoundPer", None), ("relWait", None), ("relWaitPer", None), ("chargeDelay", None), ("chargeLeak", None), ("chargeRise", None), ("chargeRisePer", None), ("relRatioExtra", 0), ("relRatioExtra", 1),
             ("relRatioExtra", 2), ("relRatioExtra", 3), ("relRange", 1), ("relRange", 3)]
    lo = [0.5, 0.05, 6.0, 2.0, 0.0, 20.0, 0.0, 0.0, 0.0, 0.0, 0.0, 5.0, 10.0, 5.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0]
    hi = [30.0, 30.0, 14.0, 60.0, 0.5, 300.0, 0.6, 40.0, 0.2, 40.0, 0.3, 400.0, 5000.0, 900.0, 1.0, 3000.0, 3000.0, 3000.0, 3000.0, 3.0, 3.0]
    if not with_window:  # the window stays as the low tones set it
        keep = [i for i, n in enumerate(names) if n[0] != "window"]
        names, lo, hi = [names[i] for i in keep], [lo[i] for i in keep], [hi[i] for i in keep]
    cases = closing_cases()
    fit(f, cases, names, lo, hi, nfev, "C. closing")
    f["relRatioExtra"][4] = 0.0
    f["relRange"][5] = 1.0
    describe(f, cases, "closing, per recording")


def stage_hold(f, nfev):
    P = "probe_quad__key-"
    c = []
    for s in ("cle_hold0_expon_scext", "cle_hold50_expon_scext", "cle_hold250_expon_scext"):
        c.append(Case(s, P + "tstep"))
        c.append(Case(s, P + "tburst"))
    for h in ("0", "10", "20", "50", "100", "250"):
        c.append(Case("cle_rat4_rng100_hold%s_expon_scext" % h, P + "tstep"))
    c.append(Case("cle_expon_scext", P + "tstep"))
    fit(f, c, [("detFallPerHold", None), ("windowPerHold", None)], [0.0, 0.0], [1.0, 2.0], nfev, "D. hold")
    describe(f, c, "hold, per recording")


def stage_range(f, nfev):
    say("E. range: factor on the slow pole (falling level ramp)")
    for i, rng in enumerate(cfit.RANGE_GRID):
        if rng == 50.0:
            f["relRange"][i] = 1.0
            continue
        cases = [Case("cle_rng%g" % rng, "rampq", kind="all")]
        if rng == 6.0:
            cases.append(Case("cle_rng6_expon_scext", "probe_quad__key-tstep"))
        if rng == 20.0:
            cases.append(Case("cle_rng20", "tstep"))
        if rng == 100.0:
            cases.append(Case("cle_rat4_rng100_expon_scext", "probe_quad__key-tstep"))
        fit(f, cases, [("relRange", i)], [0.3], [4.0], nfev, "   Range %g dB" % rng)


def stage_tail(f, nfev):
    """The slow tail far down: fitted last, on the closings compared all the way
    down (the other numbers stay)."""
    P = "probe_quad__key-"
    c = []
    for s in ("cle_expon_scext", "cle_rel0_expon_scext", "cle_rel10_expon_scext"):
        c.append(Case(s, P + "tstep", deep=True))
        c.append(Case(s, P + "tburst", deep=True))
    c.append(Case("cle_expon_scext", P + "tlong", deep=True, last_ms=3000, step=10))
    c.append(Case("cle_rel1000_expon_scext", P + "tlong", deep=True, last_ms=6000, step=20))
    c.append(Case("cle_rat4_rng100_expon_scext", P + "tstep", deep=True))
    c.append(Case("cle_rat4_rng100_rel0_expon_scext", P + "tstep", deep=True))
    f["tailShare"], f["tailSharePer"], f["tail"], f["tailPer"] = 3e-4, 3e-3, 350.0, 2.0
    fit(f, c, [("tailShare", None), ("tailSharePer", None), ("tail", None), ("tailPer", None)],
        [0.0, 0.0, 50.0, 0.0], [0.02, 0.05, 3000.0, 20.0], nfev, "T. tail")
    describe(f, c, "tail, per recording (compared down to -90 dB, unweighted)")


# ---------------------------------------------------------------- output

def arr(values):
    return "{" + ", ".join(one(v) for v in values) + "}"


def one(v):
    v = float(v)
    if abs(v) < 1e-9:
        v = 0.0
    t = "%.7g" % v
    if "e" not in t and "." not in t:
        t += "."
    return t + "f"


def text_of(f):
    lines = ["// Written by fit/clean/pipeline.py from the recordings (see PROVENANCE.md). Do not edit by hand.",
             "// The fitted numbers of the Clean style (one clean::Fit; see GateGainClean.h).",
             "    {",
             "        " + ", ".join(one(f[n]) for n in ("detRise", "detFall", "detFallPerHold", "window", "windowPerHold", "trim", "under1k")) + ",",
             "        " + ", ".join(one(f[n]) for n in ("offset", "hyst", "lift")) + ","]
    for n in ("attTau", "attTau2"):
        lines.append("        " + arr(f[n]) + ",")
    lines.append("        " + ", ".join(one(f[n]) for n in ("relFast", "relFastPer", "relSlow", "relSlowPer", "relRound", "relRoundPer", "relWait", "relWaitPer", "chargeDelay", "chargeLeak", "chargeRise", "chargeRisePer")) + ",")
    lines.append("        " + arr(f["relRatioExtra"]) + ",")
    lines.append("        " + arr(f["relRange"]) + ",")
    lines.append("        " + ", ".join(one(f[n]) for n in ("tailShare", "tailSharePer", "tail", "tailPer")) + ",")
    lines.append("    },")
    return "\n".join(lines) + "\n"


def main():
    quick = "--quick" in sys.argv
    f = cfit.default_fit()
    say("simulator:", os.path.basename(cfit.find_sim()))
    stage_statics(f)
    stage_opening(f, quick)
    stage_closing(f, 6 if quick else 18)
    stage_hold(f, 6 if quick else 14)
    stage_range(f, 5 if quick else 10)
    stage_low_tones(f)
    if not quick:
        stage_closing(f, 10, with_window=False)
        stage_hold(f, 8)
    stage_tail(f, 6 if quick else 14)
    text = text_of(f)
    sha = hashlib.sha256(text.encode("utf-8")).hexdigest()
    say("")
    say(text)
    say("SHA-256 of GateGainCleanFitted.inc: " + sha)
    say("run time %.0f s" % (time.time() - T0))
    out = cfit.gpack.out_dir()
    with open(os.path.join(out, "GateGainCleanFitted.inc"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)
    with open(os.path.join(out, "fit_report.txt"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write("\n".join(REPORT) + "\n")
    if "--write" in sys.argv:
        here = os.path.dirname(os.path.abspath(__file__))
        with open(os.path.join(here, "..", "..", "Source", "GateGainCleanFitted.inc"), "w", encoding="utf-8", newline="\n") as fh:
            fh.write(text)


if __name__ == "__main__":
    main()
