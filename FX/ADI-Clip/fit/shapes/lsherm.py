"""Least-squares refinement of anchor curves through the exact forward model,
for modes with a filter in front of the curve (Tape, Amp), whose curve cannot
be read off the ramp.

The curve of one polarity is the same object anchors.py stores: Hermite
pieces on uniform knots (value and slope per knot), continued with the end
slope, clamped at the Threshold. The output of a recording is linear in the
knot values and slopes wherever the clamp does not act (where it acts, the
output is the constant limit, decided from the previous pass), so the knots
are found by linear least squares against the recordings, sample for sample;
rows where the reference is at full scale are left out (Clip Guard).
"""
import numpy as np
from scipy.sparse import csr_matrix

from lsfit import Recording  # noqa: F401  (forward model, post-filter handling)


class HermiteBasis:
    def __init__(self, sides):
        """sides: {+1: [knots array per segment], -1: [...]} in curve-input units."""
        self.sides = sides
        self.layout = []
        k = 0
        for sg in (1, -1):
            for p in sides[sg]:
                self.layout.append((sg, np.asarray(p, np.float64), k))
                k += 2 * len(p)
        self.K = k

    def design(self, z):
        rows, cols, vals = [], [], []
        N = len(z)
        idx = np.arange(N)
        for sg in (1, -1):
            segs = [(p, k0) for s2, p, k0 in self.layout if s2 == sg]
            a = sg * z
            on = a >= 0 if sg > 0 else a > 0
            # segment index: last segment whose start <= a
            starts = np.array([p[0] for p, _ in segs])
            si = np.clip(np.searchsorted(starts, a, side='right') - 1, 0, len(segs) - 1)
            for j, (p, k0) in enumerate(segs):
                m = on & (si == j)
                if not m.any():
                    continue
                q = a[m]
                n = len(p)
                h = p[1] - p[0]
                kk = np.clip(np.floor((q - p[0]) / h).astype(np.int64), 0, n - 2)
                t = (q - p[kk]) / h
                beyond = q > p[-1]
                before = q < p[0]
                t = np.clip(t, 0, 1)
                t2, t3 = t * t, t * t * t
                w = [2 * t3 - 3 * t2 + 1, -2 * t3 + 3 * t2, (t3 - 2 * t2 + t) * h, (t3 - t2) * h]
                c = [k0 + kk, k0 + kk + 1, k0 + n + kk, k0 + n + kk + 1]
                # beyond the last knot: y_end + d_end (q - p_end)
                w[0] = np.where(beyond | before, 0.0, w[0])
                w[1] = np.where(beyond, 1.0, np.where(before, 0.0, w[1]))
                w[2] = np.where(beyond, 0.0, np.where(before, q - p[0], w[2]))
                w[3] = np.where(beyond, q - p[-1], np.where(before, 0.0, w[3]))
                c[0] = np.where(before, k0, c[0])
                w[0] = np.where(before, 1.0, w[0])
                c[2] = np.where(before, k0 + n, c[2])
                if p[0] == 0.0:
                    # the curve passes through 0 (left
                    # free, Amp at Soften 100 % settled 8e-6 apart on the two
                    # sides, heard as a step at every zero crossing)
                    w[0] = np.where(c[0] == k0, 0.0, w[0])
                r = idx[m]
                for ww, cc in zip(w, c):
                    rows.append(r)
                    cols.append(cc)
                    vals.append(ww * sg)
        return csr_matrix((np.concatenate(vals), (np.concatenate(rows), np.concatenate(cols))), shape=(N, self.K))

    def evaluate(self, c, z):
        return self.design(z) @ c

    def coefficients_from(self, fn):
        """Knot values and slopes of fn (fn(z) for z >= 0 per side: fn(sg, a), slope by differences)."""
        c = np.zeros(self.K)
        for sg, p, k0 in self.layout:
            n = len(p)
            c[k0:k0 + n] = fn(sg, p)
            e = 1e-6
            c[k0 + n:k0 + 2 * n] = (fn(sg, p + e) - fn(sg, np.maximum(p - e, 0))) / (p + e - np.maximum(p - e, 0))
            if p[0] == 0.0:
                c[k0] = 0.0  # pinned (design())
        return c

    def to_sides(self, c):
        out = {}
        for sg, p, k0 in self.layout:
            n = len(p)
            out.setdefault(sg, []).append(dict(start=float(p[0]), u0=float(p[0]), h=float(p[1] - p[0]), y=c[k0:k0 + n].tolist(),
                                               d=c[k0 + n:k0 + 2 * n].tolist()))
        return out


