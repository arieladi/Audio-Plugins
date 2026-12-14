"""The path's fitting pipeline: one command from the pack to GatePathFitted.h.

    set ADIG_RECORDINGS=<recordings folder>
    python FX/ADI-G/fit/path_pipeline.py    (writes Source/GatePathFitted.h in this tree; with
                                             GATE_OUT set, a copy and the log also go there)

Every constant of GatePathFitted.h is found here from recordings of the pack.
Each step prints what it read and how well its result fits, and stops with an
error if the recordings stop supporting the structure used in GatePath.cpp.
A fitted value that lands on a round number within the stated tolerance is
written as that round number, so two runs give the same file byte for byte.
"""
import json
import math
import os
import sys

import numpy as np
from scipy.optimize import least_squares, minimize_scalar
from scipy.signal import lfilter, resample_poly
from scipy.special import i0

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import packlib as P  # noqa: E402

RATES = (44100, 48000, 96000)
LOG = []


def say(text=""):
    print(text)
    LOG.append(text)


def need(condition, message):
    if not condition:
        raise SystemExit("PIPELINE STOPPED: " + message)


def snap(value, target, tolerance, what):
    """Write a fitted value as the round number it lands on."""
    need(abs(value - target) <= tolerance, "%s: fitted %.9g is not within %.3g of %.9g" % (what, value, tolerance, target))
    return target


# ------------------------------------------------------------ latency table

def impulse_response(rate, setting):
    x = P.signal(rate, "impulse")
    pos = int(np.nonzero(x[:, 0])[0][0])
    y = P.recording(rate, setting, "impulse")
    lat = P.latency(rate, setting, "impulse")
    return y[pos:pos + 2 * lat + 1, 0], lat


def fit_latency():
    say("== 1. Reported latency (index lines of group G11)")
    table = {}
    for rate in RATES:
        row = {}
        for tag, setting in (("off", "cla_rng0"), ("la", "cla_rng0_laenon"), ("2x", "cla_rng0_os2x"), ("4x", "cla_rng0_os4x"),
                             ("la2x", "cla_rng0_laenon_os2x"), ("la4x", "cla_rng0_laenon_os4x")):
            row[tag] = P.latency(rate, setting, "impulse")
        table[rate] = row
        say("   %6d Hz: off %d, look-ahead %d, 2x %d, 4x %d, look-ahead + 2x %d, look-ahead + 4x %d" % (
            rate, row["off"], row["la"], row["2x"], row["4x"], row["la2x"], row["la4x"]))
        need(row["off"] == 0, "latency without look-ahead and oversampling is not 0")
        need(row["la2x"] == row["la"] + row["2x"] and row["la4x"] == row["la"] + row["4x"], "latencies do not add")
    seconds = [table[r]["la"] / r for r in RATES]
    lookahead = snap(float(np.median(seconds)), 0.01, 1e-5, "look-ahead latency in seconds")
    for rate in RATES:
        need(int(round(lookahead * rate)) == table[rate]["la"], "look-ahead latency is not round(seconds * rate)")
    say("   look-ahead latency = round(%.2f s x rate)" % lookahead)
    return table, lookahead


# ------------------------------------------------------------ oversampling

def kaiser_halfband(half, beta):
    n = np.arange(-half, half + 1)
    window = i0(beta * np.sqrt(np.maximum(0.0, 1.0 - (n / float(half)) ** 2))) / i0(beta)
    h = 0.5 * np.sinc(n / 2.0) * window
    h[np.abs(n) % 2 == 0] = 0.0
    h[half] = 0.5
    return h


def up_and_down(half, beta, mode):
    k = kaiser_halfband(half, beta)
    odd = k.copy()
    odd[half] = 0.0
    branch = k.copy()
    branch[np.arange(len(k)) != half] *= 0.5 / odd.sum()   # each polyphase branch has unit gain
    total = k / k.sum()                                     # unit gain as a whole
    return {"branch+total": (branch, total), "branch+branch": (branch, branch), "total+total": (total, total)}[mode]


