"""Build the anchor curves of a ramp-readable mode from the pack.
usage: python build_ramp_mode.py <pack mode 1..8> <post_hz or 0> <out.json> [--kinks] [--joint] [--no-polish]

Kinks: by default the pieces are cut only where a piece cannot meet the
tolerance (curves.segmented_fit_refined places a cut at its worst sample);
--kinks also cuts at every slope change found by curves.find_kinks (those
cuts proved to be strong curvature, not corners, in the diode modes, and the
pieces did not meet there). --joint fits the pieces
together, continuous except where the curve runs into a flat part.

Every cut and every point where a curve meets the Threshold is then refitted
through the exact forward model of the ramp recording (polish.py), unless
--no-polish.
"""
import sys, json, time
from anchors import *
from fitlib import has_recording
mode1 = int(sys.argv[1]); post = float(sys.argv[2]) or None; out = sys.argv[3]
kinks = '--kinks' in sys.argv
joint = '--joint' in sys.argv
polish_on = '--no-polish' not in sys.argv
if polish_on:
    from polish import polish_anchor
anchors = []
for thr in THR_ROWS:
    for soft in range(0, 101):
        name = setting_name(mode1, soft, thr)
        if not has_recording(48000, name, 'ramp'):
            continue
        t = time.time()
        a = build_anchor(mode1, soft, thr, post, extra_gains=(6, 12, 18, 24) if thr == 0 else (), kinks=kinks, joint=joint)
        info = lambda sd: '%d seg/%d knots err %.1e kinks %s u_end %.3f clamp %d' % (len(sd['segments']), sum(len(g['y']) for g in sd['segments']), sd['err'], [round(k, 4) for k in sd['kinks']], sd['u_end'], sd['clamped'])
        print(name, '| +', info(a['pos']), '| -', info(a['neg']), '| %.1fs' % (time.time() - t), flush=True)
        if polish_on:
            t = time.time()
            a = polish_anchor(mode1, a, post, log=lambda s: print(s, flush=True))
            print('  polish %.1fs' % (time.time() - t), flush=True)
        anchors.append(a)
json.dump({'mode1': mode1, 'post_hz': post, 'pre': None, 'kinks': kinks, 'joint': joint, 'polish': polish_on,
           'anchors': anchors}, open(out, 'w'))
