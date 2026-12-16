"""Fit the four-band split from the pack's band-alone recordings.

Data: every four-band crossover set of the pack (R2-B and G6), each band
soloed (`4b_<set>_solo<b>`), signal `impulse_long.wav`, the 0.1 impulse
(-20 dBFS, far below any clipping in four-band mode at Input 0 dB). Each
band's response is divided by the oversampling chain's response (the 0.5
impulse of `m1_soft0/impulse.wav`, Smooth below its clip point, which the pack
shows is flat and memory-free), leaving the split alone, 15 Hz-20 kHz.

Models (all Linkwitz-Riley 4th order = two second-order sections of quality
Q in a row, bilinear transform with the cutoff pre-warped, at rate fs):
  tree:   middle crossover first; band1 = LP1 LP2 AP3, band2 = HP1 LP2 AP3,
          band3 = AP1 HP2 LP3, band4 = AP1 HP2 HP3
  serial: low crossover first; band1 = LP1 AP2 AP3, band2 = HP1 LP2 AP3,
          band3 = HP1 HP2 LP3, band4 = HP1 HP2 HP3
  serial-nocomp: as serial without the all-passes
Free parameters per crossover set: the three frequencies and Q; fs is 48 kHz
(host rate) or 96 kHz (the oversampled rate of the default 2x).
Writes out/split.json.
"""
import json, sys
import numpy as np
from scipy.optimize import least_squares
from common import rec, segments, ensure_out, OUT

N = 192000
SETS = {  # crossover set name -> the three crossover controls as written (Hz)
    'xodef': (100, 1000, 10000), 'xoalt': (60, 500, 5000), 'xoext': (250, 6000, 16000), 'xomin': (40, 100, 1000),
    'xolo40': (40, 1000, 10000), 'xolo150': (150, 1000, 10000), 'xolo250': (250, 1000, 10000),
    'xomid200': (100, 200, 10000), 'xomid3000': (100, 3000, 10000), 'xomid6000': (100, 6000, 10000),
    'xohi2000': (100, 1000, 2000), 'xohi5000': (100, 1000, 5000), 'xohi16000': (100, 1000, 16000),
    'xolo105': (105, 1000, 10000), 'xocross': (250, 100, 1000)}
STEPS = (10.0, 100.0, 100.0)   # display steps of the three fields (controls.md)
LOWEST = (40.0, 100.0, 1000.0)  # range starts (controls.md)


def os_chain():
    y = rec('m1_soft0', 'impulse')[:, 0]
    s = segments('impulse')[0]
    h = np.zeros(N)
    h[:4000] = y[s['start']:s['start'] + 4000] / s['value']
    return np.fft.rfft(h)


F = np.fft.rfftfreq(N, 1 / 48000)
GRID = np.unique(np.round(np.geomspace(15, 20000, 600) / (48000 / N)).astype(int))
f = F[GRID]


def sect(fc, q, fs, kind):
    w = np.tan(np.pi * fc / fs)
    z = np.exp(2j * np.pi * f / fs)
    s = (z - 1) / (z + 1) / w
    d = s * s + s / q + 1
    return 1 / d if kind == 'lp' else s * s / d


def model(p, fs, topo):
    f1, f2, f3, q = p
    L = lambda fc: sect(fc, q, fs, 'lp') ** 2
    H = lambda fc: sect(fc, q, fs, 'hp') ** 2
    A = lambda fc: L(fc) + H(fc)
    if topo == 'tree':
        return [L(f1) * L(f2) * A(f3), H(f1) * L(f2) * A(f3), A(f1) * H(f2) * L(f3), A(f1) * H(f2) * H(f3)]
    if topo == 'serial':
        return [L(f1) * A(f2) * A(f3), H(f1) * L(f2) * A(f3), H(f1) * H(f2) * L(f3), H(f1) * H(f2) * H(f3)]
    return [L(f1), H(f1) * L(f2), H(f1) * H(f2) * L(f3), H(f1) * H(f2) * H(f3)]


