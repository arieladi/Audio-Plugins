"""Anchor curves of a mode, one per measured (Soften, Threshold) setting, read
from the ramp recordings, and the numpy mirror of how the plug-in uses them.

Normalised form: u = x / T, y = f / T (T = Threshold as a gain). Each anchor
and polarity is a cubic Hermite on uniform knots over [0, u_end]; beyond u_end
it continues with its end slope; the result is clamped at 1 (the Threshold).
Between anchors the normalised outputs are blended: linearly in Soften within
a Threshold row, then linearly in Threshold (dB) between rows.
"""
import json
import numpy as np
from curves import ramp_samples, rising_parts, adaptive_knots, hermite_eval
from fitlib import settings_index, has_recording

THR_ROWS = [0, -3, -6, -12, -18, -24]
RAMP_STEP = 4.0 / (4 * 48000)  # the ramp's rise per host sample (pack README: 0 -> 4 in 4 s)
KNOT_MIN_SAMPLES = 3            # knots at least this many ramp samples apart (curves.segmented_fit)


def setting_name(mode1, soft, thr, extra=''):
    s = f'm{mode1}_soft{soft}'
    if thr:
        s += f'_thr{thr}'
    return s + extra


def build_anchor(mode1, soft, thr, post_hz, tol=3e-7, margin=1e-3, extra_gains=(), kinks=True, joint=False):
    """Knots for one (Soften, Threshold) setting, both polarities: Hermite
    pieces between the kinks found in the ramp curve (curves.find_kinks),
    normalised by the Threshold."""
    from curves import find_kinks, segmented_fit
    T = 10 ** (thr / 20)
    name = setting_name(mode1, soft, thr)
    x, v = ramp_samples(name, post_hz)
    parts = rising_parts(x, v)
    for gdb in extra_gains:
        nm = name + f'_in+{gdb}'
        if has_recording(48000, nm, 'ramp'):
            x2, v2 = ramp_samples(nm, post_hz, input_gain=10 ** (gdb / 20))
            p2 = rising_parts(x2, v2)
            for sg in (1, -1):
                X, V = parts[sg]
                X2, V2 = p2[sg]
                m = X2 > X[-1]
                parts[sg] = (np.concatenate([X, X2[m]]), np.concatenate([V, V2[m]]))
    out = {'soften': soft, 'thr': thr}
    for sg in (1, -1):
        X, V = parts[sg]
        hit = np.nonzero(V >= T * (1 - 2e-6))[0]
        clamped = len(hit) > 0
        xend = X[hit[0]] - margin if clamped else X[-1]
        m = X <= xend
        Xm, Vm = X[m], V[m]
        ks = [k for k in (find_kinks(Xm, Vm, rel=0.25) if kinks else []) if margin < k < xend - margin]
        # corners and steps the ramp shows outright (polish.ramp_events) are
        # cuts: no piece may straddle one
        from polish import ramp_events, EVENT_CLUSTER
        ev = [e for e in ramp_events(name, post_hz, sg) if 4 * margin < e < xend - 4 * margin]
        ks = sorted(ev + [k for k in ks if all(abs(k - e) > EVENT_CLUSTER for e in ev)])
        # long stretches are cut at 0.5, 1, 2, 4 ... (x) so that uniform knots suffice
        last = ks[-1] if ks else 0.0
        geo = [g for g in (0.5 * 2 ** k for k in range(8)) if last + 4 * margin < g < xend - 4 * margin]
        edges = [0.0] + ks + geo + [float(Xm[-1])]
        if joint:
            from curves import joint_fit_refined
            segs, err, edges_u = joint_fit_refined(Xm / T, Vm / T, [e / T for e in edges], tol / T, margin / T)
        else:
            from curves import segmented_fit_refined
            segs, err, edges_u = segmented_fit_refined(Xm / T, Vm / T, [e / T for e in edges], tol / T, margin / T,
                                                       min_h=KNOT_MIN_SAMPLES * RAMP_STEP / T)
        ks = [e * T for e in edges_u[1:-1] if e * T not in geo]
        if clamped:
            # the curve meets the clamp: beyond the last knot it must rise to 1
            # (the clamp) and stay there; where its end slope does not carry
            # it there by the first sample at the clamp, a straight piece
            # from the last knot to that sample is added.
            g = segs[-1]
            u_last = g['u0'] + g['h'] * (len(g['y']) - 1)
            y_last, d_last = g['y'][-1], g['d'][-1]
            u_hit = float(X[hit[0]]) / T
            if y_last < 1 and (d_last <= 0 or y_last + d_last * (u_hit - u_last) < 1) and u_hit > u_last:
                s_join = (1 - y_last) / (u_hit - u_last)
                segs.append(dict(start=u_last, u0=u_last, h=u_hit - u_last, y=[y_last, 1.0], d=[s_join, s_join]))
        out['pos' if sg > 0 else 'neg'] = dict(segments=segs, err=err * T, clamped=bool(clamped),
                                              kinks=ks, u_end=float(edges_u[-1]))
    return out


