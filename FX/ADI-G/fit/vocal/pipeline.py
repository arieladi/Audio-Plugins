# The one command that makes every fitted number of the Vocal style.
#
#   ADIG_RECORDINGS=<recordings folder> GATE_BUILD=<build folder> GATE_JOBS=3 python pipeline.py
#   (build ADIGInterfaceChecks in that build folder first)
#
# It reads the pack's probe recordings (the reference's gain, sample by
# sample), runs this tree's simulator of the style (ADIGGainChecksVocal, found
# under GATE_BUILD) on the same key signals and adjusts the numbers until the
# two agree as well as they can. The simulator gets every number on its
# command line, so nothing depends on the numbers compiled into it. The text of
# Source/GateGainVocalFitted.inc is printed with its SHA-256 and saved in the
# output folder (GATE_OUT) together with fit_report.txt.
#
# Everything is deterministic: no random numbers, fixed starting points, fixed
# order. What each number means is told in Source/GateGainVocal.cpp.
#
# Numbers that are not fitted but taken from what the pack says about the
# controls (pack/controls.md), each named where it is set below:
#   midiLevelDb   the manual: a held note acts "as if a 0 dB signal entered the side chain"
#   kneeMaxSlope  the Ratio control ends at 100:1, so the steepest slope is 99 dB per dB
# And one that is a choice of this tree, not a measurement:
#   slowRateTrim  see stage "rate" below
import hashlib
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

import numpy as np
from scipy.optimize import least_squares, minimize_scalar

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vlib  # noqa: E402
import gpack  # noqa: E402

RATE = 48000
ORDER = ["weightGainDb", "weightHz", "weightQ1", "weightHz2", "weightQ2", "windowMs", "windowPerHold", "windowHoldCapMs",
         "attackDivisor",
         "slowPerLevelMs", "slowFallMs", "slowRateTrim", "relBaseMs", "relPerRelease", "relCeilMs", "relYoung", "relYoungTreble", "youngTrebleLevel", "youngTreblePower", "relYoungMs", "lingerMs",
         "lingerPerHold", "lingerHoldCapMs", "lingerFactor", "tailPerMs", "tailFallMs", "hystDb", "latchShortMs", "kneeGain", "kneeMaxSlope", "midiLevelDb"]
# Starting points of the searches (round figures near what a first look at the
# recordings gives; the searches move every one of them).
START = {"weightGainDb": 26.0, "weightHz": 5400.0, "weightQ1": 0.54, "weightHz2": 5400.0, "weightQ2": 1.31,
         "windowMs": 13.4, "windowPerHold": 0.3, "windowHoldCapMs": 62.0, "lingerHoldCapMs": 125.0, "tailPerMs": 0.00011, "tailFallMs": 750.0, "attackDivisor": 2.3, "slowPerLevelMs": 464.0, 
         "slowFallMs": 10.9, "slowRateTrim": 0.0, "relBaseMs": 44.5, "relPerRelease": 0.165, "relCeilMs": 2000.0, "relYoung": 0.25, "relYoungTreble": 0.3, "youngTrebleLevel": 0.015, "youngTreblePower": 4.0, "relYoungMs": 50.0, "lingerMs": 22.8,
         "lingerPerHold": 0.5, "lingerFactor": 40.0, "hystDb": 7.0, "latchShortMs": 1.0, "kneeGain": 150.0,
         "kneeMaxSlope": 99.0,  # controls.md: Ratio ends at 100:1
         "midiLevelDb": 0.0}    # controls.md: a held note acts as a 0 dB signal in the side chain
FLOOR_DB = -46.0  # gains below this are compared as this (the deep tails are not modelled)
JOBS = 3
SIM = None
report = []


def say(*a):
    line = " ".join(str(x) for x in a)
    print(line, flush=True)
    report.append(line)


def find_sim():
    b = os.environ.get("GATE_BUILD")
    if not b:
        raise SystemExit("GATE_BUILD is not set")
    for root, _, files in os.walk(b):
        for name in ("ADIGGainChecksVocal.exe", "ADIGGainChecksVocal"):
            if name in files:
                return os.path.join(root, name)
    raise SystemExit("the simulator ADIGGainChecksVocal was not found under GATE_BUILD")


def work_dir():
    p = os.environ.get("GATE_WORK") or os.path.join(gpack.out_dir(), "work")
    os.makedirs(p, exist_ok=True)
    return p


_keys = {}