def measured(name, hos):
    seg = segments('impulse_long')[2]
    assert abs(seg['value'] - 0.1) < 1e-12
    out = []
    for b in range(1, 5):
        y = rec(f'4b_{name}_solo{b}', 'impulse_long')[:, 0]
        out.append((np.fft.rfft(y[seg['start']:seg['start'] + N] / seg['value']) / hos)[GRID])
    return out


def fit(meas, fs, topo, start):
    def res(p):
        m = model(p, fs, topo)
        r = np.concatenate([mm - me for mm, me in zip(m, meas)])
        return np.concatenate([r.real, r.imag])
    x0 = np.array(list(start) + [0.7])
    r = least_squares(res, x0, x_scale=np.array([*start, 1.0]), xtol=1e-14, ftol=1e-14, gtol=1e-14, max_nfev=2000)
    worst = np.max(np.abs(res(r.x)))
    return r.x, worst


def main():
    hos = os_chain()
    results = {}
    for name, written in SETS.items():
        meas = measured(name, hos)
        # the field shows (and is expected to use) the written value rounded to its step
        shown = tuple(lo + st * np.floor((w - lo) / st + 0.5) for w, st, lo in zip(written, STEPS, LOWEST))
        row = dict(written=written, shown=shown, fits={})
        for fs in (48000.0, 96000.0):
            for topo in ('tree', 'serial', 'serial-nocomp'):
                p, worst = fit(meas, fs, topo, shown)
                row['fits'][f'{topo}@{int(fs)}'] = dict(f1=p[0], f2=p[1], f3=p[2], q=p[3], worst_abs_error=worst,
                                                        worst_error_db=20 * np.log10(worst))
        best = min(row['fits'], key=lambda k: row['fits'][k]['worst_abs_error'])
        row['best'] = best
        results[name] = row
        b = row['fits'][best]
        print(f"{name:10s} shown {shown} best {best:18s} f=({b['f1']:.3f}, {b['f2']:.3f}, {b['f3']:.3f}) Q={b['q']:.6f} "
              f"worst {b['worst_error_db']:.1f} dB | " +
              ' '.join(f"{k}:{v['worst_error_db']:.0f}" for k, v in row['fits'].items()), flush=True)
    bests = {r['best'] for r in results.values()}
    assert len(bests) == 1, f'no single best model: {bests}'
    best = bests.pop()
    topo, fs = best.split('@')
    qs = np.array([r['fits'][best]['q'] for r in results.values()])
    rel = np.array([[r['fits'][best][k] / s - 1 for k, s in zip(('f1', 'f2', 'f3'), r['shown'])] for r in results.values()])
    # Q: the fitted values against the closed forms of the common crossover designs
    candidates = {'1/sqrt(2) (Butterworth)': 1 / np.sqrt(2), '1/2': 0.5, '1/sqrt(3)': 1 / np.sqrt(3)}
    qname = min(candidates, key=lambda k: abs(candidates[k] - np.median(qs)))
    q_spread = float(np.max(np.abs(qs - candidates[qname])))
    summary = dict(topology=topo, rate=('oversampled' if fs == '96000' else 'host'), fit_rate_hz=float(fs),
                   q_fitted_median=float(np.median(qs)), q_fitted_max_deviation=q_spread, q_closed_form=qname,
                   q=float(candidates[qname]), frequency_vs_shown_max_rel_error=float(np.max(np.abs(rel))),
                   frequencies='the values shown in the fields (written value rounded to the field step), used as given, also crossed')
    assert q_spread < 1e-3, 'fitted Q is not one of the closed forms'
    assert np.max(np.abs(rel)) < 1e-3, 'fitted frequencies do not equal the shown values'
    ensure_out()
    json.dump(dict(summary=summary, sets=results), open(f'{OUT}/split.json', 'w'), indent=1)
    print(json.dumps(summary, indent=1))


if __name__ == '__main__':
    main()
