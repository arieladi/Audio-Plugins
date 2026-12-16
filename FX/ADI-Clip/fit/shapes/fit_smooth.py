"""The Soft (Smooth) mode: closed form chosen against the recordings.

Model: y = x for |x| <= k, k = min(1 - Soften, T); above, k + (T - k) K((|x| - k)
/ (T - k)), with K a tanh-like knee reaching 1. Candidates for K: tanh and the
Pade approximants [3/2], [5/4], [7/6], [9/8] of tanh (each held at 1 from
where it first reaches 1); candidates for the Threshold law: (a) the whole
curve scaled by T, (b) the Threshold-0 curve clamped at T, (d) the knee from
min(1 - Soften, T) to T. Each is run through the exact engine path (fitlib)
against the Smooth recordings at Soften 25..100 and Threshold 0, -3, -12 dB;
the pair with the lowest worst-case D wins. The reach of the winning
approximant (the t where it equals 1) is solved numerically.

Output: out/smooth.json
"""
import json
import os

import numpy as np
from scipy.optimize import brentq

from fitlib import settings_index, simulate, recording, dp

OUT = os.environ.get('FIT_OUT', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'gen'))

PADE = {  # numerator / denominator coefficients in t^2 (ascending), times t for the numerator
    '3/2': ([15.0, 1.0], [15.0, 6.0]),
    '5/4': ([945.0, 105.0, 1.0], [945.0, 420.0, 15.0]),
    '7/6': ([135135.0, 17325.0, 378.0, 1.0], [135135.0, 62370.0, 3150.0, 28.0]),
    '9/8': ([34459425.0, 4729725.0, 135135.0, 990.0, 1.0], [34459425.0, 16216200.0, 945945.0, 13860.0, 45.0]),
}


def pade(name):
    num, den = PADE[name]

    def raw(t):
        t2 = t * t
        return t * np.polyval(num[::-1], t2) / np.polyval(den[::-1], t2)

    reach = brentq(lambda t: raw(t) - 1.0, 0.5, 20.0)

    def k(t):
        return np.minimum(raw(np.minimum(t, reach)), 1.0)

    return k, reach


def model(knee, law):
    def f(u, fs, c):
        s = float(np.clip(np.round(c['soften']), 0, 100))
        T = 10 ** (c['thr_db'] / 20)
        a = np.abs(u)
        if law == 'scaled':
            k = 1 - s / 100
            y = T * (np.where(a / T <= k, a / T, k + (1 - k) * knee((a / T - k) / max(1 - k, 1e-12))) if k < 1 else np.minimum(a / T, 1))
        elif law == 'clamped':
            k = 1 - s / 100
            y = np.minimum(np.where(a <= k, a, k + (1 - k) * knee((a - k) / max(1 - k, 1e-12))) if k < 1 else np.minimum(a, 1), T)
        else:
            k = min(1 - s / 100, T)
            y = np.minimum(a, T) if k >= T else np.where(a <= k, a, k + (T - k) * knee((a - k) / (T - k)))
        return np.sign(u) * y
    return f


def main():
    os.makedirs(OUT, exist_ok=True)
    S = settings_index()
    tests = [(f'm1_soft{s}' + (f'_thr{t}' if t else ''), sig) for s in (25, 50, 100) for t in (0, -3, -12)
             for sig in ('step1k', 'ramp')]
    knees = {'tanh': (np.tanh, None)}
    for nm in PADE:
        knees['pade ' + nm] = pade(nm)
    results = {}
    for kn, (fn, reach) in knees.items():
        for law in ('scaled', 'clamped', 'knee'):
            worst = -999
            for sid, sig in tests:
                y = simulate(model(fn, law), 48000, S[sid], sig)
                D, P = dp(y, recording(48000, sid, sig))
                worst = max(worst, D)
            results[f'{kn} | {law}'] = worst
            print(f'{kn:10s} {law:8s} worst D {worst:7.1f} dB', flush=True)
    best = min(results, key=results.get)
    kn, law = [s.strip() for s in best.split('|')]
    reach = knees[kn][1]
    print('best:', best, 'reach', reach)
    json.dump(dict(candidates=results, best_knee=kn, best_law=law, pade_reach=reach), open(os.path.join(OUT, 'smooth.json'), 'w'), indent=1)


if __name__ == '__main__':
    main()