def key_file(name, rate=RATE):
    k = (name, rate)
    if k not in _keys:
        p = os.path.join(work_dir(), "pipe_key_%s_%d.f32" % (name, rate))
        gpack.signal(rate, name)[:, 0].astype("<f4").tofile(p)
        _keys[k] = p
    return _keys[k]


_count = [0]


def run_sim(job):
    """job = (key file, rate, typed settings dict, numbers dict, tag) -> gain in dB."""
    kf, rate, typed, numbers, tag = job
    of = os.path.join(work_dir(), "pipe_gain_%d_%s.f32" % (os.getpid(), tag))
    args = [SIM, "sim", str(rate), kf, of]
    for short, long_name in (("thr", "Threshold"), ("rat", "Ratio"), ("rng", "Range"), ("knee", "Knee"), ("att", "Attack"),
                             ("rel", "Release"), ("hold", "Hold")):
        args.append("%s=%s" % (short, typed[long_name]))
    if typed.get("_stereo"):
        args.append("stereo=1")
    for n in ORDER:
        args.append("f.%s=%.9g" % (n, numbers[n]))
    subprocess.run(args, check=True)
    g = np.fromfile(of, dtype="<f4").astype(np.float64)
    os.remove(of)
    return 20.0 * np.log10(np.maximum(g, 1e-30))


def run_all(jobs):
    jobs = [j + ("%d" % i,) for i, j in enumerate(jobs)]
    _count[0] += len(jobs)
    with ThreadPoolExecutor(max_workers=JOBS) as ex:
        return list(ex.map(run_sim, jobs))


class Case:
    """One probe recording and the samples at which it is compared."""

    def __init__(self, setting, key, idx, floor=FLOOR_DB):
        self.floor = floor
        name = "probe_quad__key-%s" % key
        self.setting, self.key = setting, key
        self.typed = vlib.typed(setting, name)
        if self.typed["Oversampling"] != "Off" or self.typed["Lookahead Enabled"] != "Disabled":
            raise SystemExit("%s is not a plain probe recording" % setting)
        ref = gpack.db(gpack.probe_gain(gpack.recording(RATE, setting, name)))
        idx = np.asarray(sorted(set(int(i) for i in idx if 0 <= i < len(ref))), dtype=np.int64)
        self.idx = idx
        self.ref = np.maximum(ref[idx], floor)

    def job(self, numbers):
        return (key_file(self.key), RATE, self.typed, numbers)

    def residual(self, sim_db):
        return np.maximum(sim_db[self.idx], self.floor) - self.ref


class InputCase:
    """A recording whose trigger is its own input (both channels): the gain of 10 ms windows, rms(out) / rms(in)."""

    def __init__(self, setting, name):
        self.setting, self.key = setting, name
        self.typed = dict(vlib.typed(setting, name))
        if self.typed["Oversampling"] != "Off" or self.typed["Lookahead Enabled"] != "Disabled":
            raise SystemExit("%s is not a plain recording" % setting)
        self.typed["_stereo"] = True
        rec = gpack.recording(RATE, setting, name).astype(np.float64)
        x = gpack.signal(RATE, name).astype(np.float64)
        w = 480
        m = min(len(rec), len(x)) // w
        self.n, self.m, self.w = m * w, m, w
        self.x = x[: self.n]
        self.kf = os.path.join(work_dir(), "pipe_in_%s.f32" % name)
        if not os.path.exists(self.kf):
            x.astype("<f4").tofile(self.kf)
        self.xin = self.level(self.x)
        self.ok = self.xin > 1e-5
        self.ref = self.gain_db(self.level(rec[: self.n]))

    def level(self, y):
        return np.sqrt(np.mean((y ** 2).reshape(self.m, self.w, 2), axis=(1, 2)))

    def gain_db(self, out):
        return np.maximum(20.0 * np.log10(np.maximum(out[self.ok], 1e-12) / self.xin[self.ok]), -60.0)

    def job(self, numbers):
        return (self.kf, RATE, self.typed, numbers)

    def residual(self, sim_db):
        g = (10.0 ** (sim_db / 20.0)).reshape(-1, 2)[: self.n]
        return np.clip(self.gain_db(self.level(g * self.x)) - self.ref, -20.0, 20.0)


def residuals(cases, numbers):
    sims = run_all([c.job(numbers) for c in cases])
    return np.concatenate([c.residual(s) for c, s in zip(cases, sims)])


def opening_points(a, n):
    return list(range(a + 1, a + 64, 4)) + list(range(a + 64, a + min(n, 4800), 48)) + list(range(a + 4800, a + n, 1200))


