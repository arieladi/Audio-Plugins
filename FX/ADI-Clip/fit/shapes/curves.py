"""Static curves read from the ramp recordings, and their compact form.

For a mode with no filter in front of its curve, the slow ramp of the pack
(0 -> +-4 in 4 s) shows the curve itself: the recording, lined up by the
reported latency and, where the mode has the 10 Hz high-pass after its curve,
put through the exact inverse of that high-pass (at the host rate; the
commutation error for a 1 Hz-slow signal is below -130 dB), is f(x) at
every input sample, about 2e-5 apart in x.

A curve is stored as knots (u_k, f_k, f'_k) of a cubic Hermite interpolant,
placed adaptively until the interpolant meets the ramp samples to a set
tolerance. The plug-in turns these into dense uniform tables at start-up.
"""
import numpy as np
from lsfit import hp_coeffs
from scipy.signal import lfilter
from fitlib import signal, recording


def ramp_samples(setting, post_hz, rate=48000, latency=31, sig='ramp', input_gain=1.0):
    """(x, f) pairs from a ramp recording (both polarities, rising and
    falling parts), x already multiplied by the input gain."""
    x = signal(rate, sig)
    y = recording(rate, setting, sig)[:, 0]
    if post_hz:
        b, a = hp_coeffs(post_hz, rate)
        y = lfilter(a, b, y)
    v = y[latency:latency + len(x)]
    return x * input_gain, v


def rising_parts(x, v):
    """The two slow parts of the ramp (0 -> +4 and 0 -> -4, 4 s each), the
    curve as a function of x, positive and negative."""
    dx = np.diff(x, prepend=x[0])
    out = {}
    for sgn in (1, -1):
        m = (sgn * x > 0) & (sgn * dx > 0) & (np.abs(dx) < 1e-3)
        xs, vs = sgn * x[m], sgn * v[m]
        o = np.argsort(xs, kind='stable')
        out[sgn] = (xs[o], vs[o])
    return out


def hermite_eval(u, y, d, q):
    """Cubic Hermite through knots (u, y, d) at q (held flat beyond the ends)."""
    q = np.asarray(q, np.float64)
    k = np.clip(np.searchsorted(u, q, side='right') - 1, 0, len(u) - 2)
    h = u[k + 1] - u[k]
    t = np.clip((q - u[k]) / h, 0, 1)
    t2, t3 = t * t, t * t * t
    val = ((2 * t3 - 3 * t2 + 1) * y[k] + (t3 - 2 * t2 + t) * h * d[k] + (-2 * t3 + 3 * t2) * y[k + 1]
           + (t3 - t2) * h * d[k + 1])
    val = np.where(q <= u[0], y[0], val)
    val = np.where(q >= u[-1], y[-1], val)
    return val


def hermite_basis(u, q):
    """Matrix B (len(q) x 2 len(u)) with hermite(u, y, d)(q) = B @ [y; d]."""
    k = np.clip(np.searchsorted(u, q, side='right') - 1, 0, len(u) - 2)
    h = u[k + 1] - u[k]
    t = np.clip((q - u[k]) / h, 0, 1)
    t2, t3 = t * t, t * t * t
    n = len(u)
    B = np.zeros((len(q), 2 * n))
    r = np.arange(len(q))
    B[r, k] += 2 * t3 - 3 * t2 + 1
    B[r, k + 1] += -2 * t3 + 3 * t2
    B[r, n + k] += (t3 - 2 * t2 + t) * h
    B[r, n + k + 1] += (t3 - t2) * h
    return B


def fit_hermite(X, V, p, pin0=True):
    """Least-squares Hermite values and slopes at knots p for samples (X, V);
    pin0: the value at x = 0 is 0."""
    sub = np.linspace(0, len(X) - 1, min(len(X), 40000)).astype(int)
    B = hermite_basis(p, X[sub])
    if pin0 and p[0] == 0:
        B = B[:, 1:]
    sol, *_ = np.linalg.lstsq(B, V[sub], rcond=None)
    if pin0 and p[0] == 0:
        sol = np.concatenate([[0.0], sol])
    n = len(p)
    return sol[:n], sol[n:]


