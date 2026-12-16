"""Shared helpers for the shapes fit.

Inputs are only the recordings (signals, recordings, tables, tools/plan.py) and
the stock JUCE oversampler's impulse responses dumped by tools/OsDump (the
oversampler is the public library used as published).

The folder of recordings is given in the environment variable
ADICLIP_RECORDINGS; scratch files go to ADICLIP_FIT_WORK (default: work/ beside
this script).
"""
import os
import sys
import functools
import numpy as np
import soundfile as sf
from scipy.signal import oaconvolve

PACK = os.environ.get('ADICLIP_RECORDINGS')
if not PACK:
    raise SystemExit('ADICLIP_RECORDINGS is not set (the folder of recordings)')
PACK = PACK.replace(os.sep, '/')
WORK = os.environ.get('ADICLIP_FIT_WORK') or os.path.join(os.path.dirname(os.path.abspath(__file__)), 'work')
WORK = WORK.replace(os.sep, '/')
OSDIR = WORK + '/osdump'
sys.path.insert(0, PACK + '/tools')
import plan as packplan  # noqa: E402


def gain_db(db):
    return 10.0 ** (db / 20.0)


@functools.lru_cache(maxsize=64)
def signal(rate, name):
    x, sr = sf.read(f'{PACK}/signals/{rate}/{name}.wav', dtype='float32', always_2d=True)
    assert sr == rate
    return x[:, 0].astype(np.float64)


@functools.lru_cache(maxsize=64)
def signal2(rate, name):
    x, sr = sf.read(f'{PACK}/signals/{rate}/{name}.wav', dtype='float32', always_2d=True)
    return x.astype(np.float64)


def recording(rate, setting, name):
    y, sr = sf.read(f'{PACK}/recordings/{rate}/{setting}/{name}.wav', dtype='float32', always_2d=True)
    assert sr == rate
    return y.astype(np.float64)


def has_recording(rate, setting, name):
    return os.path.exists(f'{PACK}/recordings/{rate}/{setting}/{name}.wav')


class Oversampler:
    """The stock JUCE oversampler as a linear multirate system, from its dumped
    impulse responses (time invariance checked on load)."""

    def __init__(self, exponent, offline):
        self.F = 1 << exponent
        path = f'{OSDIR}/os_{exponent}_{"off" if offline else "rt"}.txt'
        rows = {}
        for line in open(path):
            p = line.split()
            if p[0] == 'latency':
                self.latency = float(p[1])
            else:
                rows[p[0]] = np.array([float(v) for v in p[2:]])
        F = self.F
        up, up1 = rows['up'], rows['up1']
        assert np.max(np.abs(up[:-F] - up1[F:])) < 1e-6 * max(1e-30, np.max(np.abs(up))), 'up path not time invariant'
        self.h_up = self._trim(up)
        self.h_down = [self._trim(rows[f'down{r}']) for r in range(F)]

    @staticmethod
    def _trim(h):
        nz = np.nonzero(np.abs(h) > 1e-12)[0]
        return h[: nz[-1] + 1] if len(nz) else h[:1]

    def up(self, x):
        F = self.F
        if F == 1:
            return x * self.h_up[0] if len(self.h_up) == 1 else oaconvolve(x, self.h_up)[: len(x)]
        z = np.zeros(len(x) * F)
        z[::F] = x
        return oaconvolve(z, self.h_up)[: len(z)]

    def down(self, s):
        F = self.F
        n = len(s) // F
        y = np.zeros(n)
        for r in range(F):
            y += oaconvolve(s[r::F][:n], self.h_down[r])[:n]
        return y


@functools.lru_cache(maxsize=16)
def oversampler(exponent, offline):
    return Oversampler(exponent, offline)


def settings_index():
    """setting id -> dict(set=..., block=..., os_rt=..., os_off=..., offline=..., groups=set, rates=set, signals=...)"""
    out = {}
    for s in packplan.plan():
        e = out.setdefault(s['id'], dict(set=s['set'], block=s['block'], os_rt=s['os_rt'], os_off=s['os_off'],
                                         offline=s['offline'], groups=set(), rates=set(), signals=set()))
        e['groups'].add(s['group'])
        e['rates'].update(s['rates'])
        e['signals'].update(s['signals'])
    return out