def closing_points(e, span):
    return list(range(e + 240, e + 9600, 96)) + list(range(e + 9600, e + span, 480))


def step_points(parts=("on", "off"), sections=(0, 1, 2, 3)):
    pts = []
    segs = [s for s in vlib.segs(RATE, "tstep") if s["kind"] == "on"]
    for k in sections:
        a, n = segs[k]["start"], segs[k]["length"]
        if "on" in parts:
            pts += opening_points(a, n)
        if "off" in parts:
            pts += closing_points(a + n, 70000)
    return pts


def burst_points():
    pts = []
    for s in vlib.segs(RATE, "tburst"):
        if s["kind"] in ("bed", "silence", "off"):
            continue
        a = s["start"]
        pts += list(range(a + 1, a + 48, 3)) + list(range(a + 48, a + 4800, 48)) + list(range(a + 4800, a + 40000, 480))
    return pts


def search(label, names, cases, numbers, lo=0.25, hi=4.0):
    """Least squares on the gain in dB over `cases`, moving the numbers `names` (as factors on their values)."""
    x0 = np.ones(len(names))
    base = {n: numbers[n] for n in names}

    def fun(x):
        trial = dict(numbers)
        for n, v in zip(names, x):
            trial[n] = base[n] * v
        return residuals(cases, trial)

    before = fun(x0)
    r = least_squares(fun, x0, bounds=(lo, hi), diff_step=2e-3, xtol=1e-6, ftol=1e-7, max_nfev=40)
    for n, v in zip(names, r.x):
        numbers[n] = float(np.float32(base[n] * v))
    after = residuals(cases, numbers)
    say("stage %s: %d recordings, %d points; rms %.3f -> %.3f dB, largest %.2f dB" % (label, len(cases), len(after), np.sqrt(np.mean(before ** 2)), np.sqrt(np.mean(after ** 2)), np.max(np.abs(after))))
    for n in names:
        say("    %s = %.7g" % (n, numbers[n]))


def search_one(label, name, cases, numbers, lo, hi):
    def fun(v):
        trial = dict(numbers)
        trial[name] = v
        r = residuals(cases, trial)
        return float(np.sum(r * r))

    r = minimize_scalar(fun, bounds=(lo, hi), method="bounded", options={"xatol": 1e-3 * (hi - lo), "maxiter": 30})
    numbers[name] = float(np.float32(r.x))
    after = residuals(cases, numbers)
    say("stage %s: %d recordings, %d points; rms %.3f dB, largest %.2f dB" % (label, len(cases), len(after), np.sqrt(np.mean(after ** 2)), np.max(np.abs(after))))
    say("    %s = %.7g" % (name, numbers[name]))


def first_step(setting):
    """N of the first sample of the -10 dBFS section of tstep: (1 - g[n-1]) / (g[n] - g[n-1])."""
    g = gpack.probe_gain(gpack.recording(RATE, setting, "probe_quad__key-tstep"))
    a = [s for s in vlib.segs(RATE, "tstep") if s["kind"] == "on"][2]["start"]
    return (1.0 - g[a]) / (g[a + 1] - g[a])


def stage_attack(numbers):
    # The Attack control adds Attack / divisor to the opening time constant, whatever else goes on:
    # read from the first sample of the same opening at Attack 0, 100 and 1000 ms.
    n0 = first_step("voc_att0_expon_scext")
    d = []
    for att, s in ((100.0, "voc_att100_expon_scext"), (1000.0, "voc_att1000_expon_scext")):
        n = first_step(s)
        d.append(att * RATE / 1000.0 / (n - n0))
        say("    Attack %g ms: first step 1/%.2f against 1/%.2f at Attack 0 -> divisor %.5f" % (att, n, n0, d[-1]))
    numbers["attackDivisor"] = float(np.float32(np.mean(d)))
    say("stage attack: attackDivisor = %.7g (ln 10 is 2.302585)" % numbers["attackDivisor"])


def stage_timing(numbers, label):
    base = "voc_expon_scext"
    cases = [Case(base, "tstep", step_points()), Case(base, "tburst", burst_points())]
    search("timing " + label, ["slowPerLevelMs", "slowFallMs", "windowMs", "lingerMs", "lingerFactor", "relBaseMs"], cases, numbers)


