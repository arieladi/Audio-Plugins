"""Linear least-squares fit of a memoryless curve through the exact forward model.

The plug-in path for one single-band recording is
    out = Down( post( clamp( g( pre( Up(x) * input_gain ) ) ) ) ) * output_gain
with Up/Down the stock JUCE oversampler (impulse responses from OsDump), pre and
post fixed linear filters of the mode (at the oversampled rate), g a smooth
curve and clamp an optional hard limit at the Threshold. g is a uniform cubic
B-spline in the warped coordinate t = z / (|z| + w) (the plug-in evaluates the
same spline), so the output is linear in the spline coefficients wherever the
clamp does not act; where it acts the output is the constant limit. The fit is
ordinary linear least squares against the recordings, sample for sample, with
the down filter written as an explicit sparse matrix.

The post filter (the 10 Hz high-pass of most modes) is moved to the reference
side: the target is post_host^-1(reference) and the small difference between
Down(post(v)) and post_host(Down(v)) is computed from the current fit and
taken off the target (a few passes converge).

Rows where the reference is at or near full scale are left out (the Clip
Guard, not part of the shapes, decides those).
"""
import numpy as np
from scipy.signal import lfilter
from scipy.sparse import csr_matrix, coo_matrix

from fitlib import controls, gain_db, os_exponent, oversampler, recording, signal


class Spline:
    """Uniform cubic B-spline in t = z / (|z| + w) over [-tmax, tmax] with n
    intervals (n + 3 coefficients). Beyond +-tmax the end value is held."""

    def __init__(self, n, w, zmax):
        self.n, self.w, self.zmax = n, float(w), float(zmax)
        self.tmax = zmax / (zmax + w)
        self.h = 2 * self.tmax / n
        self.K = n + 3

    def locate(self, z):
        t = z / (np.abs(z) + self.w)
        t = np.clip(t, -self.tmax, self.tmax)
        pos = (t + self.tmax) / self.h
        i = np.minimum(np.floor(pos).astype(np.int64), self.n - 1)
        u = pos - i
        u2, u3 = u * u, u * u * u
        W = np.stack([(1 - u) ** 3 / 6, (3 * u3 - 6 * u2 + 4) / 6, (-3 * u3 + 3 * u2 + 3 * u + 1) / 6, u3 / 6], 1)
        return i, W

    def evaluate(self, c, z):
        i, W = self.locate(z)
        return (c[i] * W[:, 0] + c[i + 1] * W[:, 1] + c[i + 2] * W[:, 2] + c[i + 3] * W[:, 3])

    def interpolate(self, fn):
        """Coefficients whose spline matches fn at the knots (least squares on a fine grid)."""
        t = np.linspace(-self.tmax, self.tmax, 8 * self.n + 1)
        z = self.w * t / (1 - np.abs(t))
        i, W = self.locate(z)
        rows = np.repeat(np.arange(len(z)), 4)
        cols = (i[:, None] + np.arange(4)).ravel()
        A = coo_matrix((W.ravel(), (rows, cols)), shape=(len(z), self.K)).tocsr()
        AtA = (A.T @ A).toarray() + 1e-12 * np.eye(self.K)
        return np.linalg.solve(AtA, A.T @ fn(z))


def hp_coeffs(fc, fs):
    """One-pole high-pass y = b (x - x1) + p y1, p = exp(-2 pi fc / fs), b = (1 + p) / 2."""
    p = np.exp(-2 * np.pi * fc / fs)
    b = (1 + p) / 2
    return np.array([b, -b]), np.array([1.0, -p])


def down_matrix(os_, nhost):
    F = os_.F
    rows, cols, vals = [], [], []
    n = np.arange(nhost)
    for r in range(F):
        for j, hj in enumerate(os_.h_down[r]):
            m = n + j
            ok = m < nhost
            rows.append(m[ok]); cols.append(F * n[ok] + r); vals.append(np.full(ok.sum(), hj))
    return csr_matrix((np.concatenate(vals), (np.concatenate(rows), np.concatenate(cols))), shape=(nhost, nhost * F))


GUARD_HOLD = 2048