def controls(setmap):
    """Plain control values from a setting's normalized parameters."""
    g = lambda k, d: setmap.get(k, d)  # noqa: E731
    return dict(
        mode=int(round(1 + 7 * g('Soft Mode', 0.0))) - 1,  # 0-based index
        soften=100.0 * g('Soften', 0.0),
        input_db=-24 + 48 * g('Input Gain', 0.5),
        output_db=-24 + 48 * g('Output Gain', 0.5),
        thr_db=-48 + 48 * g('Threshold', 1.0),
        ceil_db=-48 + 48 * g('Ceiling', 1.0),
        mix=100 * g('Mix', 1.0),
        guard=g('Clip Guard', 1.0) > 0.5,
        delta=g('Delta', 0.0) > 0.5,
        bypassed=g('Plugin Bypassed', 0.0) > 0.5,
        midside=-100 + 200 * g('Mid Side', 0.5),
        multi=g('4 Band Mode', 0.0) > 0.5,
    )


def os_exponent(entry):
    v = entry['os_off'] if entry['offline'] else entry['os_rt']
    return int(round(v * 5))


def shape_decided(entry):
    """True if the routing placeholders play no part in this single-band setting:
    no four-band, Mix 100 %, no Delta/Bypass, Mid Side 0, Clip Guard on, Ceiling
    and Output Gain at 0 dB (the placeholder guard is a plain clamp at 1.0, which
    is what the reference shows at those controls)."""
    c = controls(entry['set'])
    return (not c['multi'] and c['mix'] == 100 and not c['delta'] and not c['bypassed'] and abs(c['midside']) < 1e-9
            and c['guard'] and abs(c['ceil_db']) < 1e-9 and abs(c['output_db']) < 1e-9)


def dp(adi, ref):
    """README section 6: D and P in dB (both channels, whole file)."""
    adi = np.asarray(adi, np.float64)
    ref = np.asarray(ref, np.float64)
    e = adi - ref
    rr = np.sqrt(np.mean(ref ** 2))
    if rr == 0:
        return (-999.0 if np.max(np.abs(adi)) <= 1e-6 else 999.0), 0.0
    D = 20 * np.log10(max(np.sqrt(np.mean(e ** 2)), 1e-300) / rr)
    P = 20 * np.log10(max(np.max(np.abs(e)), 1e-300) / np.max(np.abs(ref)))
    return D, P


def simulate(shape_fn, rate, entry, sig, state=None):
    """Single-band engine path in numpy: 0.5 s pre-roll, upsample, input gain,
    shape (shape_fn(u, rate_os, controls) -> y), downsample, output gain, then
    the placeholder guard clamp at 1.0. Returns the output aligned like a
    recording (signal length + 8192, not shifted)."""
    c = controls(entry['set'])
    os_ = oversampler(os_exponent(entry), entry['offline'])
    X = signal2(rate, sig)
    pre = int(round(0.5 * rate))
    n = X.shape[0] + 8192
    outs = []
    chans = 1 if np.array_equal(X[:, 0], X[:, 1]) else 2
    for ch in range(chans):
        xin = np.concatenate([np.zeros(pre), X[:, ch], np.zeros(8192 + 4096)])
        # the plug-in's shaper receives float samples: the upsampled signal
        # in float, times the Input Gain in float, rounded as the plug-in
        # rounds them (the FFT convolution leaves ~1e-16 errors; a 0 dBFS
        # peak must arrive as exactly 1.0, as it does through the stock
        # half-band filter, whose centre phase is a plain copy)
        g32 = np.float32(np.float64(np.float32(10)) ** np.float64(np.float32(c['input_db']) * np.float32(0.05)))
        u = (os_.up(xin).astype(np.float32) * g32).astype(np.float64)
        y = shape_fn(u, rate * os_.F, c)
        out = os_.down(y) * gain_db(c['output_db'])
        outs.append(np.clip(out, -1.0, 1.0)[pre: pre + n])
    if chans == 1:
        outs.append(outs[0])
    return np.stack(outs, 1)