def system(rec, basis, c_prev, limit):
    N2 = len(rec.z)
    Phi = basis.design(rec.z)
    const = np.zeros(N2)
    if limit is not None and c_prev is not None:
        g = Phi @ c_prev
        hi, lo = g >= limit, g <= -limit
        keep = ~(hi | lo)
        const[hi], const[lo] = limit, -limit
        Phi = csr_matrix(Phi.multiply(keep[:, None]))
    used = np.nonzero(rec.used)[0]
    Du = rec.D[used]
    A = (Du @ Phi) * rec.outgain
    tgt = rec.base_target() - rec.corr
    b = tgt[used] - (Du @ const) * rec.outgain
    return A, b


def curve_out(rec, basis, c, limit):
    v = basis.evaluate(c, rec.z)
    return np.clip(v, -limit, limit) if limit is not None else v


def solve(recs, basis, c0, limit, passes=4, reg=1e-9, verbose=False):
    weights = []
    for r in recs:
        lvl = np.mean(r.ref[r.used] ** 2) if r.used.any() else 1.0
        weights.append(1.0 / (max(lvl, 1e-12) * max(r.used.sum(), 1)))
    K = basis.K
    c = c0
    for p in range(passes):
        for r in recs:
            r.update_correction(curve_out(r, basis, c, limit))
        AtA = np.zeros((K, K))
        Atb = np.zeros(K)
        for r, w in zip(recs, weights):
            A, b = system(r, basis, c, limit)
            AtA += w * (A.T @ A).toarray()
            Atb += w * (A.T @ b)
        # small pull towards the previous curve where the data says little
        lam = reg * np.trace(AtA) / K
        c = np.linalg.solve(AtA + lam * np.eye(K), Atb + lam * c)
        if verbose:
            print('   pass', p, ' '.join(f'{d:.1f}' for d in report(recs, basis, c, limit)[0]), flush=True)
    return c


def report(recs, basis, c, limit):
    Ds, Ps = [], []
    for r in recs:
        y = np.clip(r.output(curve_out(r, basis, c, limit)), -1, 1)
        ok = r.valid & (np.abs(r.ref) < 0.9995)
        e = (y - r.ref)[ok]
        ref = r.ref[r.valid]
        Ds.append(20 * np.log10(max(1e-30, np.sqrt(np.sum(e ** 2) / max(1e-30, np.sum(ref ** 2))))))
        Ps.append(20 * np.log10(max(1e-30, np.max(np.abs(e)) / max(1e-30, np.max(np.abs(ref))))))
    return Ds, Ps


def system_exact(rec, basis, c_prev, limit, row_step=2):
    """A c = b with the post filter in the model itself (no inverse filtering
    of the reference): each column is Down(post(phi_k(z))), built one by one;
    rows are the used rows (every row_step-th)."""
    from scipy.sparse import csc_matrix
    N2 = len(rec.z)
    Phi = basis.design(rec.z)
    const = np.zeros(N2)
    if limit is not None and c_prev is not None:
        g = Phi @ c_prev
        hi, lo = g >= limit, g <= -limit
        keep = ~(hi | lo)
        const[hi], const[lo] = limit, -limit
        Phi = Phi.multiply(keep[:, None])
    Phi = csc_matrix(Phi)
    used = np.nonzero(rec.used)[0][::row_step]
    Du = rec.D[used]
    A = np.zeros((len(used), basis.K), np.float64)
    for k in range(basis.K):
        a, b_ = Phi.indptr[k], Phi.indptr[k + 1]
        if a == b_:
            continue
        rows = Phi.indices[a:b_]
        col = np.zeros(N2)
        col[rows] = Phi.data[a:b_]
        if rec.post_hz:
            col[rows[0]:] = rec.post_os(col[rows[0]:])
        A[:, k] = (Du @ col) * rec.outgain
    b = rec.ref[used] - (Du @ rec.post_os(const)) * rec.outgain
    return A, b


