"""Corners of a ramp-read anchor, refitted through the exact forward model.

The ramp reading (anchors.build_anchor) takes the recording, with the 10 Hz
high-pass undone, as the curve itself. Near a corner of the curve (a sudden
change of slope, as in the diode modes where the steep small-signal part
meets the flat part, or where a curve meets the Threshold) the up and down
filters of the oversampler smear the corner over about +-30 host samples, so
the samples within `margin` of a corner were left out there and the pieces on
either side only extrapolate into the gap. That leaves errors of up to 1e-2 in
the gap.

Here each corner is refitted: in a window [c - W, c + W] around corner
position c the curve is two cubic Hermite pieces (knots hk apart, value and
slope free at every inner knot, value and slope on each side of c free, so
the curve may bend or even step at c); at the window's ends value and slope
are held to the anchor's. The ramp's output in the forward model
    out = Down( T * f(Up(x) / T) )
is linear in the free knot values and slopes, so they come from ordinary least
squares against the recording (high-pass undone), sample for sample, every
host sample the window reaches (the slow rising pass and the fast falling
pass). c is chosen on a grid of oversampled-sample steps around the corner the
ramp reading found, as the position with the smallest squared error.
"""
import numpy as np
from scipy.signal import lfilter
from scipy.sparse import coo_matrix

import anchors as an
from lsfit import hp_coeffs
from fitlib import oversampler, os_exponent, recording, settings_index, signal

PRE = 24000          # the 0.5 s of silence in front, as rendered
KNOTS_PER_SIDE = 30  # Hermite intervals on each side of a corner
SAMPLES_PER_KNOT = 5  # oversampled ramp samples per knot interval
GRID = 24            # corner positions tried on each side of the start value
GRID_STEP = 0.5      # in oversampled ramp samples