def composite(rate_halves, beta, mode):
    """Impulse response at the host rate of up, (up, down,) down with gain 1."""
    half1 = rate_halves[0]
    u1, d1 = up_and_down(half1, beta, mode)
    if len(rate_halves) == 1:
        return (2.0 * np.convolve(u1, d1))[::2]
    u2, d2 = up_and_down(rate_halves[1], beta, mode)
    middle = (2.0 * np.convolve(u2, d2))[::2]
    return np.convolve(np.convolve(2.0 * u1, middle), d1)[::2]


def kaiser_half(stopband, transition):
    order = (stopband - 7.95) / (14.36 * transition)
    return 2 * int(round(order / 4.0))


def fit_oversampling(table):
    say("== 2. Oversampling filters (group G11: impulses through Range 0 dB, 2x and 4x)")
    halves1 = {rate: table[rate]["2x"] for rate in RATES}
    halves2 = {rate: 2 * (table[rate]["4x"] - table[rate]["2x"]) for rate in RATES}
    need(len(set(halves2.values())) == 1, "the second stage is not the same at the three rates")
    half2 = halves2[RATES[0]]
    say("   length of the first stage's branch at 44.1 / 48 / 96 kHz: %s; second stage: %d" % (
        [halves1[r] for r in RATES], half2))
    # The window: Kaiser's beta, fitted to the 2x impulse response at each rate.
    betas = []
    for rate in RATES:
        target, lat = impulse_response(rate, "cla_rng0_os2x")

        def residual(q, rate=rate, target=target):
            return composite([halves1[rate]], q[0], "branch+total") - target

        fit = least_squares(residual, [8.0], xtol=1e-14, ftol=1e-14, gtol=1e-14)
        betas.append(float(fit.x[0]))
        say("   %6d Hz: Kaiser beta %.5f, largest error against the recording %.2e" % (rate, fit.x[0], np.max(np.abs(fit.fun))))
    beta = float(np.median(betas))
    stopband = beta / 0.1102 + 8.7      # Kaiser's formula for beta, turned round
    say("   median beta %.5f = Kaiser's formula for a stop band of %.3f dB" % (beta, stopband))
    stopband = snap(stopband, 90.0, 0.05, "stop-band figure")
    beta = 0.1102 * (stopband - 8.7)
    # Which scaling of the two filters: tried against 2x and 4x at the three rates.
    best = None
    for mode in ("branch+total", "branch+branch", "total+total"):
        worst = 0.0
        for rate in RATES:
            for setting, halves in (("cla_rng0_os2x", [halves1[rate]]), ("cla_rng0_os4x", [halves1[rate], half2])):
                target, lat = impulse_response(rate, setting)
                model = composite(halves, beta, mode)
                worst = max(worst, float(np.max(np.abs(model[:len(target)] - target[:len(model)]))))
        say("   scaling %-14s: largest error over 2x and 4x at the three rates %.2e" % (mode, worst))
        if best is None or worst < best[0]:
            best = (worst, mode)
    need(best[1] == "branch+total" and best[0] < 5e-7,
         "the interpolator-branch / decimator-total scaling no longer fits best (GatePath.cpp uses it)")
    # The rule for the length: Kaiser's order estimate, to the nearest multiple of four.
    # First stage: pass band up to an edge E, stop band from rate - E. Which E gives the lengths seen?
    lo, hi = 0.0, 1e9
    for rate in RATES:
        order = 2 * halves1[rate]
        t_hi = (stopband - 7.95) / (14.36 * (order - 2.0))     # widest transition that still rounds to this order
        t_lo = (stopband - 7.95) / (14.36 * (order + 2.0))
        lo = max(lo, (rate - t_hi * 2.0 * rate) / 2.0)
        hi = min(hi, (rate - t_lo * 2.0 * rate) / 2.0)
    say("   pass-band edges that give these three lengths: %.0f to %.0f Hz" % (lo, hi))
    edge = 1000.0 * round(0.5 * (lo + hi) / 1000.0)
    need(lo < edge < hi, "no whole-kilohertz pass-band edge explains the three lengths")
    for rate in RATES:
        need(kaiser_half(stopband, (rate - 2.0 * edge) / (2.0 * rate)) == halves1[rate], "length rule fails at %d" % rate)
    order2 = 2 * half2
    t2_lo = (stopband - 7.95) / (14.36 * (order2 + 2.0))
    t2_hi = (stopband - 7.95) / (14.36 * (order2 - 2.0))
    say("   second stage: transition widths that give its length: %.4f to %.4f of its output rate" % (t2_lo, t2_hi))
    transition2 = 0.25
    need(t2_lo < transition2 < t2_hi and kaiser_half(stopband, transition2) == half2, "0.25 does not give the second stage's length")
    say("   chosen: stop band %.1f dB, first-stage edge %.0f Hz, second-stage transition %.2f" % (stopband, edge, transition2))
    return stopband, edge, transition2