def solve_exact(recs, basis, c0, limit, passes=3, reg=1e-8, verbose=False, row_step=2):
    K = basis.K
    c = c0
    for p in range(passes):
        AtA = np.zeros((K, K))
        Atb = np.zeros(K)
        for r in recs:
            A, b = system_exact(r, basis, c, limit, row_step)
            w = 1.0 / max(1e-12, np.mean(b ** 2) * len(b))
            AtA += w * (A.T @ A)
            Atb += w * (A.T @ b)
        lam = reg * np.trace(AtA) / K
        c = np.linalg.solve(AtA + lam * np.eye(K), Atb + lam * c)
        if verbose:
            print('   pass', p, ' '.join(f'{d:.1f}' for d in report(recs, basis, c, limit)[0]), flush=True)
    return c


def runs_of(mask):
    """(start, stop) of the contiguous True stretches."""
    m = np.concatenate([[False], mask, [False]]).astype(np.int8)
    d = np.diff(m)
    return np.nonzero(d == 1)[0], np.nonzero(d == -1)[0]


def solve_runs(recs, basis, c0, limit_final, passes=4, reg=1e-8, verbose=False, min_run=8, free_passes=0):
    """As solve(), but the reference's high-pass is undone stretch by stretch
    between the samples the Clip Guard holds at full scale, each stretch with
    its own unknown integration constant (eliminated by removing each
    stretch's mean). No guard hold-off is needed and nothing the guard did
    leaks into later samples.

    free_passes: the first passes leave the Threshold clamp out, so that the
    curve near the Threshold is set by the data and not by where the start
    curve happened to reach the clamp (with the clamp
    decided from the start curve, the samples just above the Threshold were
    held at the clamp for good and Amp at Soften 0 settled 9e-3 off there)."""
    from scipy.sparse import csr_matrix as _csr
    K = basis.K
    c = c0
    for p in range(passes):
        limit = None if p < free_passes else limit_final
        AtA = np.zeros((K, K))
        Atb = np.zeros(K)
        for r in recs:
            r.update_correction(curve_out(r, basis, c, limit))
            ok = r.valid & (np.abs(r.ref) < 0.9995)
            st, sp = runs_of(ok)
            keep = (sp - st) >= min_run
            st, sp = st[keep], sp[keep]
            b_, a_ = hp_inv_coeffs(r)
            rows, tgt, rid = [], [], []
            for j, (s0, s1) in enumerate(zip(st, sp)):
                y = r.ref[s0:s1]
                if r.post_hz:
                    v = np.empty(len(y))
                    v[0] = 0.0
                    v[1:] = np.cumsum((y[1:] - a_ * y[:-1]) / b_)
                else:
                    v = y.copy()
                rows.append(np.arange(s0, s1))
                tgt.append(v - r.corr[s0:s1])
                rid.append(np.full(s1 - s0, j))
            rows = np.concatenate(rows)
            tgt = np.concatenate(tgt)
            rid = np.concatenate(rid)
            N2 = len(r.z)
            Phi = basis.design(r.z)
            const = np.zeros(N2)
            if limit is not None and c is not None:
                g = Phi @ c
                hi, lo = g >= limit, g <= -limit
                keepz = ~(hi | lo)
                const[hi], const[lo] = limit, -limit
                Phi = _csr(Phi.multiply(keepz[:, None]))
            Du = r.D[rows]
            A = (Du @ Phi) * r.outgain
            bb = tgt - (Du @ const) * r.outgain
            nrun = int(rid.max()) + 1
            E = _csr((np.ones(len(rid)), (rid, np.arange(len(rid)))), shape=(nrun, len(rid)))
            cnt = np.asarray(E.sum(axis=1)).ravel()
            M = (E @ A).toarray() / cnt[:, None]
            mb = (E @ bb) / cnt
            w = 1.0 / max(1e-12, np.mean(bb ** 2) * len(bb))
            AtA += w * ((A.T @ A).toarray() - (M.T * cnt) @ M)
            Atb += w * (A.T @ bb - M.T @ (cnt * mb))
        lam = reg * np.trace(AtA) / K
        c = np.linalg.solve(AtA + lam * np.eye(K), Atb + lam * c)
        if verbose:
            print('   pass', p, ' '.join(f'{d:.1f}' for d in report(recs, basis, c, limit)[0]), flush=True)
    return c


def hp_inv_coeffs(r):
    """(b, p) of the host-rate one-pole high-pass y = b (x - x1) + p y1."""
    if not r.post_hz:
        return 1.0, 0.0
    p = np.exp(-2 * np.pi * r.post_hz / r.rate)
    return (1 + p) / 2, p