class Recording:
    """One recording of a single-band setting. pre(u, fs) -> z; post_hz: corner
    of the one-pole high-pass after the curve (None for none); limits(z) ->
    (lo, hi) clamp levels or None."""

    def __init__(self, sid, entry, rate, sig, pre=None, post_hz=None, guard_level=0.9995, limit=None, rows=None):
        c = controls(entry['set'])
        self.c = c
        self.name = f'{sid}|{rate}|{sig}'
        self.sid, self.sig = sid, sig
        self.os = oversampler(os_exponent(entry), entry['offline'])
        F = self.os.F
        self.fs = rate * F
        self.rate = rate
        x = signal(rate, sig)
        pre_n = int(round(0.5 * rate))
        n = len(x) + 8192
        xin = np.concatenate([np.zeros(pre_n), x, np.zeros(8192 + 4096)])
        u = self.os.up(xin) * gain_db(c['input_db'])
        self.z = pre(u, self.fs) if pre else u
        self.post_hz = post_hz
        self.outgain = gain_db(c['output_db'])
        self.limit = limit  # scalar clamp level (symmetric) or None
        self.nhost = len(xin)
        r = np.zeros(self.nhost)
        r[pre_n:pre_n + n] = recording(rate, sid, sig)[:, 0]
        self.ref = r
        self.valid = np.zeros(self.nhost, bool)
        self.valid[pre_n:pre_n + n] = True
        # Leave out samples at full scale and the 2048 samples after (and 64
        # before) each of them: the Clip Guard (not part of the shapes) acts
        # there and its effect lasts some hundreds of samples.
        full = np.abs(r) >= guard_level
        if full.any() and GUARD_HOLD:
            kern = np.ones(GUARD_HOLD + 64 + 1)
            near = np.convolve(full.astype(float), kern, mode='full')[64:64 + len(r)] > 0
        else:
            near = full
        self.used = self.valid & ~near
        if rows is not None:
            self.used &= rows(self)
        self.corr = np.zeros(self.nhost)
        self._D = None

    @property
    def D(self):
        if self._D is None:
            self._D = down_matrix(self.os, self.nhost)
        return self._D

    def post_os(self, v):
        return lfilter(*hp_coeffs(self.post_hz, self.fs), v) if self.post_hz else v

    def post_host_inv(self, y):
        if not self.post_hz:
            return y
        b, a = hp_coeffs(self.post_hz, self.rate)
        return lfilter(a, b, y)

    def curve_out(self, sp, c):
        v = sp.evaluate(c, self.z)
        if self.limit is not None:
            v = np.clip(v, -self.limit, self.limit)
        return v

    def output(self, v):
        return self.os.down(self.post_os(v)) * self.outgain

    def update_correction(self, v):
        """From the current curve output v: (1) where the reference is held at
        full scale (Clip Guard), put the model's own output in its place before
        undoing the high-pass, so the inverse does not carry the clamp forward;
        (2) the commutation correction of the post filter."""
        if not self.post_hz:
            return
        exact = self.os.down(self.post_os(v)) * self.outgain
        self.filled = np.where(self.valid & ~self.used, exact, self.ref)
        self.corr = self.post_host_inv(exact) - self.os.down(v) * self.outgain

    def base_target(self):
        return self.post_host_inv(getattr(self, 'filled', self.ref))

    def system(self, sp, c_prev=None):
        """(A, b, weightless) on used rows: A c = b, where clamped samples are
        fixed at the limit (decided from c_prev)."""
        i, W = sp.locate(self.z)
        N2 = len(self.z)
        free = np.ones(N2, bool)
        const = np.zeros(N2)
        if self.limit is not None and c_prev is not None:
            g = sp.evaluate(c_prev, self.z)
            hi = g >= self.limit
            lo = g <= -self.limit
            free = ~(hi | lo)
            const[hi] = self.limit
            const[lo] = -self.limit
        rows = np.repeat(np.arange(N2), 4)
        cols = (i[:, None] + np.arange(4)).ravel()
        vals = (W * free[:, None]).ravel()
        Phi = csr_matrix((vals, (rows, cols)), shape=(N2, sp.K))
        Du = self.D[np.nonzero(self.used)[0]]
        A = (Du @ Phi) * self.outgain
        tgt = self.base_target() - self.corr
        b = tgt[self.used] - (Du @ const) * self.outgain
        return A, b


def solve(recs, sp, reg=1e-10, passes=3, weights=None, c_init=None, verbose=True, fixed=None):
    """Fit the spline coefficients. reg weights a third-difference penalty
    (scaled to the data). fixed: dict index -> value held fixed (e.g. f(0)=0)."""
    if weights is None:
        weights = []
        for r in recs:
            lvl = np.mean(r.ref[r.used] ** 2) if r.used.any() else 1.0
            weights.append(1.0 / (max(lvl, 1e-12) * max(r.used.sum(), 1)))
    K = sp.K
    Dp = np.diff(np.eye(K), 3, axis=0)
    c = c_init
    for p in range(passes):
        if c is not None:
            for r in recs:
                r.update_correction(r.curve_out(sp, c))
        AtA = np.zeros((K, K))
        Atb = np.zeros(K)
        for r, w in zip(recs, weights):
            A, b = r.system(sp, c)
            AtA += w * (A.T @ A).toarray()
            Atb += w * (A.T @ b)
        M = AtA + reg * np.trace(AtA) / K * (Dp.T @ Dp)
        if fixed:
            for k, v in fixed.items():
                Atb -= M[:, k] * v
            idx = [k for k in range(K) if k not in fixed]
            sol = np.linalg.solve(M[np.ix_(idx, idx)], Atb[idx])
            c = np.zeros(K)
            c[idx] = sol
            for k, v in fixed.items():
                c[k] = v
        else:
            c = np.linalg.solve(M, Atb)
        if verbose:
            print(f'  pass {p}: ' + ' '.join(f'{v:.1f}' for v in report(recs, sp, c)[0]), flush=True)
        if not any(r.post_hz or r.limit is not None for r in recs):
            break
    return c


def report(recs, sp, c, clamp1=True):
    """Exact D and P (dB) per recording over its valid rows, rows near full
    scale left out of the error (the guard decides them)."""
    Ds, Ps = [], []
    for r in recs:
        y = r.output(r.curve_out(sp, c))
        if clamp1:
            y = np.clip(y, -1, 1)
        ok = r.valid & (np.abs(r.ref) < 0.9995)
        e = (y - r.ref)[ok]
        ref = r.ref[r.valid]
        Ds.append(20 * np.log10(max(1e-30, np.sqrt(np.sum(e ** 2) / max(1e-30, np.sum(ref ** 2))))))
        Ps.append(20 * np.log10(max(1e-30, np.max(np.abs(e)) / max(1e-30, np.max(np.abs(ref))))))
    return Ds, Ps
