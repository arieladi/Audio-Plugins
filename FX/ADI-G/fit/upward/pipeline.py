# Makes every fitted number of the Upward style from the measurement pack and
# writes Source/GateGainUpwardFitted.inc (into GATE_OUT; copy it over the file
# in the tree and build again).
#
#   ADIG_RECORDINGS=<recordings folder> GATE_BUILD=<build folder> python pipeline.py
#   (build ADIGInterfaceChecks in that build folder first)
#
# Three steps, all on the probe recordings (a steady probe on the main input,
# the test signal on the key: the reference's gain is read sample by sample),
# 48 kHz, Oversampling off, no look-ahead:
#
#  1. attackFloorMs, read directly: in the first samples of an opening the gain
#     moves by a fixed share c of its distance to the aim; the time
#     T = -1 / (rate x log10(1 - c)) is Attack + attackFloorMs.
#  2. holdFraction, read directly: after a burst the gain first falls a whole
#     number of samples after the last crest of the key; that number over the
#     Hold time. Taken from the longest Hold recorded, checked on the others.
#  3. Everything else, by least squares: the style's simulator
#     (ADIGGainChecksUpward) against the reference's gain in dB, every 13th
#     sample, on every readable probe recording in which both channels get
#     the same gain, and on the level pass `rampq` with Release 0 and Hold 0
#     (group R2-A4: there the gain is read as output over input; these are
#     the only recordings in which the gain closes for seconds against a loud
#     key at Ratio (Upward) 2 and 3). See fit_rest for how the search is run.
#
# The simulator is the style's own code, so a number means here exactly what
# it means in the plug-in. The script is deterministic: two runs give the same
# file byte for byte.
import hashlib
import json
import os
import sys

import numpy as np
from scipy.optimize import least_squares

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ulib

RATE = 48000
ORDER = ["attackFloorMs", "holdFraction", "releaseFloorMs", "chargeBaseMs", "chargePerAttack", "chargePerHold",
         "slowBaseMs", "slowPerRelease", "quickBaseMs", "quickPerHold", "closeBaseMs", "closePerRelease",
         "closeQuickMs", "closeQuickPerRelease", "closeSlowMs"]
# Where the search of step 3 starts: what earlier, slower searches from far-off
# values had found, cut to two digits. The search
# then settles the digits; closeBaseMs starts at 1 and ends near 0.
START = {"releaseFloorMs": 5.0, "chargeBaseMs": 150.0, "chargePerAttack": 5.0, "chargePerHold": 6.0,
         "slowBaseMs": 500.0, "slowPerRelease": 5.0, "quickBaseMs": 5.0, "quickPerHold": 1.0, "closeBaseMs": 1.0,
         "closePerRelease": 0.5, "closeQuickMs": 83.0, "closeQuickPerRelease": 0.42, "closeSlowMs": 8.3}
HOP = 13
report = []


def say(*a):
    line = " ".join(str(x) for x in a)
    report.append(line)
    ulib.say(line)


def typed(row, name):
    return ulib.num(row["typed:" + name])


def segments(signal):
    for name in ("segments.json", "segments_r2.json"):
        with open(os.path.join(ulib.pack_dir(), "signals", name), encoding="utf-8") as f:
            j = json.load(f)
        if signal in j[str(RATE)]:
            return j[str(RATE)][signal]["segments"]
    raise SystemExit("no segments for " + signal)


def key_name(row):
    return os.path.splitext(os.path.basename(row["key"]))[0]


def aim_of(row, key):
    """The aim (a factor) the static law gives every sample of the key; settings without Knee only."""
    thr, slope, rng = typed(row, "Threshold (Upward)"), typed(row, "Ratio (Upward)") - 1.0, typed(row, "Range")
    level = 20.0 * np.log10(np.maximum(np.abs(key), 1e-30))
    return 10.0 ** (np.clip(slope * (level - thr), 0.0, rng) / 20.0)


def linked(row):
    """Both channels get the same gain (only then does the probe give one gain)."""
    if row["typed:Expert Mode"] != "On":
        return True
    return all(typed(row, k) == 0.0 for k in ("Left Side Chain Mix", "Right Side Chain Mix", "Left Side Chain Level", "Right Side Chain Level"))