# ------------------------------------------------------------ probe gains

PROBE_PEAK = 10.0 ** (-12.0 / 20.0)


def probe_gain(rate, setting, key):
    y = P.recording(rate, setting, "probe_quad__key-" + key)
    return np.sqrt(y[:, 0] ** 2 + y[:, 1] ** 2) / PROBE_PEAK


def fit_trigger_lag(table):
    say("== 3. Trigger against audio with oversampling (group G8, probe recordings, key tstep, 48 kHz)")
    rate = 48000
    up = 8
    reference = probe_gain(rate, "cla_expon_scext", "tstep")
    start = P.segments()[str(rate)]["tstep"]["segments"][1]["start"]
    lo, hi = start - 50, start + 200
    lags = []
    for setting, factor in (("cla_os2x_expon_scext", 2), ("cla_os4x_expon_scext", 4)):
        lat = P.latency(rate, setting, "probe_quad__key-tstep")
        g = probe_gain(rate, setting, "tstep")
        a = resample_poly(g[lo - 200:hi + 200 + lat + 8], up, 1)
        b = resample_poly(reference[lo - 200:hi + 200], up, 1)
        best = None
        for q in range((lat - 2) * up, (lat + 3) * up + 1):
            d = a[200 * up + q:200 * up + q + (hi - lo) * up] - b[200 * up:200 * up + (hi - lo) * up]
            err = float(np.sqrt(np.mean(d * d)))
            if best is None or err < best[0]:
                best = (err, q / up)
        extra = (best[1] - lat) * factor
        lags.append(extra)
        say("   %-22s opening seen %.3f samples after the key (latency %d): %.2f samples late at %dx" % (
            setting, best[1], lat, extra, factor))
    need(abs(lags[0] - 1.0) < 0.26 and abs(lags[1] - 3.0) < 0.51, "the trigger lag is not one output sample per stage")
    say("   one output sample per stage: 1 at 2x, 2 + 1 = 3 at 4x")
    return 1