def stage_release(numbers):
    pts = step_points(parts=("off",))
    names = ["voc_rel0_expon_scext", "voc_rel10_expon_scext", "voc_expon_scext", "voc_rel1000_expon_scext",
             "voc_rat2_rng100_rel0_expon_scext", "voc_rat2_rng100_rel10_expon_scext", "voc_rat2_rng100_rel30_expon_scext",
             "voc_rat2_rng100_rel300_expon_scext", "voc_rat2_rng100_rel1000_expon_scext",
             "voc_rat2_rng100_rel2500_expon_scext", "voc_rat2_rng100_rel5000_expon_scext", "voc_rel5000_expon_scext",
             "voc_rat4_rng100_rel300_expon_scext", "voc_rat4_rng100_rel1000_expon_scext", "voc_rat4_rng100_rel2500_expon_scext"]
    search("release", ["relBaseMs", "relPerRelease", "relCeilMs"], [Case(s, "tstep", pts) for s in names], numbers, lo=0.1, hi=10.0)


def stage_hold(numbers):
    pts = step_points(parts=("off",))
    names = ["voc_hold0_expon_scext", "voc_hold50_expon_scext", "voc_rat2_rng100_hold0_expon_scext",
             "voc_rat2_rng100_hold10_expon_scext", "voc_rat2_rng100_hold20_expon_scext", "voc_rat2_rng100_hold50_expon_scext",
             "voc_rat2_rng100_hold100_expon_scext"]
    search("hold", ["windowPerHold", "lingerPerHold"], [Case(s, "tstep", pts) for s in names], numbers)


def stage_hold_cap(numbers):
    # Hold 250 ms holds the gate shorter than the share found up to 100 ms would (the closing starts
    # 75 ms after the key ends, not 88): both shares of Hold stop growing somewhere above 100 ms.
    pts = step_points(parts=("off",))
    names = ["voc_hold250_expon_scext", "voc_rat2_rng100_hold250_expon_scext", "voc_rat4_rng100_hold250_expon_scext"]
    search("hold above 100 ms", ["windowHoldCapMs", "lingerHoldCapMs"], [Case(s, "tstep", pts) for s in names], numbers, lo=0.4, hi=2.0)


def stage_tail(numbers):
    # The last stretch of a deep closing (Ratio 4, Range 100: the law asks for -59 dB on the bed):
    # compared down to -70 dB, from 0.3 s after the key ends.
    segs = [x for x in vlib.segs(RATE, "tstep") if x["kind"] == "on"]
    pts = []
    for sg in segs:
        e = sg["start"] + sg["length"]
        pts += list(range(e + 14400, e + 70000, 480))
    names = ["voc_rat4_rng100_rel0_expon_scext", "voc_rat4_rng100_rel30_expon_scext", "voc_rat4_rng100_expon_scext",
             "voc_rat4_rng100_rel300_expon_scext", "voc_rat4_rng100_hold100_expon_scext"]
    search("last stretch", ["tailPerMs", "tailFallMs"], [Case(x, "tstep", pts, floor=-70.0) for x in names], numbers)


def stage_weight(numbers, label):
    cases = []
    for f in ("20", "31.5", "50", "80", "125", "200", "315", "500", "800", "1250", "1600", "2000", "2500", "3150", "4000",
              "5000", "6300", "8000", "10000", "12500", "16000", "20000"):
        key = "rampq_f%s" % f
        ref = gpack.db(gpack.probe_gain(gpack.recording(RATE, "voc_expon_scext", "probe_quad__key-%s" % key)))
        half = len(ref) // 2
        inside = np.nonzero((ref[:half] > FLOOR_DB) & (ref[:half] < -1.0))[0]
        if len(inside) == 0:
            continue
        cases.append(Case("voc_expon_scext", key, range(int(inside[0]) - 2400, int(inside[-1]) + 2400, 120)))
    # A steady 1 kHz bed just below the threshold reads the weighting at 1 kHz finely.
    bed = [s for s in vlib.segs(RATE, "tstep") if s["kind"] == "on"][0]["start"]
    cases.append(Case("voc_thr-45_expon_scext", "tstep", range(bed - 9600, bed - 10, 96)))
    search("weighting " + label, ["weightGainDb", "weightHz", "weightQ1", "weightHz2", "weightQ2"], cases, numbers, lo=0.4, hi=2.5)