def plain(row):
    return typed(row, "Knee") == 0.0 and typed(row, "Ratio (Upward)") > 1.0 and typed(row, "Range") > 0.0


def measure_attack_floor(rows):
    values = []
    for r in rows:
        if not ulib.is_probe(r) or key_name(r) != "tstep" or not plain(r) or not linked(r) or typed(r, "Attack") > 100.0:
            continue
        g = ulib.reference_gain(r)
        key = ulib.read_wav(r["key"])[:, 0].astype(np.float64)
        aim = aim_of(r, key)
        for s in segments("tstep"):
            if s["kind"] != "on" or s.get("level_dbfs", -99.0) < -15.0:
                continue
            on = s["start"]
            cs = [(g[i] - g[i - 1]) / (aim[i] - g[i - 1]) for i in range(on + 3, on + 12) if aim[i] > g[i - 1] * 1.02]
            if cs:
                c = float(np.median(cs))
                values.append((-1000.0 / (RATE * np.log10(1.0 - c)) - typed(r, "Attack"), r["setting"]))
    v = np.array([x[0] for x in values])
    say("step 1: attackFloorMs from %d openings in %d settings: median %.6f, least %.6f, greatest %.6f" % (
        len(v), len(set(x[1] for x in values)), np.median(v), v.min(), v.max()))
    return float(np.median(v))


def measure_hold_fraction(rows):
    found = []
    for r in rows:
        hold = typed(r, "Hold")
        if (not ulib.is_probe(r) or key_name(r) != "tburst" or not plain(r) or not linked(r) or hold < 1.0 or typed(r, "Attack") > 1.0
                or typed(r, "Release") > 100.0 or typed(r, "Ratio (Upward)") < 1.5 or typed(r, "Threshold (Upward)") > -16.0):
            continue
        g = ulib.reference_gain(r)
        key = np.abs(ulib.read_wav(r["key"])[:, 0].astype(np.float64))
        s = [x for x in segments("tburst") if x["kind"] == "burst"][3]  # the 5 ms burst: the gain has reached the aim
        on, off = s["start"], s["start"] + s["length"]
        last_crest = on + int(np.max(np.nonzero(key[on:off] >= key[on:off].max() * (1.0 - 1e-9))[0]))
        top = g[last_crest]
        i = last_crest + 1
        while i < len(g) - 3:
            top = max(top, g[i - 1])
            if g[i] < top - 6.0e-7 * (top - 1.0) and g[i + 1] < g[i] and g[i + 2] < g[i + 1]:
                break
            i += 1
        # the crest left the window at sample i: the window reaches back i - 1 - last_crest samples
        back = i - 1 - last_crest
        found.append((hold, back, r["setting"]))
    found.sort()
    for hold, back, name in found:
        say("        Hold %g ms: the held aim reaches back %d samples (%s)" % (hold, back, name))
    hold, back, _ = found[-1]
    fraction = back / (hold * RATE / 1000.0)
    for h, b, _ in found:
        if abs(int(np.floor(fraction * h * RATE / 1000.0 + 1e-9)) - b) > 1:
            say("        NOTE: Hold %g ms does not agree with the fraction of the longest Hold" % h)
    say("step 2: holdFraction %.6f (from Hold %g ms)" % (fraction, hold))
    return float(fraction)