class RampModel:
    """Forward model of one ramp recording of a setting (rate 48 kHz)."""

    def __init__(self, setting, post_hz, rate=48000):
        e = settings_index()[setting]
        self.os = oversampler(os_exponent(e), e['offline'])
        self.F = self.os.F
        x = signal(rate, 'ramp')
        self.n = len(x)
        xin = np.concatenate([np.zeros(PRE), x, np.zeros(8192 + 4096)])
        self.z = self.os.up(xin).astype(np.float32).astype(np.float64)
        y = recording(rate, setting, 'ramp')[:, 0]
        if post_hz:
            b, a = hp_coeffs(post_hz, rate)
            y = lfilter(a, b, y)
        self.target = np.full(len(xin), np.nan)
        m = min(len(y), len(xin) - PRE)
        self.target[PRE:PRE + m] = y[:m]
        # the oversampled ramp's step in x (rising part)
        self.dz = 4.0 / (4 * rate * self.F)

    def down_sparse(self, idx):
        """Sparse matrix (host rows x len(idx)) of the down filter for the
        oversampled samples idx."""
        rows, cols, vals = [], [], []
        for j, i in enumerate(idx):
            r, q = int(i % self.F), int(i // self.F)
            h = self.os.h_down[r]
            rows.append(q + np.arange(len(h)))
            cols.append(np.full(len(h), j))
            vals.append(h)
        rows = np.concatenate(rows)
        cols = np.concatenate(cols)
        vals = np.concatenate(vals)
        return coo_matrix((vals, (rows, cols)), shape=(len(self.target) + 64, len(idx))).tocsr()


def hermite_cols(p, a):
    """Basis of a cubic Hermite on knots p at points a (inside [p0, p_end]):
    (knot index, weight) for the values and the slopes."""
    h = p[1] - p[0]
    k = np.clip(np.floor((a - p[0]) / h).astype(np.int64), 0, len(p) - 2)
    t = np.clip((a - p[k]) / h, 0, 1)
    t2, t3 = t * t, t * t * t
    return k, [2 * t3 - 3 * t2 + 1, -2 * t3 + 3 * t2, (t3 - 2 * t2 + t) * h, (t3 - t2) * h]


def side_value_slope(side, a):
    v = an.eval_side(side, np.array([a]))[0]
    e = 1e-7 * max(1.0, a)
    s = (an.eval_side(side, np.array([a + e]))[0] - an.eval_side(side, np.array([a - e]))[0]) / (2 * e)
    return v, s


def fit_corner(model, anchor, key, c, W, hk, T, cache):
    """Least squares for one corner position c (u units), squared error over
    the fixed rows cache['rows']. Returns (sse, pieces)."""
    sg = 1 if key == 'pos' else -1
    side = anchor[key]
    u = model.z / T
    a = sg * u
    inwin = (a >= c - W) & (a < c + W)
    idx = np.nonzero(inwin)[0]
    if len(idx) < 8:
        return np.inf, None
    pL = np.linspace(c - W, c, KNOTS_PER_SIDE + 1)
    pR = np.linspace(c, c + W, KNOTS_PER_SIDE + 1)
    n1 = KNOTS_PER_SIDE + 1
    # unknowns: L values, L slopes, R values, R slopes (4 n1), the outer two
    # knots fixed
    K = 4 * n1
    aa = a[idx]
    left = aa < c
    rows, cols, vals = [], [], []
    for piece, p, off in ((left, pL, 0), (~left, pR, 2 * n1)):
        jj = np.nonzero(piece)[0]
        if not len(jj):
            continue
        k, w = hermite_cols(p, aa[jj])
        for col, ww in ((off + k, w[0]), (off + k + 1, w[1]), (off + n1 + k, w[2]), (off + n1 + k + 1, w[3])):
            rows.append(jj)
            cols.append(col)
            vals.append(ww * sg * T)
    Phi = coo_matrix((np.concatenate(vals), (np.concatenate(rows), np.concatenate(cols))), shape=(len(idx), K)).tocsr()
    Dw = model.down_sparse(idx)
    A = (Dw @ Phi).tocsr()
    # outside the window the anchor as it is (clamped like the plug-in):
    # the whole output of the anchor less what its window samples gave
    used = cache['rows']
    base = cache['out'][used] - (Dw @ (T * cache['f'][idx]))[used]
    A = A[used].toarray()
    b = model.target[used] - base
    # fixed outer knots: L first (value, slope), R last (value, slope)
    vL, sL = side_value_slope(side, c - W)
    vR, sR = side_value_slope(side, c + W)
    vR = min(vR, 1.0)
    if vR >= 1.0:
        sR = 0.0
    fixed = {0: vL, n1: sL, 2 * n1 + n1 - 1: vR, 3 * n1 + n1 - 1: sR}
    for col, v in fixed.items():
        b = b - A[:, col] * v
    free = [k for k in range(K) if k not in fixed]
    Af = A[:, free]
    M = Af.T @ Af
    M += 1e-12 * np.trace(M) / len(M) * np.eye(len(M))
    sol = np.linalg.solve(M, Af.T @ b)
    r = b - Af @ sol
    full = np.zeros(K)
    for col, v in fixed.items():
        full[col] = v
    full[free] = sol
    pieces = (dict(start=float(c - W), u0=float(c - W), h=float(pL[1] - pL[0]), y=full[:n1].tolist(), d=full[n1:2 * n1].tolist()),
              dict(start=float(c), u0=float(c), h=float(pR[1] - pR[0]), y=full[2 * n1:3 * n1].tolist(), d=full[3 * n1:].tolist()))
    return float(r @ r), (pieces, float(np.sqrt(np.mean(r ** 2))), float(np.max(np.abs(r))))


def insert_pieces(side, pieces, c, W):
    segs = []
    for g in side['segments']:
        g = dict(g)
        st = g.get('start', g['u0'])
        if c - W < st < c + W:
            g['start'] = c + W
        segs.append(g)
    segs += list(pieces)
    segs.sort(key=lambda g: g.get('start', g['u0']))
    side['segments'] = segs


EVENT_FACTOR = 40.0   # an event: second difference this many times the ramp's noise ...
EVENT_FLOOR = 1e-6    # ... and at least this large (recording units)
EVENT_CLUSTER = 2e-3  # events closer than this (x) are one corner


def ramp_events(setting, post_hz, sg):
    """Corners and steps of one polarity seen directly in the ramp: where the
    oversampler's ringing makes the second difference of the slow ramp stand
    out of its noise; the corner is the largest second difference of each
    cluster (x units)."""
    from curves import ramp_samples, rising_parts
    x, v = ramp_samples(setting, post_hz)
    X, V = rising_parts(x, v)[sg]
    d2 = np.abs(V[2:] - 2 * V[1:-1] + V[:-2])
    noise = 1.4826 * np.median(d2)
    hit = np.nonzero(d2 > max(EVENT_FACTOR * noise, EVENT_FLOOR))[0]
    out = []
    i = 0
    while i < len(hit):
        j = i
        while j + 1 < len(hit) and X[hit[j + 1] + 1] - X[hit[j] + 1] < EVENT_CLUSTER:
            j += 1
        k = hit[i:j + 1][np.argmax(d2[hit[i:j + 1]])] + 1
        if X[k] > EVENT_CLUSTER:  # the start of the ramp (x = 0) is a corner in time, not in the curve
            out.append(float(X[k]))
        i = j + 1
    return out


def corners_of(anchor, key, T, setting=None, post_hz=None):
    """Corner estimates (u units) of one side: the corners and steps the ramp
    shows (ramp_events), the kinks of the ramp reading not already among them,
    and, where the curve meets the Threshold, the point where it does."""
    side = anchor[key]
    sg = 1 if key == 'pos' else -1
    ev = [e / T for e in ramp_events(setting, post_hz, sg)] if setting else []
    cs = list(ev)
    for k in side.get('kinks', []):
        if all(abs(k / T - e) > EVENT_CLUSTER / T for e in ev):
            cs.append(k / T)
    if side.get('clamped'):
        g = side['segments'][-1]
        c = g['u0'] + g['h'] * (len(g['y']) - 1)
        if all(abs(c - e) > EVENT_CLUSTER / T for e in ev):
            cs.append(c)
    cs = sorted(cs)
    # two windows must not overlap
    keep = []
    for c in cs:
        if not keep or c - keep[-1] > 2.5 * KNOTS_PER_SIDE * SAMPLES_PER_KNOT * 4.0 / (4 * 48000 * 2) / T:
            keep.append(c)
    return keep


JUMP_MIN = 1e-5      # a corner whose step is larger than this (u units) is a jump
JUMP_SUBSTEPS = 8    # its position is refined in 1/8 of an oversampled ramp step ...
JUMP_RANGE = 1.5     # ... within +- this many steps, always half a sub-step off the
                     # ramp's samples (the corner search runs on the ramp's own
                     # sample grid; a step placed exactly on a sample would be
                     # decided by the last bit of the plug-in's float tables)


def refine_jumps(mode1, anchor, post_hz, step_u, log=print):
    """Where a corner is a step (a jump in value), the ramp only places it
    between two of its oversampled samples (1e-5 apart in x); a sine crossing
    it lands anywhere in between. The position is refined on the setting's
    sweeps recording (step1k where there is none) through the forward model:
    the position with the smallest squared error. Only the few oversampled
    samples near the step change from one position to the next; their change
    goes through the down filter (the 10 Hz high-pass, which moves a change of
    one sample by less than 1e-3 of it, is left out of the comparison)."""
    from lsfit import hp_coeffs as _hp
    from fitlib import simulate, has_recording, recording, signal2, os_exponent, oversampler, controls
    from scipy.signal import lfilter as _lf
    soft, thr = anchor['soften'], anchor['thr']
    T = 10 ** (thr / 20)
    setting = an.setting_name(mode1, soft, thr)
    e = settings_index()[setting]
    sig = 'sweeps' if has_recording(48000, setting, 'sweeps') else 'step1k'
    jumps = [(key, cn) for key in ('pos', 'neg') for cn in anchor[key].get('corners', []) if abs(cn['jump']) >= JUMP_MIN]
    if not jumps or not has_recording(48000, setting, sig):
        return anchor
    ref = recording(48000, setting, sig)[:, 0]

    def fn(u, fs, c):
        y = T * an.eval_anchor(anchor, u / T)
        return _lf(*_hp(post_hz, fs), y) if post_hz else y
    y0 = simulate(fn, 48000, e, sig)[:, 0]
    # the shaper's input, as simulate() makes it
    c_ = controls(e['set'])
    os_ = oversampler(os_exponent(e), e['offline'])
    X = signal2(48000, sig)[:, 0]
    pre = int(round(0.5 * 48000))
    xin = np.concatenate([np.zeros(pre), X, np.zeros(8192 + 4096)])
    g32 = np.float32(np.float64(np.float32(10)) ** np.float64(np.float32(c_['input_db']) * np.float32(0.05)))
    u = (os_.up(xin).astype(np.float32) * g32).astype(np.float64) / T
    F = os_.F
    n = min(len(y0), len(ref))
    for key, cn in jumps:
        side = anchor[key]
        sg = 1 if key == 'pos' else -1
        c = cn['at']
        if c == 1.0 + 2.0 ** -23:
            continue  # the step at the Threshold (polish_anchor) stays there
        segR = [g for g in side['segments'] if abs(g.get('start', g['u0']) - c) < 1e-12 and abs(g['u0'] - c) < 1e-12]
        if not segR:
            continue
        g = segR[0]
        span = (JUMP_RANGE + 0.5) * step_u
        idx = np.nonzero(np.abs(sg * u - c) <= span)[0]
        if not len(idx):
            continue
        f_base = an.eval_anchor(anchor, u[idx])
        rows, cols, vals = [], [], []
        for j, i in enumerate(idx):
            h = os_.h_down[int(i % F)]
            q = int(i // F) - pre
            rows.append(q + np.arange(len(h)))
            cols.append(np.full(len(h), j))
            vals.append(h)
        rows, cols, vals = np.concatenate(rows), np.concatenate(cols), np.concatenate(vals)
        keep = (rows >= 0) & (rows < n)
        D = coo_matrix((vals[keep], (rows[keep], cols[keep])), shape=(n, len(idx))).tocsr()
        used = np.unique(D.nonzero()[0])
        Du = D[used]
        r0 = y0[used] - ref[used]
        best = None
        for k in range(-int(JUMP_RANGE * JUMP_SUBSTEPS), int(JUMP_RANGE * JUMP_SUBSTEPS) + 1):
            g['start'] = c + (k + 0.5) * step_u / JUMP_SUBSTEPS
            side['segments'].sort(key=lambda s: s.get('start', s['u0']))
            d = T * (an.eval_anchor(anchor, u[idx]) - f_base)
            r = r0 + Du @ d
            sse = float(r @ r)
            if best is None or sse < best[0] * (1 - 1e-9):
                best = (sse, g['start'])
        g['start'] = best[1]
        side['segments'].sort(key=lambda s: s.get('start', s['u0']))
        cn['at_refined'] = best[1]
        log(f'  {setting} {key}: step at {c * T:.6f} -> {best[1] * T:.6f} (x) on {sig}')
    return anchor

def polish_anchor(mode1, anchor, post_hz, log=print):
    soft, thr = anchor['soften'], anchor['thr']
    T = 10 ** (thr / 20)
    setting = an.setting_name(mode1, soft, thr)
    model = RampModel(setting, post_hz)
    step_u = model.dz / T
    hk = SAMPLES_PER_KNOT * step_u
    W = KNOTS_PER_SIDE * hk
    u = model.z / T
    for key in ('pos', 'neg'):
        sg = 1 if key == 'pos' else -1
        for c0 in corners_of(anchor, key, T, setting, post_hz):
            f = an.eval_anchor(anchor, u)
            span = GRID * GRID_STEP * step_u + W
            near = np.nonzero((sg * u >= c0 - span) & (sg * u < c0 + span))[0]
            if len(near) < 8:
                continue
            rows = np.unique(model.down_sparse(near).nonzero()[0])
            rows = rows[(rows < len(model.target)) & np.isfinite(model.target[np.minimum(rows, len(model.target) - 1)])]
            cache = dict(f=f, out=model.os.down(T * f), rows=rows)
            best = None
            # coarse (GRID_STEP x 4), then fine around the best
            tried = {}

            def at(g):
                if g not in tried:
                    tried[g] = fit_corner(model, anchor, key, c0 + g * step_u, W, hk, T, cache)
                return tried[g]
            coarse = [g for g in np.arange(-GRID, GRID + 1) * GRID_STEP if abs(round(g / (4 * GRID_STEP)) * 4 * GRID_STEP - g) < 1e-9]
            gb = min(coarse, key=lambda g: at(g)[0])
            for g in np.arange(gb - 4 * GRID_STEP, gb + 4 * GRID_STEP + 1e-9, GRID_STEP / 2):
                at(round(float(g), 6))
            gb = min(tried, key=lambda g: tried[g][0])
            sse, res = tried[gb]
            if res is None:
                continue
            best = (sse, c0 + gb * step_u, res)
            # The ramp cannot tell apart corner positions between two of its
            # samples. Where the best position lies within one oversampled
            # ramp step of the Threshold (u = 1), the corner is put just above
            # the Threshold if that fits as well (within 0.1 % of the squared
            # error): a sample of exactly the Threshold then stays below the
            # corner, as Soft's step does (fit_notch.py; pack: a 0 dBFS peak,
            # which arrives as exactly 1.0, is not in the step).
            if abs(best[1] - 1.0) <= 1.5 * step_u:
                c1 = 1.0 + 2.0 ** -23
                s1, r1 = fit_corner(model, anchor, key, c1, W, hk, T, cache)
                if r1 is not None and s1 <= sse * (1 + 1e-3) + 1e-30:
                    best = (s1, c1, r1)
            sse, c, (pieces, rms, mx) = best
            jump = pieces[1]['y'][0] - pieces[0]['y'][-1]
            insert_pieces(anchor[key], pieces, c, W)
            anchor[key].setdefault('corners', []).append(dict(at=c, jump=jump, rms=rms, max=mx))
            log(f'  {setting} {key}: corner {c0 * T:.5f} -> {c * T:.5f} (x), step {jump * T:+.2e}, '
                f'window rms {rms:.1e} max {mx:.1e}')
    return refine_jumps(mode1, anchor, post_hz, step_u, log)