def adaptive_knots(X, V, tol, xmin=0.0, start=6, max_knots=400):
    """Uniform knots on [xmin, max(X)], as few as give an LS Hermite within
    tol of every sample (the count grows by about 1.25 per try)."""
    n = start
    while True:
        p = np.linspace(xmin, X[-1], n)
        yk, dk = fit_hermite(X, V, p)
        err = float(np.max(np.abs(hermite_eval(p, yk, dk, X) - V)))
        if err <= tol or n >= max_knots:
            return p, yk, dk, err
        n = int(n * 1.25) + 1


def _side_slope(X, V, a, b):
    m = (X >= min(a, b)) & (X <= max(a, b))
    if m.sum() < 8:
        return None
    return np.polyfit(X[m], V[m], 2)


def find_kinks(X, V, step=5e-5, inner=1.2e-3, outer=8e-3, rel=0.08, floor=0.02, start=0.0):
    """Positions where the slope jumps: the slopes of straight-line fits just
    left and just right of a point (the +-inner zone, where the oversampler
    smears a corner, left out) differ by more than rel of the larger slope
    (and more than floor). Each kink is then placed where quadratic fits of
    the two sides meet."""
    q = np.arange(max(X[0], start), X[-1], step)
    f = np.interp(q, X, V)
    w = int(round((outer - inner) / step))
    gap = int(round(inner / step))
    kx = np.arange(w) - (w - 1) / 2.0
    kern = kx / np.sum(kx ** 2) / step
    # slope of the window starting at index i: sum(kern * f[i:i+w])
    sl = np.convolve(f, kern[::-1], mode='valid')  # sl[i] = window f[i:i+w]
    n = len(q)
    score = np.zeros(n)
    idx = np.arange(n)
    li = idx - gap - w  # left window start
    ri = idx + gap      # right window start
    ok = (li >= 0) & (ri + w <= n)
    L = np.zeros(n); R = np.zeros(n)
    L[ok] = sl[li[ok]]
    R[ok] = sl[ri[ok]]
    score[ok] = np.abs(R[ok] - L[ok]) / np.maximum(np.maximum(np.abs(L[ok]), np.abs(R[ok])), floor)
    kinks = []
    for j in np.argsort(-score):
        if score[j] < rel:
            break
        if any(abs(q[j] - k) < 2 * outer for k in kinks):
            continue
        kinks.append(q[j])
        if len(kinks) > 8:
            break
    # the score peaks at the middle of the smeared corner (or jump): use it as is
    return [float(k) for k in sorted(kinks)]


def refine_kink(X, V, k, inner=1.2e-3, outer=8e-3, span=None):
    span = outer + 0.004 if span is None else span
    L = _side_slope(X, V, k - span, k - inner - 0.0005)
    R = _side_slope(X, V, k + inner + 0.0005, k + span)
    if L is None or R is None:
        return float(k)
    r = np.roots(np.polysub(L, R))
    r = r[np.isreal(r)].real
    r = r[np.abs(r - k) < outer]
    if len(r):
        return float(r[np.argmin(np.abs(r - k))])
    # no meeting point: a jump; place it where the recording crosses the
    # middle of the two sides
    m = (X > k - span) & (X < k + span)
    xs, vs = X[m], V[m]
    mid = 0.5 * (np.polyval(L, xs) + np.polyval(R, xs))
    sgn = np.sign(vs - mid)
    ch = np.nonzero(np.diff(sgn) != 0)[0]
    if not len(ch):
        return float(k)
    j = ch[np.argmin(np.abs(xs[ch] - k))]
    return float(0.5 * (xs[j] + xs[j + 1]))


def _sparse_hermite(p, q):
    from scipy.sparse import csr_matrix
    n = len(p)
    h = p[1] - p[0]
    k = np.clip(np.floor((q - p[0]) / h).astype(np.int64), 0, n - 2)
    t = np.clip((q - p[k]) / h, 0, 1)
    t2, t3 = t * t, t * t * t
    r = np.repeat(np.arange(len(q)), 4)
    c = np.stack([k, k + 1, n + k, n + k + 1], 1).ravel()
    v = np.stack([2 * t3 - 3 * t2 + 1, -2 * t3 + 3 * t2, (t3 - 2 * t2 + t) * h, (t3 - t2) * h], 1).ravel()
    return csr_matrix((v, (r, c)), shape=(len(q), 2 * n))


