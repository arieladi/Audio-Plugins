"""The linear parts of the modes, from the pack's low-level impulse responses.

Source: recordings/<rate>/os0_m<n>_soft0/impulse.wav (oversampling choice 0:
no oversampler in the way) and signals/<rate>/impulse.wav, at 44.1, 48 and
96 kHz. The 0.01 impulse at 0.5 s stays in the straight part of the curve of
Tape and Amp (checked: the 0.5 impulse scales the same response by 50), so its
response is the mode's whole linear chain. For the modes whose curve is not
straight at that level (Valve, Diode A/B, Speaker) the response is
(curve secant) x (high-pass after the curve), and only the high-pass corner is
taken from it.

Fitted per rate, then averaged over the three rates; each value is then
rounded to the fewest significant digits (2..6) whose chain fits every rate
within 1.05 x the error of the unrounded fit ("snapping": the reference's
design values are evidently round; the rounding is only kept where the data
cannot tell the difference).

Output: out/linear.json
"""
import json
import os
import sys

import numpy as np
from scipy.optimize import least_squares
from scipy.signal import lfilter

import rbj
from lsfit import hp_coeffs
from shapemodel import hp_bilinear
from fitlib import recording, signal

N = 12000
RATES = (44100, 48000, 96000)
OUT = os.environ.get('FIT_OUT', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'gen'))


def small_h(mode1, rate):
    x = signal(rate, 'impulse')
    y = recording(rate, f'os0_m{mode1}_soft0', 'impulse')[:, 0]
    i1 = int(np.nonzero(np.abs(x - 0.01) < 1e-9)[0][0])
    return y[i1:i1 + N] / 0.01


def cascade(*ba):
    b, a = np.array([1.0]), np.array([1.0])
    for bb, aa in ba:
        b, a = np.polymul(b, bb), np.polymul(a, aa)
    return b, a


def unit():
    u = np.zeros(N)
    u[0] = 1
    return u


def chain(kind, p, rate):
    if kind == 'post':  # scale, post high-pass
        return p[0] * lfilter(*hp_coeffs(p[1], rate), unit())
    if kind == 'amp':  # gain dB, pre high-pass, post high-pass
        b, a = cascade(hp_bilinear(p[1], rate), hp_coeffs(p[2], rate))
        return 10 ** (p[0] / 20) * lfilter(b, a, unit())
    if kind == 'tape':  # gain dB, hp, bell hz q db, shelf hz q db, post hp
        g, f1, fb, qb, gb, fs_, qs, gs, fp = p
        b, a = cascade(hp_bilinear(f1, rate), rbj.peaking(fb, qb, gb, rate), rbj.highshelf(fs_, qs, gs, rate),
                       hp_coeffs(fp, rate))
        return 10 ** (g / 20) * lfilter(b, a, unit())
    raise ValueError(kind)


START = {'post': [1.0, 10.0], 'amp': [3.0, 100.0, 10.0], 'tape': [1.5, 30, 7500, 0.78, -1, 10000, 0.7, 2, 10]}
NAMES = {'post': ['scale', 'post_hz'], 'amp': ['gain_db', 'pre_hz', 'post_hz'],
         'tape': ['gain_db', 'pre_hz', 'bell_hz', 'bell_q', 'bell_db', 'shelf_hz', 'shelf_q', 'shelf_db', 'post_hz']}


def fit(kind, mode1):
    per_rate = []
    errs = []
    for rate in RATES:
        h = small_h(mode1, rate)
        p0 = list(START[kind])
        if kind == 'post':
            p0[0] = h[0]
        r = least_squares(lambda p: chain(kind, p, rate) - h, p0, x_scale='jac', xtol=1e-15, ftol=1e-15, gtol=1e-15)
        per_rate.append(r.x)
        errs.append(np.max(np.abs(r.fun)))
    mean = np.mean(per_rate, axis=0)

    def worst(p):
        return max(np.max(np.abs(chain(kind, p, rate) - small_h(mode1, rate))) for rate in RATES)

    base = worst(mean)
    snapped = mean.copy()
    names = NAMES[kind]
    for i, nm in enumerate(names):
        if nm == 'scale':
            continue
        for digits in range(2, 7):
            v = float(f'{mean[i]:.{digits}g}')
            trial = snapped.copy()
            trial[i] = v
            if worst(trial) <= 1.05 * base:
                snapped[i] = v
                break
    return dict(kind=kind, per_rate=[list(map(float, p)) for p in per_rate], mean=list(map(float, mean)),
                worst_err_mean=float(base), snapped=list(map(float, snapped)), worst_err_snapped=float(worst(snapped)),
                names=names)


def main():
    os.makedirs(OUT, exist_ok=True)
    res = {}
    for mode1 in (3, 5, 6, 8):
        res[str(mode1)] = fit('post', mode1)
    res['4'] = fit('tape', 4)
    res['7'] = fit('amp', 7)
    for k, v in res.items():
        print(k, v['kind'], dict(zip(v['names'], v['snapped'])), 'err %.2e -> %.2e' % (v['worst_err_mean'], v['worst_err_snapped']))
    json.dump(res, open(os.path.join(OUT, 'linear.json'), 'w'), indent=1)


if __name__ == '__main__':
    main()