def stage_young(numbers):
    # A closing that begins without the key having just gone (the latch lets go on a falling level)
    # starts with a shorter time constant, which grows to the full one; with treble in the trigger
    # (tones from 1.25 kHz up at Threshold -12 dB, from 3 kHz up at -30 dB) it starts shorter still.
    # Read on falling level ramps, where the gain is out / in of the recording itself.
    cases = [InputCase(setting, "rampq") for setting in ("voc_rel0_hold0", "voc_base", "voc_rat2_rel0_hold0",
                                                          "voc_rat100_rel0_hold0", "voc_att0_rel0_hold0")]
    cases.append(InputCase("voc_base", "ramp1k"))
    for setting, tones in (("voc_base", ("2000", "3150", "8000")), ("voc_thr-12", ("1250", "1600", "2000", "2500", "5000", "8000")),
                           ("voc_thr0", ("1250",))):
        for tone in tones:
            cases.append(InputCase(setting, "rampq_f%s" % tone))
    # Programme with hiss in it says that the peaks of noise-like treble do not count as a tone's do.
    for setting, name in (("voc_thr-12_hold0", "music_drums"), ("voc_thr-18", "music_drums"), ("voc_thr-12", "music_vocal")):
        cases.append(InputCase(setting, name))
    search("start of a closing", ["relYoung", "relYoungMs", "relYoungTreble", "youngTrebleLevel", "youngTreblePower"], cases, numbers)


def stage_hyst(numbers):
    # How far below the threshold an open gate lets go (hystDb), judged on the loudest sample of a
    # look-back a little shorter than the level's (by latchShortMs, at every Hold). Level ramps on
    # a tone give the depth alone (about 7 dB); noise and programme, whose level flickers, say how
    # much shorter the look-back is. The error jumps as events flip, so both come from a scan:
    # depth in steps of 0.1 dB, the difference in steps of 0.5 ms; the pair with the least summed
    # squared error (the first such pair in scan order).
    cases = []
    for key in ("ramp1k", "hyst"):
        n = len(gpack.signal(RATE, key))
        cases.append(Case("voc_expon_scext", key, range(0, n, 240)))
    for setting, name in (("voc_base", "noise_steps_lp2k"), ("voc_thr-12", "noise_steps_lp2k"), ("voc_thr0", "noise_steps_lp2k"),
                          ("voc_thr-12", "noise_steps"), ("voc_thr-18", "music_drums"), ("voc_thr-12", "music_vocal"),
                          ("voc_thr-18", "music_vocal"), ("voc_rel0_hold0", "rampq"), ("voc_base", "rampq"),
                          ("voc_thr-12_hold10", "music_stereo"), ("voc_thr-12_hold20", "music_drums"),
                          ("voc_thr-12_hold50", "music_stereo"), ("voc_thr-12_hold0", "music_vocal")):
        cases.append(InputCase(setting, name))
    depths = [round(6.6 + 0.1 * i, 2) for i in range(9)]
    shorts = [0.5 * i for i in range(7)]
    best = None
    table = []
    for short in shorts:
        row = []
        for h in depths:
            trial = dict(numbers)
            trial["hystDb"], trial["latchShortMs"] = h, short
            r = residuals(cases, trial)
            sse = float(np.sum(r * r))
            row.append(np.sqrt(sse / len(r)))
            if best is None or sse < best[0]:
                best = (sse, h, short)
        table.append(row)
    numbers["hystDb"], numbers["latchShortMs"] = float(np.float32(best[1])), float(np.float32(best[2]))
    after = residuals(cases, numbers)
    say("stage hysteresis: %d recordings, %d points; rms %.3f dB at the best pair" % (len(cases), len(after), np.sqrt(np.mean(after ** 2))))
    say("    rms by shortening (rows, ms) and depth (columns, dB): " + " ".join("%.2f" % h for h in depths))
    for short, row in zip(shorts, table):
        say("    %5.2f: %s" % (short, " ".join("%.3f" % v for v in row)))
    say("    hystDb = %.7g" % numbers["hystDb"])
    say("    latchShortMs = %.7g" % numbers["latchShortMs"])


def stage_knee(numbers):
    names = ["voc_knee30_expon_scext", "voc_rat2_rng20_knee12_expon_scext", "voc_rat100_rng12_knee30_expon_scext",
             "voc_thr-12_knee6_expon_scext"]
    n = len(gpack.signal(RATE, "rampq"))
    cases = [Case(s, "rampq", range(0, n, 240)) for s in names]
    lo, hi = np.log(10.0), np.log(3000.0)

    def fun(v):
        trial = dict(numbers)
        trial["kneeGain"] = float(np.exp(v))
        r = residuals(cases, trial)
        return float(np.sum(r * r))

    r = minimize_scalar(fun, bounds=(lo, hi), method="bounded", options={"xatol": 1e-3, "maxiter": 30})
    numbers["kneeGain"] = float(np.float32(np.exp(r.x)))
    after = residuals(cases, numbers)
    say("stage knee: %d recordings, %d points; rms %.3f dB, largest %.2f dB" % (len(cases), len(after), np.sqrt(np.mean(after ** 2)), np.max(np.abs(after))))
    say("    kneeGain = %.7g" % numbers["kneeGain"])


