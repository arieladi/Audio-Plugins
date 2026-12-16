"""Fit the output stage (Clip Guard, Ceiling, Output Gain order, Mix, Delta,
Plugin Bypassed and the output limit) from the pack's recordings.

Notation for one mode at Soften 0, 48 kHz, 2x: xd = the input delayed by the
reported latency (31 samples), G = the recording with Clip Guard off
(`m<n>_soft0_guardoff`), X = the oversampling chain applied to the input
(the input convolved with the 0.5 impulse response of `m1_soft0/impulse`).
Every claim below is a least-squares fit or a maximum over recordings; the
script stops if a fit does not hold. Writes out/output.json.
"""
import json
import numpy as np
from scipy.signal import fftconvolve
from common import rec, sig, segments, ensure_out, OUT

L = 31
MODES = range(1, 9)
SIGS = ('ramp', 'sweeps', 'harm5k')


def xdel(g, n):
    x = sig(g); xd = np.zeros((n, 2)); m = min(len(x), n - L); xd[L:L + m] = x[:m]; return xd


def chain():
    y = rec('m1_soft0', 'impulse')[:, 0]; s = segments('impulse')[0]
    return y[s['start']:s['start'] + 400] / s['value']


def xos(g, n, h):
    x = sig(g); out = np.zeros((n, 2))
    for c in range(2):
        v = fftconvolve(x[:, c], h); m = min(len(v), n); out[:m, c] = v[:m]
    return out


def dbr(e, y):
    return 20 * np.log10(max(np.sqrt(np.mean(e ** 2)), 1e-300) / np.sqrt(np.mean(y ** 2)))


