"""Write the generated block of Source/ClipShapes.cpp from the model file.

usage: python gen_cpp.py <model.json> <ClipShapes.cpp>
The model file (see shapemodel.py) names, per pack mode, the anchor file of
each mode and the filter constants (from fit_linear.py) and the Pade reach
(fit_smooth.py).
"""
import json
import os
import sys

import numpy as np

from anchors import load_rows

BEGIN = '// ---- BEGIN GENERATED (fit/shapes/gen_cpp.py; do not edit by hand) ----'
END = '// ---- END GENERATED ----'


def f32(v):
    s = repr(float(np.float32(v)))
    if 'e' not in s and '.' not in s:
        s += '.0'
    return s + 'f'


def linear_slope(a, tol=1e-6):
    """If both polarities of an anchor are one straight line through 0 up to the
    clamp (u -> s u, the same s), return s (the plug-in then uses a plain
    clamp); else 0."""
    slopes = []
    for key in ('pos', 'neg'):
        segs = a[key]['segments']
        if not a[key]['clamped']:
            return 0.0
        u = np.concatenate([g['u0'] + g['h'] * np.arange(len(g['y'])) for g in segs])
        y = np.concatenate([g['y'] for g in segs])
        d = np.concatenate([g['d'] for g in segs])
        # only the knots below the clamp decide (beyond it the plug-in clamps
        # whatever the pieces say); the clamp must start where the line meets 1
        below = y < 1 - 1e-6
        if below.sum() < 4:
            return 0.0
        sl = float(np.median(d[below]))
        if sl <= 0 or np.max(np.abs(d[below] - sl)) > 1e-4 or np.max(np.abs(y[below] - sl * u[below])) > tol:
            return 0.0
        above = ~below & (y < 1 + 1e-6) & (u < 1 / sl - tol / sl)
        if above.any():
            return 0.0
        # every piece beyond the line's end must stay at or above the clamp
        if np.any((u > 1 / sl) & (y < 1 - tol)):
            return 0.0
        slopes.append(sl)
    if abs(slopes[0] - slopes[1]) > 1e-6:
        return 0.0
    return 0.5 * (slopes[0] + slopes[1])


