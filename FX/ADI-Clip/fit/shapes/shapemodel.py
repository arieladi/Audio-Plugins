"""Numpy mirror of ClipShapes.cpp: every mode as the plug-in computes it.

A model file (JSON) lists, per pack mode 1..8:
  {"kind": "smooth"}                                   closed form (fit_smooth.py)
  {"kind": "anchors", "file": ..., "post_hz": 10|null,  anchor curves (anchors.py)
   "pre": {"gain_db": g, "filters": [...]} | null}
"""
import json
import numpy as np
from scipy.signal import lfilter

import anchors as an
from lsfit import hp_coeffs
import rbj


def pade_tanh(t, reach):
    t = np.minimum(t, reach)
    t2 = t * t
    v = t * (135135.0 + t2 * (17325.0 + t2 * (378.0 + t2))) / (135135.0 + t2 * (62370.0 + t2 * (3150.0 + 28.0 * t2)))
    return np.minimum(v, 1.0)


def notch_weight(s, thr_db, notch):
    """1 at Soften 0 / Threshold 0 dB, fading linearly to 0 at the nearest
    recorded settings without the step (fit_notch.py: fade_soften, fade_thr_db)."""
    return max(0.0, 1 - s / notch['fade_soften']) * max(0.0, 1 - thr_db / notch['fade_thr_db'])


def notch_eval(side, u):
    """C(u) for u >= 0 (0 at u <= 1 and beyond the last knot)."""
    from curves import hermite_eval
    p = side['u0'] + side['h'] * np.arange(len(side['y']))
    v = hermite_eval(p, np.asarray(side['y']), np.asarray(side['d']), np.clip(u, p[0], p[-1]))
    return np.where((u > p[0]) & (u < p[-1]), v, 0.0)


def smooth(x, soften, thr_db, reach, notch=None):
    s = float(np.clip(np.round(soften), 0, 100))
    T = 10 ** (thr_db / 20)
    a = np.abs(x)
    k = min(1 - s / 100, T)
    if k >= T:
        y = np.minimum(a, T)
    else:
        y = np.where(a <= k, a, k + (T - k) * pade_tanh((a - k) / (T - k), reach))
    y = np.sign(x) * y
    w = notch_weight(s, thr_db, notch) if notch else 0.0
    if w > 0:
        u = x / T
        y = y + T * w * np.where(u >= 0, notch_eval(notch['pos'], u), -notch_eval(notch['neg'], -u))
    return y


def hp_bilinear(fc, fs):
    """First-order high-pass by the bilinear transform with pre-warping
    (the form the Amp and Tape recordings select, probe in fit_linear.py)."""
    w = np.tan(np.pi * fc / fs)
    k = 1.0 / (1.0 + w)
    return np.array([k, -k]), np.array([1.0, -(1.0 - w) / (1.0 + w)])


def pre_filter(spec, u, fs):
    if not spec:
        return u
    for f in spec.get('filters', []):
        kind = f['kind']
        if kind == 'hp1':
            b, a = hp_bilinear(f['hz'], fs)
        elif kind == 'peak':
            b, a = rbj.peaking(f['hz'], f['q'], f['db'], fs)
        elif kind == 'highshelf':
            b, a = rbj.highshelf(f['hz'], f['q'], f['db'], fs)
        else:
            raise ValueError(kind)
        u = lfilter(b, a, u)
    return u * 10 ** (spec.get('gain_db', 0.0) / 20)


class Model:
    def __init__(self, path):
        d = json.load(open(path))
        self.reach = d.get('pade_reach', 4.9717868585)
        self.modes = {}
        for k, spec in d['modes'].items():
            spec = dict(spec)
            if spec['kind'] == 'anchors':
                _, rows = an.load_rows(spec['file'])
                spec['rows'] = rows
            if spec.get('notch_file'):
                spec['notch'] = json.load(open(spec['notch_file']))
            self.modes[int(k)] = spec

    def shape_fn(self, u, fs, c):
        m = c['mode'] + 1
        spec = self.modes[m]
        if spec['kind'] == 'smooth':
            return smooth(u, c['soften'], c['thr_db'], self.reach, spec.get('notch'))
        z = pre_filter(spec.get('pre'), u, fs)
        y = an.eval_mode(spec['rows'], z, c['soften'], c['thr_db'])
        if spec.get('post_hz'):
            y = lfilter(*hp_coeffs(spec['post_hz'], fs), y)
        return y