def _ls_uniform(Xs, Vs, a, b, n, pin):
    p = np.linspace(a, b, n)
    B = _sparse_hermite(p, Xs)
    M = (B.T @ B).toarray()
    rhs = B.T @ Vs
    M += 1e-13 * np.trace(M) / len(M) * np.eye(len(M))
    if pin:
        sol = np.linalg.solve(M[1:, 1:], rhs[1:])
        sol = np.concatenate([[0.0], sol])
    else:
        sol = np.linalg.solve(M, rhs)
    yk, dk = sol[:n], sol[n:]
    e = float(np.max(np.abs(hermite_eval(p, yk, dk, Xs) - Vs)))
    return p, yk, dk, e


def segmented_fit(X, V, edges, tol, margin, min_h=0.0):
    """Hermite pieces between edges (kinks and fixed cuts); samples within
    margin of an inner edge are left out, each piece extrapolates to its
    edges. The knot count per piece grows (error ~ h^4) until tol is met, but
    knots stay at least min_h apart: with knots closer than a few samples of
    the ramp, the least-squares piece is free to wiggle between the samples,
    and the oversampled signal of every other recording lands there."""
    segs = []
    err = 0.0
    for a, b in zip(edges[:-1], edges[1:]):
        lo = a + (margin if a > edges[0] else 0.0)
        hi = b - (margin if b < edges[-1] else 0.0)
        m = (X >= lo) & (X <= hi)
        Xs, Vs = X[m], V[m]
        if len(Xs) < 20:
            continue
        p_lo, p_hi = (a if a == edges[0] else Xs[0]), (b if b == edges[-1] else Xs[-1])
        n_max = 400 if min_h <= 0 else int(max(6, min(400, (p_hi - p_lo) / min_h + 1)))
        n = min(6, n_max)
        for _ in range(12):
            # knots only where there are samples; the piece reaches its
            # edges by straight extension from its end knots
            p, yk, dk, e = _ls_uniform(Xs, Vs, p_lo, p_hi, n, a == 0.0)
            if e <= tol or n >= n_max:
                break
            n = min(n_max, max(n + 2, int(n * min(4.0, (e / tol) ** 0.25) * 1.1)))
        err = max(err, e)
        segs.append(dict(start=float(a), u0=float(p[0]), h=float(p[1] - p[0]), y=yk.tolist(), d=dk.tolist()))
    return segs, err


def filtered_pairs(setting, sig, pre, post_hz, rate=48000, input_gain_db=0.0):
    """(z, f) pairs for a mode with a filter in front of its curve: z is the
    curve input (oversampled, pre-filtered) brought to the host rate through
    the same down filter as the audio, f the recording with the 10 Hz
    high-pass undone. For slow signals f(Down z) = Down f(z) closely; only
    valid before the first sample the Clip Guard holds at full scale."""
    from fitlib import oversampler, gain_db
    from shapemodel import pre_filter
    os_ = oversampler(1, False)
    x = signal(rate, sig)
    pre_n = int(round(0.5 * rate))
    xin = np.concatenate([np.zeros(pre_n), x, np.zeros(8192 + 4096)])
    u = os_.up(xin) * gain_db(input_gain_db)
    z = pre_filter(pre, u, rate * os_.F)
    zd = os_.down(z)[pre_n:pre_n + len(x) + 8192]
    y = recording(rate, setting, sig)[:, 0]
    if post_hz:
        b, a = hp_coeffs(post_hz, rate)
        y = lfilter(a, b, y)
    return zd, y