def main(model_path, cpp_path):
    model = json.load(open(model_path))
    band = json.load(open(model['band_file']))  # fit_band_linear.py
    data, segs, anchors, rows, modes = [], [], [], [], []
    for m in range(1, 9):
        spec = model['modes'][str(m)]
        if spec['kind'] == 'smooth':
            modes.append(dict(closed=True, first=0, count=0, pre=0.0, eq=False, gain=0.0, post=0.0, bare=False, bgain=0.0))
            continue
        d, rws = load_rows(spec['file'])
        first_row = len(rows)
        for thr in sorted(rws.keys(), reverse=True):
            first_anchor = len(anchors)
            for a in rws[thr]:
                sides = []
                for key in ('pos', 'neg'):
                    fs = len(segs)
                    for g in a[key]['segments']:
                        off = len(data)
                        data.extend(g['y'])
                        data.extend(g['d'])
                        segs.append((g.get('start', g['u0']), g['u0'], g['h'], len(g['y']), off))
                    sides.append((fs, len(segs) - fs))
                anchors.append((a['soften'], sides[0], sides[1], linear_slope(a)))
            rows.append((thr, first_anchor, len(anchors) - first_anchor))
        pre = spec.get('pre') or {}
        hp = [f['hz'] for f in pre.get('filters', []) if f['kind'] == 'hp1']
        eq = any(f['kind'] in ('peak', 'highshelf') for f in pre.get('filters', []))
        modes.append(dict(closed=False, first=first_row, count=len(rows) - first_row, pre=hp[0] if hp else 0.0, eq=eq,
                          gain=pre.get('gain_db', 0.0), post=spec.get('post_hz') or 0.0,
                          bare=band.get(str(m), {}).get('structure') == 'bare', bgain=band.get(str(m), {}).get('gain_db', 0.0)))
    # Soft: the step just above the Threshold at Soften 0 (fit_notch.py)
    notch = json.load(open(model['modes']['1']['notch_file']))
    notch_sides = []
    for key in ('pos', 'neg'):
        s = notch[key]
        off = len(data)
        data.extend(s['y'])
        data.extend(s['d'])
        notch_sides.append((s['u0'], s['h'], len(s['y']), off))
    tape = model['modes']['4'].get('pre') or {}
    bell = next((f for f in tape.get('filters', []) if f['kind'] == 'peak'), dict(hz=1000.0, q=1.0, db=0.0))
    shelf = next((f for f in tape.get('filters', []) if f['kind'] == 'highshelf'), dict(hz=1000.0, q=1.0, db=0.0))
    out = [BEGIN]
    out.append(f'// Source: {os.path.join("gen", os.path.basename(model_path))} (written by fit/shapes/run_pipeline.py).')
    out.append(f'inline constexpr double padeReach = {model["pade_reach"]!r}; // fit_smooth.py')
    out.append(f'inline constexpr Rbj tapeBell{{{bell["hz"]!r}, {bell["q"]!r}, {bell["db"]!r}}}; // fit_linear.py')
    out.append(f'inline constexpr Rbj tapeShelf{{{shelf["hz"]!r}, {shelf["q"]!r}, {shelf["db"]!r}}}; // fit_linear.py')
    out.append(f'inline constexpr double notchFadeSoften = {float(notch["fade_soften"])!r}; // fit_notch.py')
    out.append(f'inline constexpr double notchFadeThrDb = {float(notch["fade_thr_db"])!r}; // fit_notch.py')
    for name, (u0, h, n, off) in zip(('notchPos', 'notchNeg'), notch_sides):
        out.append(f'inline constexpr Notch {name}{{{float(u0)!r}, {float(h)!r}, {1.0 / h!r}, {n}, {off}}}; // fit_notch.py')
    out.append('inline constexpr Mode modes[modeCount] = {')
    for md in modes:
        out.append(f'    {{{str(md["closed"]).lower()}, {md["first"]}, {md["count"]}, {float(md["pre"])!r}, '
                   f'{str(md["eq"]).lower()}, {float(md["gain"])!r}, {float(md["post"])!r}, '
                   f'{str(md["bare"]).lower()}, {float(md["bgain"])!r}}},')
    out.append('};')
    out.append(f'inline constexpr Row rows[] = {{')
    for thr, fa, n in rows:
        out.append(f'    {{{f32(thr)}, {fa}, {n}}},')
    out.append('};')
    out.append('inline constexpr Anchor anchors[] = {')
    for s, p, q, lin in anchors:
        out.append(f'    {{{f32(s)}, {{{p[0]}, {p[1]}}}, {{{q[0]}, {q[1]}}}, {f32(lin)}}},')
    out.append('};')
    out.append('inline constexpr Seg segs[] = {')
    for st, u0, h, n, off in segs:
        out.append(f'    {{{f32(st)}, {f32(u0)}, {f32(h)}, {f32(1.0 / h)}, {n}, {off}}},')
    out.append('};')
    out.append(f'// {len(data)} knot values and slopes')
    out.append('inline constexpr float data[] = {')
    line = []
    for v in data:
        line.append(f32(v))
        if len(line) == 8:
            out.append('    ' + ', '.join(line) + ',')
            line = []
    if line:
        out.append('    ' + ', '.join(line) + ',')
    out.append('};')
    out.append(END)
    src = open(cpp_path, encoding='utf-8').read()
    a, b = src.index(BEGIN), src.index(END) + len(END)
    src = src[:a] + '\n'.join(out) + src[b:]
    open(cpp_path, 'w', encoding='utf-8', newline='\n').write(src)
    print(f'{cpp_path}: {len(modes)} modes, {len(rows)} rows, {len(anchors)} anchors, {len(segs)} pieces, '
          f'{len(data)} numbers (Soft step: {sum(n for _, _, n, _ in notch_sides)} knots)')


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