def fit_lookahead(lookahead_seconds):
    say("== 4. Look-ahead time to samples (groups G8 and R2-A5, probe recordings)")
    index = P.index()
    worst = 0.0
    floors = rounds = total = 0
    minimum = None
    for rate in RATES:
        for la in (0.1, 0.5, 1.23, 2.0, 3.3, 5.0, 7.77, 10.0):
            text = ("%g" % la)
            setting = "cla_laenon_la%s_expon_scext" % text
            key = None
            for candidate in ("tstep", "tburst"):
                name = "probe_quad__key-" + candidate
                if P.has(rate, setting, name) and P.has(rate, "cla_expon_scext", name):
                    key = candidate
                    break
            if key is None:
                continue
            g = probe_gain(rate, setting, key)
            g0 = probe_gain(rate, "cla_expon_scext", key)
            lat = P.latency(rate, setting, name)
            n = len(P.signal(rate, key)) - 2 * lat - 100      # stop before the key file ends
            exact = la * rate / 1000.0
            best = None
            for s in range(max(0, int(exact) - 2), int(exact) + 4):
                err = float(np.max(np.abs(g[lat + lat:lat + n] - g0[s + lat:s + n])))
                if best is None or err < best[0]:
                    best = (err, s)
            worst = max(worst, best[0])
            total += 1
            limit = lat - 1
            floors += best[1] == min(int(math.floor(exact + 1e-4)), limit)
            rounds += best[1] == min(int(round(exact)), limit)
            if int(math.floor(exact + 1e-4)) >= lat:
                minimum = lat - best[1]
            say("   %6d Hz, %5.2f ms = %8.3f samples: the gain is %d samples early (error %.1e)" % (rate, la, exact, best[1], best[0]))
    say("   index lines: %d" % len(index))
    need(total >= 2 and worst < 1e-6, "look-ahead is not a plain shift of the gain")
    need(floors == total, "the look-ahead is not rounded down (%d of %d; nearest would explain %d)" % (floors, total, rounds))
    need(minimum == 1, "at 10 ms the trigger is not exactly one sample late")
    say("   rounded down in all %d cases (to the nearest would explain %d); never closer than 1 sample to the audio" % (total, rounds))
    return 1


# ------------------------------------------------------------ key filters

def butter_section(kind, corner, rate, q):
    k = math.tan(math.pi * corner / rate)
    norm = 1.0 / (1.0 + k / q + k * k)
    b = [k * k * norm, 2.0 * k * k * norm, k * k * norm] if kind == "lp" else [norm, -2.0 * norm, norm]
    return b, [1.0, 2.0 * (k * k - 1.0) * norm, (1.0 - k / q + k * k) * norm]


def run_key_filters(x, rate, hp, lp, sections, q):
    y = x
    for kind, corner in (("hp", hp), ("lp", lp)):
        if corner is None:
            continue
        b, a = butter_section(kind, corner, rate, q)
        for _ in range(sections):
            y = lfilter(b, a, y)
    return y