def fit_rest(rows, fixed):
    rows = [r for r in rows if linked(r) and (ulib.is_probe(r) or (r["group"].startswith("R2-A4") and os.path.basename(r["input"]) == "rampq.wav"))]
    rows.sort(key=lambda r: r["recording"])
    names = [n for n in ORDER if n not in fixed]
    x0 = np.array([START[n] for n in names])

    def prepare(part):
        refs = [ulib.reference_gain(r) for r in part]
        picks = [np.nonzero(np.isfinite(ref) & (ref > 0))[0][::HOP] for ref in refs]
        refdb = [ulib.db(ref[p]) for ref, p in zip(refs, picks)]

        def residual(u, exact, full=False):
            x = u * x0
            extra = ["f.%s=%.9g" % kv for kv in fixed.items()] + ["f.%s=%.9g" % kv for kv in zip(names, x)]
            extra.append("f.exactKeep=%d" % exact)
            gains = ulib.simulate(part, extra)
            out = []
            for g, p, rd in zip(gains, picks, refdb):
                m = p[p < len(g)]
                out.append(ulib.db(g[m]) - rd[: len(m)])
            return out if full else np.concatenate(out)

        return residual

    say("step 3: %d numbers by least squares" % len(names))
    # The plug-in keeps its multipliers as floats, so its gain moves in small
    # jumps when a number is changed a little: a slope cannot be read from it.
    # The search therefore minimises the difference of the plug-in as it runs
    # (floats), and takes the slopes from the same model with the multipliers
    # as doubles, which is smooth and differs from it by a rounding only.
    # Every third recording is searched on (a third is plenty for thirteen
    # numbers and keeps a run short); all of them are compared at the end.
    part = rows[::3]
    residual = prepare(part)
    step = 1.0e-3

    def slopes(u):
        base = residual(u, 0)
        jac = np.empty((len(base), len(u)))
        for i in range(len(u)):
            v = u.copy()
            v[i] += step
            jac[:, i] = (residual(v, 0) - base) / step
        return jac

    start = np.ones(len(names))
    r0 = residual(start, 1)
    say("        %d recordings; at the start values: rms %.5f dB, worst %.4f dB" % (len(part), np.sqrt(np.mean(r0 * r0)), np.max(np.abs(r0))))
    sol = least_squares(lambda u: residual(u, 1), start, jac=slopes, x_scale=1.0, max_nfev=12)
    u = sol.x
    r1 = residual(u, 1)
    say("        fitted: rms %.5f dB, worst %.4f dB (%d evaluations, %d slope readings)" % (np.sqrt(np.mean(r1 * r1)), np.max(np.abs(r1)), sol.nfev, sol.njev))
    per = prepare(rows)(u, 1, full=True)
    alld = np.concatenate(per)
    say("        all %d recordings with the fitted numbers: rms %.5f dB, worst %.4f dB" % (len(rows), np.sqrt(np.mean(alld * alld)), np.max(np.abs(alld))))
    values = dict(zip(names, (float(v) for v in u * x0)))
    worst = sorted(((float(np.max(np.abs(d))), float(np.sqrt(np.mean(d * d))), r["recording"]) for d, r in zip(per, rows)), reverse=True)
    w = np.array([x[0] for x in worst])
    say("        per recording, worst difference: median %.5f dB; within 0.0005 dB %d, within 0.001 dB %d, within 0.005 dB %d of %d" % (
        np.median(w), np.sum(w <= 0.0005), np.sum(w <= 0.001), np.sum(w <= 0.005), len(w)))
    for x in worst[:10]:
        say("        worst %.5f dB rms %.5f dB  %s" % x)
    return values


def main():
    rows = ulib.select(None, RATE)
    say("%d readable recordings of the style at %d Hz" % (len(rows), RATE))
    numbers = {"attackFloorMs": measure_attack_floor(rows), "holdFraction": measure_hold_fraction(rows)}
    numbers.update(fit_rest(rows, dict(numbers)))
    lines = ["// The fitted numbers of the Upward style, in the order of GateGainUpwardNumbers.h.",
             "// Written by fit/upward/pipeline.py from the recordings (see PROVENANCE.md); do not edit by hand."]
    for n in ORDER:
        t = "%.7g" % numbers[n]
        lines.append("%sf, // %s" % (t if ("." in t or "e" in t) else t + ".", n))
    lines.append("1.f, // exactKeep: a switch, not a measurement (the multipliers are kept as floats)")
    text = "\n".join(lines) + "\n"
    out = ulib.out_dir()
    with open(os.path.join(out, "GateGainUpwardFitted.inc"), "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    say("")
    say(text)
    say("SHA-256 of GateGainUpwardFitted.inc: " + hashlib.sha256(text.encode("utf-8")).hexdigest())
    with open(os.path.join(out, "fit_report.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(report) + "\n")


if __name__ == "__main__":
    main()
