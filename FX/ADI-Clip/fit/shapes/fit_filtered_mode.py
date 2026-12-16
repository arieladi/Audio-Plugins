"""Anchor curves of a mode with a filter in front of its curve (Tape, Amp):
for every measured (Soften, Threshold) setting, least squares through the
exact forward model (lsherm.py) on step100 and step1k (and the louder Input
Gain settings of the same curve at Threshold 0). Writes the same JSON as
build_ramp_mode.py.

The fit starts from a soft knee at 1 - Soften. Where that start does not
converge (worst D above RETRY_DB), the setting is fitted again starting from
the result of the nearest Soften of the same Threshold row that did converge
(Amp at Soften 100 %, Threshold 0 dB).
usage: python fit_filtered_mode.py <pack mode 4|7> <out.json> [processes]"""
import sys, json, time
from multiprocessing import Pool
import numpy as np
from anchors import THR_ROWS, setting_name
from fitlib import has_recording
from filtered import anchor_fit, PRE, POST_HZ

RETRY_DB = -60.0
PASSES = 5       # least-squares passes per setting ...
FREE_PASSES = 2  # ... the first ones without the Threshold clamp (lsherm.solve_runs)


def side_fn(anchor, T):
    """The anchor's curve (pack units) as a start function fn(sg, a)."""
    import anchors as an

    def fn(sg, a):
        a = np.asarray(a, float)
        u = a / T
        return T * np.clip(an.eval_side(anchor['pos' if sg > 0 else 'neg'], u), -1.0, 1.0)
    return fn


def one(args):
    mode1, soft, thr, start = args
    t = time.time()
    extra = ('_in+6', '_in+12', '_in+18', '_in+24') if thr == 0 else ()
    T = 10 ** (thr / 20)
    B, c, recs, (D, P) = anchor_fit(mode1, soft, thr, sigs=('step100', 'step1k'), extra=extra, passes=PASSES, free_passes=FREE_PASSES, verbose=False,
                                    start_fn=side_fn(start, T) if start else None)
    sides = B.to_sides(c)
    out = {'soften': soft, 'thr': thr}
    for sg, key in ((1, 'pos'), (-1, 'neg')):
        segs = []
        for s in sides[sg]:
            segs.append(dict(start=s['start'] / T, u0=s['u0'] / T, h=s['h'] / T, y=[v / T for v in s['y']], d=s['d']))
        out[key] = dict(segments=segs, err=float(max(D)), clamped=True, kinks=[], u_end=segs[-1]['u0'] + segs[-1]['h'] * (len(segs[-1]['y']) - 1))
    if start:
        out['started_from'] = start['soften']
    msg = (f"{setting_name(mode1, soft, thr)}{' (from Soften %d)' % start['soften'] if start else ''} D "
           + ' '.join(f'{d:.1f}' for d in D) + f" P " + ' '.join(f'{p:.1f}' for p in P) + f" {time.time()-t:.0f}s")
    return out, msg


if __name__ == '__main__':
    mode1 = int(sys.argv[1]); outp = sys.argv[2]; npr = int(sys.argv[3]) if len(sys.argv) > 3 else 4
    todo = [(mode1, s, t, None) for t in THR_ROWS for s in range(101) if has_recording(48000, setting_name(mode1, s, t), 'step100')]
    res = []
    with Pool(npr) as pool:
        for out, msg in pool.imap(one, todo):
            print(msg, flush=True); res.append(out)
        bad = [a for a in res if a['pos']['err'] > RETRY_DB]
        retry = []
        for a in bad:
            good = [b for b in res if b['thr'] == a['thr'] and b['pos']['err'] <= RETRY_DB]
            if good:
                nb = min(good, key=lambda b: abs(b['soften'] - a['soften']))
                retry.append((mode1, a['soften'], a['thr'], nb))
        for out, msg in pool.imap(one, retry):
            print(msg, flush=True)
            k = [i for i, a in enumerate(res) if a['thr'] == out['thr'] and a['soften'] == out['soften']][0]
            if out['pos']['err'] < res[k]['pos']['err']:
                res[k] = out
    json.dump({'mode1': mode1, 'post_hz': POST_HZ[mode1], 'pre': PRE[mode1], 'anchors': res}, open(outp, 'w'))