def fit_key_filters():
    say("== 5. Key filters (group G7a: impulses heard through Listen to Key)")
    index = P.index()
    cases = []
    for r in index.values():
        if r["group"].startswith("G7a") and r["recording"].endswith("/impulse.wav") and "os4x" not in r["setting"]:
            hp = lp = None
            for part in r["setting"].split("_"):
                if part.startswith("hp") and part[2:].replace(".", "").isdigit():
                    hp = float(part[2:])
                if part.startswith("lp") and part[2:].replace(".", "").isdigit():
                    lp = float(part[2:])
            if (hp or lp) and not (hp and lp and hp > lp):
                cases.append((int(r["rate"]), r["setting"], hp, lp))
    cases.sort()
    need(len(cases) >= 10, "too few Listen to Key impulse recordings")
    # How many identical sections: the one that fits best with its own best Q.
    scores = {}
    for sections in (1, 2, 3, 4, 5, 6):
        errs = []
        for rate, setting, hp, lp in cases[:6]:
            x = P.signal(rate, "impulse")[:, 0]
            y = P.recording(rate, setting, "impulse")[:len(x), 0]

            def cost(q):
                return float(np.sum((run_key_filters(x, rate, hp, lp, sections, q) - y) ** 2))

            fit = minimize_scalar(cost, bounds=(0.3, 2.0), method="bounded", options={"xatol": 1e-10})
            errs.append(10.0 * math.log10(max(fit.fun, 1e-300) / float(np.sum(y * y))))
        scores[sections] = float(np.max(errs))
        say("   %d sections in series: worst error %.1f dB" % (sections, scores[sections]))
    sections = min(scores, key=scores.get)
    need(sections == 4 and scores[4] < -100.0, "four sections no longer fit best")
    qs = []
    worst = -999.0
    for rate, setting, hp, lp in cases:
        x = P.signal(rate, "impulse")[:, 0]
        y = P.recording(rate, setting, "impulse")[:len(x), 0]

        def cost(q):
            return float(np.sum((run_key_filters(x, rate, hp, lp, sections, q) - y) ** 2))

        fit = minimize_scalar(cost, bounds=(0.5, 1.0), method="bounded", options={"xatol": 1e-12})
        err = 10.0 * math.log10(max(cost(math.sqrt(0.5)), 1e-300) / float(np.sum(y * y)))
        qs.append(float(fit.x))
        worst = max(worst, err)
        say("   %6d %-34s fitted Q %.6f; error with Q = 0.707107: %.1f dB" % (rate, setting, fit.x, err))
    q = snap(float(np.median(qs)), math.sqrt(0.5), 2e-4, "key filter Q")
    need(worst < -100.0, "the textbook section no longer fits to -100 dB")
    # The two ends of the controls leave the signal alone.
    for rate in RATES:
        if P.has(rate, "cla_expon_audon", "impulse"):
            x = P.signal(rate, "impulse")
            y = P.recording(rate, "cla_expon_audon", "impulse")[:len(x)]
            need(float(np.max(np.abs(y - x))) < 1e-7, "Listen to Key with both filters at their ends is not the input")
    # A corner set above half the rate (group R2-N: Low Pass 29700 Hz at 48 kHz): where is it held?
    rate, setting = 48000, "cla_expon_lp29700_audon"
    need(P.has(rate, setting, "impulse"), "the Low Pass 29700 Hz recording is missing")
    x = P.signal(rate, "impulse")[:, 0]
    y = P.recording(rate, setting, "impulse")[:len(x), 0]

    def held(log_k):
        b, a = butter_section("lp", math.atan(math.exp(log_k)) / math.pi * rate, rate, q)
        m = x
        for _ in range(sections):
            m = lfilter(b, a, m)
        return float(np.sum((m - y) ** 2))

    fit = minimize_scalar(held, bounds=(0.0, 8.0), method="bounded", options={"xatol": 1e-12})
    share = math.atan(math.exp(fit.x)) / math.pi
    err = 10.0 * math.log10(max(fit.fun, 1e-300) / float(np.sum(y * y)))
    say("   Low Pass 29700 Hz at 48 kHz acts as a corner at %.5f of the rate (error %.1f dB)" % (share, err))
    share = snap(share, 0.49, 2e-4, "highest corner as a share of the rate")
    need(err < -85.0, "the held corner does not fit")
    if P.has(96000, setting, "impulse"):
        x = P.signal(96000, "impulse")[:, 0]
        y = P.recording(96000, setting, "impulse")[:len(x), 0]
        e = run_key_filters(x, 96000, None, 29700.0, sections, q) - y
        need(10.0 * math.log10(float(np.sum(e * e)) / float(np.sum(y * y))) < -100.0, "Low Pass 29700 Hz at 96 kHz is not a plain 29700 Hz corner")
    say("   %d sections, Q %.8f (second-order Butterworth, bilinear with pre-warped corner); out of circuit at 5 Hz / 30000 Hz" % (sections, q))
    return sections, round(q, 8), share


# ------------------------------------------------------------ mid/side, pans

def open_matrix(rate, setting):
    """Least-squares 2 x 2 matrix from input to output over a stretch of
    `stereo` in which the Classic gate is fully open."""
    x = P.signal(rate, "stereo")
    y = P.recording(rate, setting, "stereo")
    lat = P.latency(rate, setting, "stereo")
    a, b = 340000, 359000
    m, *_ = np.linalg.lstsq(x[a:b], y[a + lat:b + lat], rcond=None)
    return m


