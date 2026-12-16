"""Fit the Mid Side control from the pack.

Hypothesis family: before the shaping each channel becomes a linear mix
  left' = a(p) left + b(p) right,  right' = a(p) right + b(p) left,
  p = Mid Side / 100, a and b linear in p; nothing after the shaping.
Data (Smooth, Soften 0, 48 kHz: below its clip point Smooth only passes the
signal through the oversampling chain, whose gain at 1 kHz is taken from the
same mode's `step1k` at -40 dBFS):
  - `m1_soft0_ms<p>/step1k` (mono input, L = R): the gain of the 1 kHz tone at
    -40 .. -12 dBFS gives a + b;
  - `m1_soft0_ms<p>/stereo` and `m1_soft0_ms0/stereo`: in every section and
    channel whose output peak stays below 0.9 (unclipped), the complex
    fundamental of the output against the two inputs gives
    a x (own input) + b x (other input).
All equations are solved together by least squares for a0, a1, b0, b1 in
a = a0 + a1 p, b = b0 + b1 p. Writes out/midside.json.
"""
import json
import numpy as np
from common import rec, sig, segments, ensure_out, OUT

L = 31  # reported latency at 2x (settings.csv), used to line recordings up


def phasor(x, start, n, f, fs=48000):
    t = np.arange(n) / fs
    return 2 * np.mean(x[start:start + n] * np.exp(-2j * np.pi * f * t))


def chain_gain():
    y = rec('m1_soft0', 'step1k')[:, 0]
    x = sig('step1k')[:, 0]
    s = [s for s in segments('step1k') if s['level_dbfs'] == -40][0]
    n = s['length'] // 2; st = s['start'] + s['length'] - n
    return phasor(y, st + L, n, 1000) / phasor(x, st, n, 1000)


def main():
    g0 = chain_gain()
    rows = []  # (p, coefficient of a, coefficient of b, measured)
    for ms in (-100, -50, 0, 50, 100):
        p = ms / 100
        sid = f'm1_soft0_ms{ms:+d}' if ms else 'm1_soft0_ms0'
        if ms:
            y = rec(sid, 'step1k')[:, 0]; x = sig('step1k')[:, 0]
            for s in segments('step1k'):
                if -40 <= s['level_dbfs'] <= -12:
                    n = s['length'] // 2; st = s['start'] + s['length'] - n
                    g = phasor(y, st + L, n, 1000) / phasor(x, st, n, 1000) / g0
                    rows.append((p, 1.0, 1.0, g.real, f'{sid} step1k {s["level_dbfs"]} dBFS'))
        y = rec(sid, 'stereo'); x = sig('stereo')
        for s in segments('stereo'):
            n = s['length'] // 2; st = s['start'] + s['length'] - n
            for c in (0, 1):
                if np.max(np.abs(y[st + L:st + L + n, c])) >= 0.9:
                    continue
                own, other = x[:, c], x[:, 1 - c]
                po = phasor(own, st, n, 1000)
                if abs(po) < 1e-6:
                    continue
                pt = phasor(other, st, n, 1000)
                g = phasor(y[:, c], st + L, n, 1000) / po / g0
                rows.append((p, 1.0, (pt / po).real, g.real, f'{sid} stereo {s.get("kind", "")} ch{c}'))
    A = np.array([[r[1], r[1] * r[0], r[2], r[2] * r[0]] for r in rows])
    y = np.array([r[3] for r in rows])
    coef, *_ = np.linalg.lstsq(A, y, rcond=None)
    resid = A @ coef - y
    a0, a1, b0, b1 = coef
    print('equations:'); [print(f'  p={r[0]:+.2f} a + {r[2]:+.4f} b = {r[3]:+.6f}   ({r[4]})') for r in rows]
    print(f'a = {a0:.6f} + {a1:.6f} p ; b = {b0:.6f} + {b1:.6f} p ; worst residual {np.max(np.abs(resid)):.2e}')
    # closed form: the nearest whole numbers, accepted only if the fit is that close
    closed = np.round(coef)
    assert np.max(np.abs(coef - closed)) < 1e-3
    ensure_out()
    json.dump(dict(a0=a0, a1=a1, b0=b0, b1=b1, closed=dict(zip(('a0', 'a1', 'b0', 'b1'), closed.tolist())),
                   worst_residual=float(np.max(np.abs(resid))), equations=len(rows), chain_gain_1k=abs(g0),
                   where='before the shaping (stereoBeforeShaping); nothing after'),
              open(f'{OUT}/midside.json', 'w'), indent=1)


if __name__ == '__main__':
    main()