def eval_seg(seg, u):
    n = len(seg['y'])
    p = seg['u0'] + seg['h'] * np.arange(n)
    return hermite_eval_ext(p, np.asarray(seg['y']), np.asarray(seg['d']), u)


def hermite_eval_ext(p, y, d, u):
    val = hermite_eval(p, y, d, np.clip(u, p[0], p[-1]))
    val = np.where(u > p[-1], y[-1] + d[-1] * (u - p[-1]), val)
    val = np.where(u < p[0], y[0] + d[0] * (u - p[0]), val)
    return val


def eval_side(side, u):
    segs = side['segments']
    out = eval_seg(segs[0], u)
    for seg in segs[1:]:
        m = u >= seg.get('start', seg['u0'])
        out[m] = eval_seg(seg, u[m])
    return out


def eval_anchor(a, u):
    pos = u >= 0
    out = np.empty_like(u)
    out[pos] = eval_side(a['pos'], u[pos])
    out[~pos] = -eval_side(a['neg'], -u[~pos])
    return np.clip(out, -1.0, 1.0)


def blend_weights(rows, soften, thr_db):
    """[(anchor, weight)] for a setting: rows = {thr: [anchor sorted by soften]}."""
    s = float(np.clip(np.round(soften), 0, 100))
    ts = sorted(rows.keys(), reverse=True)  # 0, -3, ...
    t = min(max(thr_db, ts[-1]), ts[0])
    for j in range(len(ts) - 1):
        if ts[j] >= t >= ts[j + 1]:
            hi, lo = ts[j], ts[j + 1]
            wlo = (hi - t) / (hi - lo)
            break
    else:
        hi, lo, wlo = ts[0], ts[0], 0.0
    out = []
    for row, wr in ((hi, 1 - wlo), (lo, wlo)):
        if wr == 0:
            continue
        an = rows[row]
        ss = [a['soften'] for a in an]
        k = int(np.searchsorted(ss, s, side='right') - 1)
        k = min(max(k, 0), len(ss) - 2)
        f = (s - ss[k]) / (ss[k + 1] - ss[k])
        f = min(max(f, 0.0), 1.0)
        out += [(an[k], wr * (1 - f)), (an[k + 1], wr * f)]
    return [(a, w) for a, w in out if w > 0]


def eval_mode(rows, x, soften, thr_db):
    T = 10 ** (thr_db / 20)
    u = x / T
    y = np.zeros_like(x)
    for a, w in blend_weights(rows, soften, thr_db):
        y += w * eval_anchor(a, u)
    return T * np.clip(y, -1, 1)


FIT_FAIL_DB = -50.0  # a least-squares anchor that ends worse than this is left out (its neighbours are blended)


def load_rows(path):
    d = json.load(open(path))
    rows = {}
    for a in d['anchors']:
        if d.get('pre') and a['pos']['err'] > FIT_FAIL_DB:
            continue
        rows.setdefault(a['thr'], []).append(a)
    for r in rows.values():
        r.sort(key=lambda a: a['soften'])
    return d, rows