def fit_mid_side():
    say("== 6. Mid/side and pans (groups G6 and G7a, 48 kHz, signal `stereo`)")
    rate = 48000
    x = P.signal(rate, "stereo")
    y = P.recording(rate, "cla_expon_chms_scLmix-1_scRmix1_audon", "stereo")
    n = len(x)
    m, *_ = np.linalg.lstsq(x, y[:n], rcond=None)
    say("   Listen to Key, Mid/Side, unlinked: left out = %.4f L %+.4f R, right out = %.4f L %+.4f R" % (m[0, 0], m[1, 0], m[0, 1], m[1, 1]))
    scale = snap(float(np.mean([m[0, 0], m[1, 0], -m[0, 1], m[1, 1]])), 0.5, 1e-5, "mid/side scale")
    need(m[0, 1] < 0 < m[1, 1], "side is not right minus left")
    checks = [("cla_expon_inpan-0.5", [[1, 0], [0, 0.5]]), ("cla_expon_inpan0.5", [[0.5, 0], [0, 1]]),
              ("cla_expon_outpan1", [[0, 0], [0, 1]]), ("cla_expon_wetpan-1", [[1, 0], [0, 0]]),
              ("cla_expon_chms_inpan-0.5", [[0.75, 0.25], [0.25, 0.75]]), ("cla_expon_chms_outpan1", [[0.5, -0.5], [-0.5, 0.5]]),
              ("cla_expon_dry0_drypan-1", [[2, 0], [0, 1]]), ("cla_expon_chms_dry0_drypan1", [[1.5, -0.5], [-0.5, 1.5]]),
              ("cla_expon_chms_scLmix-1_scRmix1_wetpan0.25_inpan0.5_outpan-0.5", [[0.4375, -0.0625], [-0.0625, 0.4375]])]
    worst = 0.0
    for setting, expected in checks:
        m = open_matrix(rate, setting)
        worst = max(worst, float(np.max(np.abs(m - np.array(expected, dtype=float).T))))
    need(worst < 1e-5, "a pan matrix differs from the straight-line pan law by %.2e" % worst)
    say("   mid = %.1f (L + R), side = %.1f (R - L); pans lower one channel in a straight line, in mid/side when that is on (largest deviation %.1e)" % (scale, scale, worst))
    return scale


# ------------------------------------------------------------ changes while playing

def live_events(rate, setting, name):
    rel = "recordings_live/%d/%s/%s.wav" % (rate, setting, name)
    row = P.index()[rel]
    return P.read(rel)[0], json.loads(row["events"]), int(row["reported_latency"])


def fit_ramps():
    say("== 7. Changes while playing (LIVE groups, probe recordings)")
    level_steps, pan_steps = {}, {}
    for rate in RATES:
        setting = "cla_base_live_out"
        if ("recordings_live/%d/%s/probe_quad.wav" % (rate, setting)) not in P.index():
            continue
        y, events, lat = live_events(rate, setting, "probe_quad")
        x = P.signal(rate, "probe_quad")
        for e in events:
            at = e["appliedBeforeBlockStartingAt"]
            what = list(e["setText"].keys())[0]
            span = int(0.2 * rate)
            for channel in (0, 1):
                xs = x[at:at + span, channel]
                ok = np.abs(xs) > 0.05
                k = np.where(ok, y[at:at + span, channel] / np.where(ok, xs, 1.0), np.nan)
                v = k[ok]
                if abs(v[-1] - v[0]) < 1e-3:
                    continue
                ii = np.arange(span)
                inside = ok & (np.abs(k - v[0]) > 1e-4 * abs(v[-1] - v[0])) & (np.abs(k - v[-1]) > 1e-4 * abs(v[-1] - v[0]))
                slope = np.polyfit(ii[inside], k[inside], 1)[0]
                steps = (v[-1] - v[0]) / slope
                if what == "Output Level":
                    level_steps.setdefault(rate, []).append(steps)
                elif e["setText"][what] in ("-1", "0") and abs(abs(v[-1] - v[0]) - 1.0) < 1e-3 and steps > 0.015 * rate:
                    pan_steps.setdefault(rate, []).append(steps)
    need(48000 in level_steps and 48000 in pan_steps, "no live Output Level / Pan recording at 48 kHz")
    for rate in sorted(level_steps):
        say("   %6d Hz: an Output Level change takes %s samples; an Output Pan change %s" % (
            rate, ["%.1f" % v for v in level_steps[rate]], ["%.1f" % v for v in pan_steps.get(rate, [])]))
    level_seconds = snap(float(np.median([np.median(v) + 1.0 for v in level_steps.values()]) / 1.0 /
                               np.median([r for r in level_steps])), 0.15, 2e-4, "level ramp seconds")
    for rate, v in level_steps.items():
        need(abs(np.median(v) - (round(level_seconds * rate) - 1)) < 1.5, "level ramp is not %.2f s less one sample at %d" % (level_seconds, rate))
    pan_seconds = snap(float(np.median([np.median(v) / r for r, v in pan_steps.items()])), 0.02, 2e-4, "pan ramp seconds")
    say("   levels: straight line over %.2f s less 1 sample; pans: straight line over %.2f s" % (level_seconds, pan_seconds))
    return level_seconds, 1, pan_seconds