def stage_rate(numbers):
    # Not a measurement but a choice. A click through the treble copy is caught more fully at
    # 48 kHz than at higher rates, and the recordings show the same in the reference (10 ms into
    # the -10 dBFS section of tstep: -19.2 dB at 44.1 and 48 kHz, -18.1 dB at 96 kHz). The checks
    # every style is held to allow 0.6 dB between rates at that moment. slowRateTrim is the
    # smallest lift of a sudden rise of the treble follower (per octave above 48 kHz, see the
    # source) that keeps the simulator within 0.5 dB there. Steady treble is not touched by it.
    typed = vlib.typed("voc_expon_scext", "probe_quad__key-tstep")
    files = {}
    for rate in (48000, 96000, 192000):
        t = np.arange(int(rate * 0.4)) / rate
        a = np.where(t >= 0.3, 10.0 ** (-10.0 / 20.0), 10.0 ** (-50.0 / 20.0))
        p = os.path.join(work_dir(), "pipe_rate_%d.f32" % rate)
        (a * np.sin(2.0 * np.pi * 1000.0 * t)).astype("<f4").tofile(p)
        files[rate] = p

    def gap(trim):
        trial = dict(numbers)
        trial["slowRateTrim"] = trim
        out = run_all([(files[r], r, typed, trial) for r in (48000, 96000, 192000)])
        v = [o[int(0.31 * r)] for o, r in zip(out, (48000, 96000, 192000))]
        return v[1] - v[0], v[2] - v[0]

    g0 = gap(0.0)
    lo, hi = 0.0, 1.0
    if g0[0] <= 0.5:
        hi = 0.0
    else:
        for _ in range(24):
            mid = 0.5 * (lo + hi)
            if gap(mid)[0] > 0.5:
                lo = mid
            else:
                hi = mid
    numbers["slowRateTrim"] = float(np.float32(hi))
    g1 = gap(numbers["slowRateTrim"])
    say("stage rate: 10 ms into the opening, against 48 kHz: 96 kHz %+.3f dB, 192 kHz %+.3f dB without the trim; %+.3f and %+.3f dB with slowRateTrim = %.7g" % (g0[0], g0[1], g1[0], g1[1], numbers["slowRateTrim"]))


def text_of(numbers):
    lines = ["// Written by fit/vocal/pipeline.py from the recordings (see PROVENANCE.md). Do not edit by hand.",
             "// The fitted numbers of the Vocal style, in the order of ADIG_VOCAL_NUMBERS (GateGainVocal.cpp)."]
    for n in ORDER:
        v = "%.7g" % numbers[n]
        if "." not in v and "e" not in v:
            v += "."
        lines.append("    %sf, // %s" % (v, n))
    return "\n".join(lines) + "\n"


def main():
    global SIM, JOBS
    SIM = find_sim()
    JOBS = max(1, int(os.environ.get("GATE_JOBS", "3")))
    numbers = dict(START)
    say("Vocal style: fitting %d numbers from the pack" % len(ORDER))
    stage_attack(numbers)
    stage_timing(numbers, "(first pass)")
    stage_weight(numbers, "(first pass)")
    stage_timing(numbers, "(second pass)")
    stage_release(numbers)
    stage_hold(numbers)
    stage_hold_cap(numbers)
    stage_tail(numbers)
    stage_hyst(numbers)
    stage_young(numbers)
    stage_knee(numbers)
    stage_weight(numbers, "(second pass)")
    stage_timing(numbers, "(third pass)")
    stage_rate(numbers)
    text = text_of(numbers)
    out = gpack.out_dir()
    with open(os.path.join(out, "GateGainVocalFitted.inc"), "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    say("simulator runs: %d" % _count[0])
    say("SHA-256 of GateGainVocalFitted.inc: %s" % hashlib.sha256(text.encode("utf-8")).hexdigest())
    with open(os.path.join(out, "fit_report.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(report) + "\n")
    print(text)


if __name__ == "__main__":
    main()