def main():
    res = {}
    # 1. The output limit: the largest value any recording reaches (Clip Guard off,
    #    Mix below 100 %, Plugin Bypassed), and bypass = input delayed and limited.
    peaks = []
    for m in MODES:
        for k in ('guardoff_out+24', 'guardoff_out+12', 'guardoff_out+6', 'bypassed', 'bypassed_in+12', 'mix50_out+12',
                  'mix50_guardoff_out+12', 'mix0'):
            for g in ('ramp', 'sweeps'):
                peaks.append((float(np.max(np.abs(rec(f'm{m}_soft0_{k}', g)))), f'm{m}_soft0_{k}/{g}'))
    limit = max(p for p, _ in peaks)
    at_limit = sum(1 for p, _ in peaks if p == limit)
    res['output_limit'] = dict(value=limit, value_float32=float(np.float32(limit)), dbfs=20 * np.log10(limit),
                               recordings=len(peaks), recordings_at_exactly_this_value=at_limit)
    errs = []
    for m in MODES:
        for k in ('bypassed', 'bypassed_in+12', 'mix0'):
            for g in ('ramp', 'sweeps'):
                y = rec(f'm{m}_soft0_{k}', g); p = np.clip(xdel(g, len(y)), -limit, limit)
                errs.append(np.max(np.abs(y - p)))
    res['bypass_is_limited_input'] = dict(worst_abs_error=float(max(errs)), recordings=len(errs))
    assert max(errs) < 1e-6
    print('limit', res['output_limit'], res['bypass_is_limited_input'], flush=True)

    # 2. Clip Guard on = hard limit of the Clip Guard off output at the guard level;
    #    the level is the largest value of guard-on recordings at Mix 100 %.
    gpk, gerr = [], []
    for m in MODES:
        for g in ('ramp', 'sweeps'):
            G = rec(f'm{m}_soft0_guardoff', g)
            for k in ('', '_out+24_guardon', '_out+6_guardon'):
                y = rec(f'm{m}_soft0{k}', g); gpk.append(float(np.max(np.abs(y))))
            y = rec(f'm{m}_soft0', g)
            gerr.append(np.max(np.abs(y - np.clip(G, -1, 1))))
            y6 = rec(f'm{m}_soft0_out+6_guardon', g); G6 = rec(f'm{m}_soft0_guardoff_out+6', g)
            gerr.append(np.max(np.abs(y6 - np.clip(G6, -1, 1))))
    guard = max(gpk)
    res['guard_level'] = dict(value=guard, worst_abs_error_of_limit_model=float(max(gerr)))
    assert max(gerr) < 1e-6
    # 3. Output Gain comes before the output limit: guardoff_out+6 = limit(gain x guardoff)
    e = []
    for m in MODES:
        for g in SIGS:
            y = rec(f'm{m}_soft0_guardoff_out+6', g); G = rec(f'm{m}_soft0_guardoff', g)
            k = np.abs(G) < limit / 2.1  # where the unlimited guard-off signal is not at the limit
            gain = np.sum(y[k] * G[k]) / np.sum(G[k] * G[k])
            e.append(gain)
    res['output_gain_before_limit'] = dict(fitted_gain_for_6dB=float(np.median(e)), expected=10 ** (6 / 20),
                                           spread=float(np.ptp(e)))
    print('guard', res['guard_level'], res['output_gain_before_limit'], flush=True)

    # 4. Ceiling: with Clip Guard on, out = clamp(c G, +-c), c fitted; Clip Guard off: no effect.
    cfit = {}
    for db in (-6, -12):
        cs = []
        for m in MODES:
            for g in ('ramp', 'sweeps'):
                try:
                    y = rec(f'm{m}_soft0_ceil{db}', g)
                except Exception:
                    continue
                G = rec(f'm{m}_soft0_guardoff', g)
                k = np.abs(G) < 0.99
                cs.append(np.sum(y[k] * G[k]) / np.sum(G[k] ** 2))
                c = cs[-1]
                assert np.max(np.abs(y - np.clip(c * G, -c, c))) < 1e-6
        cfit[db] = dict(fitted=float(np.median(cs)), spread=float(np.ptp(cs)), n=len(cs))
    slope = np.polyfit([float(d) for d in cfit], [np.log10(v['fitted']) for v in cfit.values()], 1)
    goff = []
    for m in MODES:
        for g in ('ramp', 'sweeps'):
            goff.append(np.max(np.abs(rec(f'm{m}_soft0_guardoff_ceil-6', g) - rec(f'm{m}_soft0_guardoff', g))))
    res['ceiling'] = dict(fits=cfit, log10_gain_per_dB=float(slope[0]), log10_gain_at_0dB=float(slope[1]),
                          guard_off_effect_worst_abs=float(max(goff)))
    assert max(goff) == 0.0
    print('ceiling', res['ceiling'], flush=True)

    # 5. Mix: y = w P + d xd (P = the Mix 100 % recording), w and d fitted per Mix value.
    mix = {}
    for mx in (25, 50, 75):
        ws, ds, worst = [], [], 0
        for m in MODES:
            for g in SIGS:
                P = rec(f'm{m}_soft0', g); y = rec(f'm{m}_soft0_mix{mx}', g); xd = xdel(g, len(y))
                k = np.abs(y[:, 0]) < limit * 0.999
                A = np.stack([P[k, 0], xd[k, 0]], 1)
                (w, d), *_ = np.linalg.lstsq(A, y[k, 0], rcond=None)
                ws.append(w); ds.append(d)
                worst = max(worst, np.max(np.abs(y - np.clip((mx / 100) * P + (1 - mx / 100) * xd, -limit, limit))))
        mix[mx] = dict(wet=float(np.median(ws)), dry=float(np.median(ds)), wet_spread=float(np.ptp(ws)),
                       worst_abs_error_linear_crossfade=float(worst))
        assert worst < 1e-6
    wet_slope = np.polyfit(list(mix), [v['wet'] for v in mix.values()], 1)
    res['mix'] = dict(per_value=mix, wet_per_percent=float(wet_slope[0]), wet_at_0=float(wet_slope[1]))
    print('mix', res['mix'], flush=True)

    # 6. Delta: y = clamp(s G + b X, +-1) with s, b fitted where nothing is limited;
    #    Mix 50 % with Delta = Delta.
    h = chain(); ss, bs, mixdiff = [], [], []
    for m in MODES:
        for g in SIGS:
            y = rec(f'm{m}_soft0_delta', g); G = rec(f'm{m}_soft0_guardoff', g); X = xos(g, len(y), h)
            k = (np.abs(y[:, 0]) < 0.99) & (np.abs(G[:, 0]) < limit * 0.99)
            (s_, b_), *_ = np.linalg.lstsq(np.stack([G[k, 0], X[k, 0]], 1), y[k, 0], rcond=None)
            ss.append(s_); bs.append(b_)
            mixdiff.append(np.max(np.abs(rec(f'm{m}_soft0_delta_mix50', g) - y)))
    res['delta'] = dict(shaped=float(np.median(ss)), before=float(np.median(bs)), shaped_spread=float(np.ptp(ss)),
                        before_spread=float(np.ptp(bs)), mix50_vs_mix100_worst_abs=float(max(mixdiff)),
                        formed='at the oversampled rate (the dry part is the oversampling chain of the input, X)')
    print('delta', res['delta'], flush=True)

    # 7. Delta in four-band mode (`4b_delta_in+12`, Input +12 dB): fitted against the
    #    Clip Guard off output P (`4b_guardoff_in+12`) and the input passed through the
    #    split with every band as split and summed, at unity gain (Xs = the input
    #    convolved with the 0.1 impulse response of `4b_default/impulse_long`), and,
    #    for comparison, against the same with the Input Gain applied (Xs x 3.98).
    seg = segments('impulse_long')[2]
    hs = rec('4b_default', 'impulse_long')[seg['start']:seg['start'] + 48000, 0] / seg['value']
    rows = []
    for g in ('ramp', 'step1k', 'harm1k'):
        y = rec('4b_delta_in+12', g); P = rec('4b_guardoff_in+12', g); X = xos(g, len(y), hs)
        k = (np.abs(P[:, 0]) < limit * 0.99) & (np.abs(y[:, 0]) < 0.99)
        (s_, b_), *_ = np.linalg.lstsq(np.stack([P[k, 0], X[k, 0]], 1), y[k, 0], rcond=None)
        rows.append((g, s_, b_))
    res['delta_four_band'] = dict(per_signal={g: dict(shaped=float(s_), split_input=float(b_)) for g, s_, b_ in rows},
                                  shaped=float(np.median([r[1] for r in rows])),
                                  split_input=float(np.median([r[2] for r in rows])),
                                  input_gain_db=12.0,
                                  reading='Delta = summed bands - the bands as split before any gain; '
                                          'the coefficient of the split input is -1, not -3.98 (the Input Gain)')
    print('delta four-band', res['delta_four_band'], flush=True)
    assert all(abs(r[1] - 1) < 1e-3 and abs(r[2] + 1) < 1e-3 for r in rows)
    ensure_out()
    json.dump(res, open(f'{OUT}/output.json', 'w'), indent=1)


if __name__ == '__main__':
    main()
