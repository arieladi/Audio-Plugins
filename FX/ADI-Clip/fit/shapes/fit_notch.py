"""Soft mode at Soften 0 and Threshold 0 dB: the step just above full scale.

The ramp recordings of m1_soft0 (and m1_soft0_in+6 .. in+24, which carry the
curve further) show the curve follows x up to 1, then drops by about 2.8e-3
in one sample (with the down filter's pre-ringing in front of it) and climbs
back to 1 by about x = 1.04 (pack: recordings/48000/m1_soft0/ramp.wav, rising
and falling parts agree, so it is a static curve). At Threshold -3 dB and at
Soften 10 % the ramps show a plain clamp (no step: the closed form already
meets them below -140 dB), so the step is the part of the curve that only the
(Soften 0, Threshold 0 dB) setting has.

Fitted: C(x) = f(x) - 1 for x > 1 (each polarity), a cubic Hermite on uniform
knots over [1, x_end], from the ramp samples with x > 1 + margin (the corner
itself is smeared by the oversampler and left out); C is 0 beyond x_end.

usage: python fit_notch.py   -> $FIT_OUT/notch.json
"""
import json
import os

import numpy as np

from curves import ramp_samples, rising_parts, adaptive_knots, hermite_eval
from fitlib import has_recording

OUT = os.environ.get('FIT_OUT', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'gen'))
MARGIN = 1e-3
TOL = 3e-7


def side_samples(sg):
    xs, vs = [], []
    for nm, g in (('m1_soft0', 0), ('m1_soft0_in+6', 6), ('m1_soft0_in+12', 12)):
        if not has_recording(48000, nm, 'ramp'):
            continue
        x, v = ramp_samples(nm, None, input_gain=10 ** (g / 20))
        X, V = rising_parts(x, v)[sg]
        xs.append(X)
        vs.append(V)
    X = np.concatenate(xs)
    V = np.concatenate(vs)
    o = np.argsort(X, kind='stable')
    return X[o], V[o]


def fade_limits():
    """Where the step is gone: the nearest recorded Soften above 0 at Threshold
    0 dB and the nearest recorded Threshold below 0 dB at Soften 0, each
    checked to be a plain clamp on its ramp (no sample of the HP-free ramp
    further than 1e-6 from the closed form without the step, outside the corner margins; the step is 2.6e-3). The step is
    faded out linearly towards these two settings (the pack has nothing in
    between)."""
    from fitlib import settings_index, controls
    S = settings_index()
    soft, thr = [], []
    for sid, e in S.items():
        c = controls(e['set'])
        if c['mode'] != 0 or not has_recording(48000, sid, 'ramp'):
            continue
        plain = (c['input_db'] == 0 and c['output_db'] == 0 and c['mix'] == 100 and not c['multi']
                 and abs(c['midside']) < 1e-9 and c['guard'] and c['ceil_db'] == 0 and not c['delta'] and not c['bypassed'])
        if not plain or sid.startswith(('os', 'offline', 'chk')):
            continue
        if abs(c['thr_db']) < 1e-9 and c['soften'] > 0:
            soft.append((c['soften'], sid, 1.0))
        if c['soften'] == 0 and c['thr_db'] < 0:
            thr.append((-c['thr_db'], sid, 10 ** (c['thr_db'] / 20)))
    from shapemodel import smooth
    reach = json.load(open(os.path.join(OUT, 'smooth.json')))['pade_reach']
    res = {}
    for key, lst in (('fade_soften', soft), ('fade_thr_db', thr)):
        v, sid, T = min(lst)
        s, t = (v, 0.0) if key == 'fade_soften' else (0.0, -v)
        x, y = ramp_samples(sid, None)
        for sg in (1, -1):
            X, V = rising_parts(x, y)[sg]
            m = (np.abs(X - T) > MARGIN) & (np.abs(X - min(1 - s / 100, T)) > MARGIN)
            dev = float(np.max(np.abs(V[m] - smooth(X[m], s, t, reach))))
            assert dev < 1e-6, f'{sid}: the closed form without the step misses by {dev:.2e}'
        res[key] = v if key == 'fade_soften' else -v
        print(f'{key}: {res[key]} ({sid}: the closed form without the step meets the ramp)')
    return res


def main():
    out = dict(fade_limits())
    for sg, key in ((1, 'pos'), (-1, 'neg')):
        X, V = side_samples(sg)
        C = V - 1.0
        # where the curve is back at 1 to within the recording's float step
        above = X > 1 + MARGIN
        back = np.nonzero(above & (np.abs(C) < 1.2e-7))[0]
        x_end = float(X[back[0]]) if len(back) else float(X[above][-1])
        m = above & (X <= x_end)
        # knots from 1 to x_end; the value at x_end is pinned to 0 by appending
        # zero samples just beyond it
        Xf = np.concatenate([X[m], np.linspace(x_end, x_end + 0.01, 200)])
        Cf = np.concatenate([C[m], np.zeros(200)])
        p, yk, dk, err = adaptive_knots_from(Xf, Cf, 1.0, TOL)
        out[key] = dict(u0=float(p[0]), h=float(p[1] - p[0]), y=yk.tolist(), d=dk.tolist(), x_end=float(p[-1]),
                        err=err, step_at_1=float(yk[0]))
        print(key, f'step at 1: {yk[0]:+.4e}, back at 1 by x = {x_end:.4f}, {len(p)} knots, max error {err:.2e}')
    with open(os.path.join(OUT, 'notch.json'), 'w') as f:
        json.dump(out, f, indent=1)


def adaptive_knots_from(X, V, x0, tol, start=6, max_knots=200):
    from curves import fit_hermite
    n = start
    while True:
        p = np.linspace(x0, X[-1], n)
        yk, dk = fit_hermite(X, V, p, pin0=False)
        err = float(np.max(np.abs(hermite_eval(p, yk, dk, X) - V)))
        if err <= tol or n >= max_knots:
            return p, yk, dk, err
        n = int(n * 1.25) + 1


if __name__ == '__main__':
    main()