def joint_fit(X, V, edges, tol, margin, pin0=True, max_iter=14, jumps=()):
    """Hermite pieces between edges, fitted together so that the curve is
    continuous at every inner edge (a kink: the value is shared, the slopes on
    the two sides are free), except at the inner edges listed in jumps (by
    index into edges), where the value may jump. Each piece has uniform knots
    from its edge to the next edge; samples within margin of an inner edge are
    left out (there the oversampler smears a corner). The knot count of a piece
    grows (error ~ h^4) while it misses tol and the error still falls."""
    jumps = set(jumps)
    from scipy.sparse import csr_matrix
    from scipy.sparse.linalg import spsolve
    m = len(edges) - 1
    sel = []
    nmax = []
    for i in range(m):
        a, b = edges[i], edges[i + 1]
        # the start of the ramp (x = 0) is a corner in time too: left out
        lo = a + (margin if i > 0 else 0.25 * margin)
        hi = b - (margin if i < m - 1 else 0.0)
        s = np.nonzero((X >= lo) & (X <= hi))[0]
        sel.append(s)
        # at least 4 samples per knot interval
        nmax.append(int(min(400, max(2, len(s) // 4 + 1))))
    n = [min(nmax[i], 6) if len(sel[i]) >= 20 else 2
         for i in range(m)]
    last_err = [np.inf] * m
    for it in range(max_iter):
        # variable layout: values (shared at inner edges), then slopes
        vidx, sidx = [], []
        nv = 0
        for i in range(m):
            first = nv - 1 if (i > 0 and i not in jumps) else nv
            idx = np.arange(first, first + n[i])
            nv = first + n[i]
            vidx.append(idx)
        ns = 0
        for i in range(m):
            sidx.append(nv + ns + np.arange(n[i]))
            ns += n[i]
        nvar = nv + ns
        rows, cols, vals, rhs = [], [], [], []
        r0 = 0
        for i in range(m):
            s = sel[i]
            if not len(s):
                continue
            p = np.linspace(edges[i], edges[i + 1], n[i])
            h = p[1] - p[0]
            q = X[s]
            k = np.clip(np.floor((q - p[0]) / h).astype(np.int64), 0, n[i] - 2)
            t = np.clip((q - p[k]) / h, 0, 1)
            t2, t3 = t * t, t * t * t
            rr = r0 + np.arange(len(q))
            for c_, v_ in ((vidx[i][k], 2 * t3 - 3 * t2 + 1), (vidx[i][k + 1], -2 * t3 + 3 * t2),
                           (sidx[i][k], (t3 - 2 * t2 + t) * h), (sidx[i][k + 1], (t3 - t2) * h)):
                rows.append(rr)
                cols.append(c_)
                vals.append(v_)
            rhs.append(V[s])
            r0 += len(q)
        A = csr_matrix((np.concatenate(vals), (np.concatenate(rows), np.concatenate(cols))), shape=(r0, nvar))
        bvec = np.concatenate(rhs)
        keep = np.ones(nvar, bool)
        if pin0 and edges[0] == 0.0:
            keep[0] = False  # the value at 0 is 0
        Ak = A[:, keep]
        M = (Ak.T @ Ak).tocsc()
        diag = M.diagonal()
        from scipy.sparse import diags
        M = M + diags(1e-13 * max(diag.mean(), 1e-30) * np.ones(M.shape[0]))
        sol_k = spsolve(M, Ak.T @ bvec)
        sol = np.zeros(nvar)
        sol[keep] = sol_k
        segs, errs = [], []
        grow = False
        for i in range(m):
            p = np.linspace(edges[i], edges[i + 1], n[i])
            yk, dk = sol[vidx[i]], sol[sidx[i]]
            e = float(np.max(np.abs(hermite_eval(p, yk, dk, X[sel[i]]) - V[sel[i]]))) if len(sel[i]) else 0.0
            errs.append(e)
            segs.append(dict(start=float(edges[i]), u0=float(p[0]), h=float(p[1] - p[0]), y=yk.tolist(), d=dk.tolist()))
            # grow while the error is above tol and still falls (it stops at
            # the recording's noise floor)
            if e > tol and n[i] < nmax[i] and len(sel[i]) >= 20 and e < 0.8 * last_err[i]:
                n[i] = min(nmax[i], max(n[i] + 2, int(n[i] * min(4.0, (e / tol) ** 0.25) * 1.1)))
                grow = True
            last_err[i] = e
        if not grow:
            break
    return segs, max(errs) if errs else 0.0


def joint_fit_refined(X, V, edges, tol, margin, rounds=4):
    """joint_fit, then where a piece misses tol by more than 3x, a kink is
    placed at its worst sample (refined from the two sides) and the pieces
    refitted."""
    edges = list(edges)

    def jumps_of(edges):
        # a kink where a rising curve runs into a flat part (slope on the right
        # below 5 % of the slope on the left) is where the measured curves
        # step (pack ramps: a one-sample drop with pre-ringing); the value may
        # jump there. Everywhere else the curve is continuous.
        out = set()
        for i in range(1, len(edges) - 1):
            k = edges[i]
            L = _side_slope(X, V, k - 6 * margin, k - 1.2 * margin)
            R = _side_slope(X, V, k + 1.2 * margin, k + 6 * margin)
            if L is None or R is None:
                continue
            sl, sr = np.polyval(np.polyder(L), k), np.polyval(np.polyder(R), k)
            if abs(sl) > 0.05 and abs(sr) < 0.05 * abs(sl):
                out.add(i)
        return out

    for _ in range(rounds + 1):
        segs, err = joint_fit(X, V, edges, tol, margin, jumps=jumps_of(edges))
        if err <= 3 * tol:
            return segs, err, edges
        added = False
        for g, a, b in zip(segs, edges[:-1], edges[1:]):
            lo = a + (margin if a > edges[0] else 0.0)
            hi = b - (margin if b < edges[-1] else 0.0)
            msk = (X >= lo) & (X <= hi)
            if msk.sum() < 40:
                continue
            Xs, Vs = X[msk], V[msk]
            p = g['u0'] + g['h'] * np.arange(len(g['y']))
            res = np.abs(hermite_eval(p, np.asarray(g['y']), np.asarray(g['d']), Xs) - Vs)
            if res.max() <= 3 * tol:
                continue
            k0 = float(Xs[np.argmax(res)])
            room = min(k0 - a, b - k0)
            if room < 4 * margin:
                continue
            k = refine_kink(X, V, k0, span=min(0.012, 0.9 * room))
            if a + 2 * margin < k < b - 2 * margin and all(abs(k - e2) > 2 * margin for e2 in edges):
                edges.append(k)
                added = True
        edges.sort()
        if not added:
            break
    segs, err = joint_fit(X, V, edges, tol, margin, jumps=jumps_of(edges))
    return segs, err, edges


def segmented_fit_refined(X, V, edges, tol, margin, fixed=(), rounds=4, min_h=0.0):
    """segmented_fit, then where a piece misses tol by more than 3x, a kink
    is placed at its worst sample (refined from the two sides, the side
    windows kept clear of the neighbouring edges) and the pieces refitted."""
    edges = list(edges)
    for _ in range(rounds + 1):
        segs, err = segmented_fit(X, V, edges, tol, margin, min_h)
        if err <= 3 * tol:
            return segs, err, edges
        added = False
        for a, b in zip(edges[:-1], edges[1:]):
            lo = a + (margin if a > edges[0] else 0.0)
            hi = b - (margin if b < edges[-1] else 0.0)
            m = (X >= lo) & (X <= hi)
            if m.sum() < 40:
                continue
            Xs, Vs = X[m], V[m]
            n = max(6, min(400, int((hi - lo) / 0.002)))
            p, yk, dk, e = _ls_uniform(Xs, Vs, Xs[0], Xs[-1], n, a == 0.0)
            if e <= 3 * tol:
                continue
            res = np.abs(hermite_eval(p, yk, dk, Xs) - Vs)
            k0 = float(Xs[np.argmax(res)])
            room = min(k0 - a, b - k0)
            if room < 4 * margin:
                continue
            k = refine_kink(X, V, k0, span=min(0.012, 0.9 * room))
            if a + 2 * margin < k < b - 2 * margin and all(abs(k - e2) > 2 * margin for e2 in edges):
                edges.append(k)
                added = True
        edges.sort()
        if not added:
            break
    segs, err = segmented_fit(X, V, edges, tol, margin, min_h)
    return segs, err, edges
