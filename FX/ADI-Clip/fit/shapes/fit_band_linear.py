"""Tape and Amp inside a band of the four-band mode: their linear chain there.

Source: tables/impulse_freqresp/48000/ (the pack's spectra of impulse_long's
impulse responses, 0.001 impulse: far below any bending of the curves). For
each recorded band that holds Tape or Amp (R2-X: `4b_mixC_in+6_solo<b>` Tape in
every band, `4b_mixedmodes_in+6_solo3` Amp, `_solo4` Tape, `4b_mixD_in+12_solo2`
Amp), the band's response is divided by the same band of the plain split
(`4b_xodef_solo<b>`, every band Soft at Soften 0, a straight line at that
level) and by the Input Gain; what is left is the mode's own linear chain in a
band (the oversampler and the split cancel).

Two structures are compared, each with its gain fitted (least squares on the
complex ratio, bins where the band is within 20 dB of its peak):
  single  the mode's single-band chain (fit_linear.py: high-pass, Tape's bell
          and shelf in front of the curve, the 10 Hz high-pass after it)
  bare    gain and the 10 Hz high-pass after the curve only
The structure with the smaller error is written to $FIT_OUT/band.json and
used by the plug-in when it shapes a band (Settings::fourBand).

usage: python fit_band_linear.py
"""
import csv
import json
import os

import numpy as np
from scipy.signal import freqz

import rbj
from lsfit import hp_coeffs
from shapemodel import hp_bilinear

from fitlib import PACK
OUT = os.environ.get('FIT_OUT', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'gen'))
FS_OS = 96000.0  # the shaper's rate at 48 kHz, 2x (realtime default, as recorded)

CASES = {4: [('4b_mixC_in+6_solo1', 1, 6), ('4b_mixC_in+6_solo2', 2, 6), ('4b_mixC_in+6_solo3', 3, 6),
             ('4b_mixC_in+6_solo4', 4, 6), ('4b_mixedmodes_in+6_solo4', 4, 6)],
         7: [('4b_mixedmodes_in+6_solo3', 3, 6), ('4b_mixD_in+12_solo2', 2, 12)]}


def spectrum(name):
    rows = list(csv.reader(open(f'{PACK}/tables/impulse_freqresp/48000/{name}.csv')))
    h = rows[0]
    d = np.array([[float(v) if v else np.nan for v in r] for r in rows[1:]])
    im, ip = h.index('I0.001_mag_db'), h.index('I0.001_phase_deg')
    return d[:, 0], d[:, im], d[:, ip]


def chain(kind, mode1, lin, f):
    """Complex response of the chain at frequencies f (gain 0 dB)."""
    w = 2 * np.pi * f / FS_OS
    p = dict(zip(lin[str(mode1)]['names'], lin[str(mode1)]['snapped']))
    H = freqz(*hp_coeffs(p['post_hz'], FS_OS), worN=w)[1]
    if kind == 'single':
        H = H * freqz(*hp_bilinear(p['pre_hz'], FS_OS), worN=w)[1]
        if mode1 == 4:
            H = H * freqz(*rbj.peaking(p['bell_hz'], p['bell_q'], p['bell_db'], FS_OS), worN=w)[1]
            H = H * freqz(*rbj.highshelf(p['shelf_hz'], p['shelf_q'], p['shelf_db'], FS_OS), worN=w)[1]
    return H


def main():
    lin = json.load(open(os.path.join(OUT, 'linear.json')))
    out = {}
    for mode1, cases in CASES.items():
        F, R = [], []
        for name, band, gdb in cases:
            f, mb, pb = spectrum(f'4b_xodef_solo{band}')
            _, mx, px = spectrum(name)
            ok = np.isfinite(mb) & np.isfinite(mx) & (mb > np.nanmax(mb) - 20) & (f >= 20) & (f <= 20000)
            ratio = 10 ** ((mx - mb - gdb) / 20) * np.exp(1j * np.deg2rad(px - pb))
            F.append(f[ok])
            R.append(ratio[ok])
        F, R = np.concatenate(F), np.concatenate(R)
        res = {}
        for kind in ('single', 'bare'):
            H = chain(kind, mode1, lin, F)
            g = float(np.real(np.vdot(H, R) / np.vdot(H, H)))
            err = R - g * H
            res[kind] = dict(gain_db=20 * np.log10(g), rms=float(np.sqrt(np.mean(np.abs(err) ** 2))),
                             worst=float(np.max(np.abs(err))))
            print(f'mode {mode1} {kind:6s}: gain {res[kind]["gain_db"]:+.4f} dB, error rms {res[kind]["rms"]:.2e} '
                  f'worst {res[kind]["worst"]:.2e} ({len(F)} bins)')
        best = min(res, key=lambda k: res[k]['rms'])
        # the gain is snapped like fit_linear.py snaps: fewest digits within 1.05 x the error
        g = res[best]['gain_db']
        H = chain(best, mode1, lin, F)
        base = res[best]['rms']
        for digits in range(2, 7):
            v = float(f'{g:.{digits}g}')
            if np.sqrt(np.mean(np.abs(R - 10 ** (v / 20) * H) ** 2)) <= 1.05 * base:
                g = v
                break
        out[str(mode1)] = dict(structure=best, gain_db=g, fits=res)
        print(f'mode {mode1}: in a band = {best}, gain {g} dB')
    json.dump(out, open(os.path.join(OUT, 'band.json'), 'w'), indent=1)


if __name__ == '__main__':
    main()