def fit_bypass_and_listen():
    say("== 8. Bypass and Listen to Key switched while playing (LIVE group, 48 kHz, music_drums)")
    rate = 48000
    x = P.signal(rate, "music_drums")[:, 0]
    fades, waits = [], {}
    for setting, base in (("cla_base_live_byp", "cla_base"), ("cla_os4x_live_byp", "cla_os4x"), ("cla_laenon_la10_live_byp", "cla_laenon_la10")):
        y, events, lat = live_events(rate, setting, "music_drums")
        y = y[:, 0]
        never = P.recording(rate, base, "music_drums")[:, 0]
        for e in events:
            at = e["appliedBeforeBlockStartingAt"]
            n = np.arange(0, 4000)
            late = x[at + n - lat]
            if e["setText"]["Bypass"] == "Bypassed":
                den = late - never[at + n]
                ok = np.abs(den) > 1e-3
                w = (y[at + n] - never[at + n])[ok] / den[ok]
                idx = n[ok]
                inside = (w > 0.05) & (w < 0.95)
                slope, offset = np.polyfit(idx[inside], w[inside], 1)
                fades.append(1.0 / slope)
                need(abs(offset) < 2e-3, "the fade into bypass does not start at the change")
            else:
                diff = np.nonzero(np.abs(y[at + n] - late) > 1e-9)[0]
                if len(diff):
                    waits.setdefault(lat, []).append(int(diff[0]) - 1)
    fade = float(np.median(fades))
    say("   fade into bypass: straight line over %.1f samples" % fade)
    fade_seconds = snap(fade / rate, 0.05, 2e-4, "bypass fade seconds")
    say("   leaving bypass: the fade starts this many samples after the change, by latency: %s" % {k: sorted(set(v)) for k, v in sorted(waits.items())})
    grid = 64
    for lat, v in waits.items():
        need(all(w == (lat + grid - 1) // grid * grid for w in v), "the wait before the fade back is not the latency rounded up to %d" % grid)
    # Listen to Key switched on: a straight cross-fade.
    y, events, lat = live_events(rate, "cla_expon_hp1000_live_aud", "music_drums")
    full = P.signal(rate, "music_drums")
    key = 0.5 * (full[:, 0] + full[:, 1])
    filtered = run_key_filters(key, rate, 1000.0, None, 4, math.sqrt(0.5))
    never = P.recording(rate, "cla_expon_hp1000", "music_drums")[:, 0]
    at = events[0]["appliedBeforeBlockStartingAt"]
    n = np.arange(0, 3000)
    den = filtered[at + n] - never[at + n]
    ok = np.abs(den) > 1e-3
    w = (y[at + n, 0] - never[at + n])[ok] / den[ok]
    idx = n[ok]
    inside = (w > 0.05) & (w < 0.95)
    slope, offset = np.polyfit(idx[inside], w[inside], 1)
    say("   Listen to Key switched on: straight cross-fade over %.1f samples" % (1.0 / slope))
    listen_seconds = snap(1.0 / slope / rate, 0.02, 2e-4, "listen fade seconds")
    return fade_seconds, grid, listen_seconds


# ------------------------------------------------------------ the header

HEADER = """#pragma once
// GENERATED by fit/path_pipeline.py from the measurement pack. Do not edit by
// hand: run the pipeline again (fit/README.md). Every number below was found
// by a fitting script that reads the recordings; the comment on each line
// says which recordings and how well it fits.
namespace adig::path::fitted
{{
// Oversampling filters: Kaiser-window half-band low-passes (textbook design).
// Stop-band figure of the Kaiser formula, from the window shape fitted to the
// oversampled impulse recordings (group G11) at 44.1, 48 and 96 kHz.
inline constexpr double oversamplingStopbandDb = {stopband:.1f};
// Edge of the pass band of the first stage, from the filter lengths that the
// reported latencies give at the three rates.
inline constexpr double oversamplingPassbandHz = {edge:.1f};
// Transition width of the second stage as a fraction of its output rate.
inline constexpr double oversamplingStage2Transition = {transition2:.2f};
// Each stage delays the trigger by this many of its output samples more than
// the audio (group G8, probe recordings with Oversampling 2x and 4x).
inline constexpr int triggerLagPerStage = {lag};
// Look-ahead: the audio is late by this long; the trigger is never less than
// minimumTriggerDelay samples late (groups G4, G8, R2-A5 and the latency table).
inline constexpr double lookaheadSeconds = {lookahead:.2f};
inline constexpr int minimumTriggerDelay = {minimum};
// Key filters: identical second-order sections in series (group G7a).
inline constexpr int keyFilterSections = {sections};
inline constexpr double keyFilterQ = {q:.8f};
// A corner frequency set above this share of the rate is held there (group R2-N).
inline constexpr double keyFilterTopShareOfRate = {top_share:.2f};
// Mid/side: mid = scale * (L + R), side = scale * (R - L) (groups G6, G7a).
inline constexpr double midSideScale = {scale:.1f};
// Changes while playing (LIVE groups): straight-line moves.
inline constexpr double levelRampSeconds = {level:.2f};
inline constexpr int levelRampShorterBy = {shorter};
inline constexpr double panRampSeconds = {pan:.2f};
inline constexpr double listenFadeSeconds = {listen:.2f};
inline constexpr double bypassFadeSeconds = {bypass:.2f};
// Leaving bypass: the fade starts after the latency, rounded up to this grid.
inline constexpr int bypassWaitGrid = {grid};
}} // namespace adig::path::fitted
"""


def main():
    table, lookahead = fit_latency()
    stopband, edge, transition2 = fit_oversampling(table)
    lag = fit_trigger_lag(table)
    minimum = fit_lookahead(lookahead)
    sections, q, top_share = fit_key_filters()
    scale = fit_mid_side()
    level, shorter, pan = fit_ramps()
    bypass, grid, listen = fit_bypass_and_listen()
    text = HEADER.format(stopband=stopband, edge=edge, transition2=transition2, lag=lag, lookahead=lookahead,
                         minimum=minimum, sections=sections, q=q, top_share=top_share, scale=scale, level=level, shorter=shorter,
                         pan=pan, listen=listen, bypass=bypass, grid=grid)
    here = os.path.dirname(os.path.abspath(__file__))
    target = os.path.join(here, "..", "Source", "GatePathFitted.h")
    for path in [target] + ([os.path.join(os.environ["GATE_OUT"], "GatePathFitted.h")] if os.environ.get("GATE_OUT") else []):
        with open(path, "w", encoding="utf-8", newline="\r\n") as f:      # the tree keeps CRLF line ends
            f.write(text)
    if os.environ.get("GATE_OUT"):
        with open(os.path.join(os.environ["GATE_OUT"], "path_pipeline_log.txt"), "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(LOG) + "\n")
    say("== written: Source/GatePathFitted.h (%d bytes)" % len(text.encode("utf-8")))


if __name__ == "__main__":
    main()
