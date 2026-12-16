"""The whole fit, from an empty output folder to the generated constants.

usage: ADICLIP_RECORDINGS=<recordings folder> ADICLIP_OSDUMP=<OsDump executable>
       python run_pipeline.py            (output folder: gen beside this script,
                                          emptied first; FIT_OUT=<folder> to use another)
Steps (each script's header says what it does):
  0. OsDump (tools/OsDump.cpp, built with tools/CMakeLists.txt): the stock JUCE
     oversampler's impulse responses -> $ADICLIP_FIT_WORK/osdump
  1. fit_linear.py       filters in front of / after the curves   -> gen/linear.json
     fit_band_linear.py  Tape and Amp inside a four-band band      -> gen/band.json
  2. fit_smooth.py       Soft mode closed form, Pade reach         -> gen/smooth.json
     fit_notch.py        Soft's step above the Threshold at Soften 0 -> gen/notch.json
  3. build_ramp_mode.py 2 3 5 6 8: anchor curves from the ramps, their corners
     refitted through the forward model (polish.py)                -> gen/anchors_m<n>.json
  4. fit_filtered_mode.py 4 7: anchors through the forward model   -> gen/anchors_m4/7.json
  5. model.json, then gen_cpp.py -> Source/ClipShapes.cpp (generated block)
  6. gen_checks.py -> Tests/ShapePackPoints.h (pack points the checks compare against)
Every step is deterministic; run twice, the generated files are identical
(compare_runs.py checks that).
"""
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
GEN = os.environ.get('FIT_OUT', os.path.join(HERE, 'gen'))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))  # FX/ADI-Clip
CPP = os.environ.get('FIT_CPP', os.path.join(ROOT, 'Source', 'ClipShapes.cpp'))
TESTH = os.environ.get('FIT_TESTH', os.path.join(ROOT, 'Tests', 'ShapePackPoints.h'))
OSDUMP = os.environ.get('ADICLIP_OSDUMP', '')
WORK = os.environ.get('ADICLIP_FIT_WORK') or os.path.join(HERE, 'work')
PY = sys.executable
# one thread per process: up to eleven fitting processes run side by side
ENV = dict(os.environ, FIT_OUT=GEN, PYTHONUNBUFFERED='1', OMP_NUM_THREADS='1', OPENBLAS_NUM_THREADS='1',
           MKL_NUM_THREADS='1')


def run(args, log):
    t = time.time()
    with open(os.path.join(GEN, log), 'w') as f:
        r = subprocess.run(args, cwd=HERE, env=ENV, stdout=f, stderr=subprocess.STDOUT)
    print(f'{" ".join(os.path.basename(a) for a in args[:3])}: exit {r.returncode}, {time.time() - t:.0f} s', flush=True)
    if r.returncode:
        raise SystemExit(f'step failed, see {log}')


def parallel(jobs):
    t = time.time()
    procs = []
    for args, log in jobs:
        f = open(os.path.join(GEN, log), 'w')
        procs.append((subprocess.Popen(args, cwd=HERE, env=ENV, stdout=f, stderr=subprocess.STDOUT), log, f))
    for p, log, f in procs:
        p.wait()
        f.close()
        if p.returncode:
            raise SystemExit(f'step failed, see {log}')
    print(f'{len(jobs)} anchor builds: {time.time() - t:.0f} s', flush=True)


def main():
    t0 = time.time()
    if os.path.exists(GEN):
        shutil.rmtree(GEN)
    os.makedirs(GEN)
    osd = os.path.join(WORK, 'osdump')
    if os.environ.get('FIT_KEEP_OSDUMP') != '1':
        if not OSDUMP:
            raise SystemExit('ADICLIP_OSDUMP is not set (the built OsDump executable)')
        if os.path.exists(osd):
            shutil.rmtree(osd)
        os.makedirs(osd)
        run([OSDUMP, osd.replace(os.sep, '/')], 'osdump.log')
    run([PY, 'fit_linear.py'], 'fit_linear.log')
    run([PY, 'fit_band_linear.py'], 'fit_band_linear.log')
    run([PY, 'fit_smooth.py'], 'fit_smooth.log')
    run([PY, 'fit_notch.py'], 'fit_notch.log')
    lin = json.load(open(os.path.join(GEN, 'linear.json')))
    post = {m: lin[str(m)]['snapped'][lin[str(m)]['names'].index('post_hz')] for m in (3, 4, 5, 6, 7, 8)}
    parallel([([PY, 'build_ramp_mode.py', str(m), repr(post.get(m, 0.0)), os.path.join(GEN, f'anchors_m{m}.json')],
               f'build_m{m}.log') for m in (2, 3, 5, 6, 8)]
             + [([PY, 'fit_filtered_mode.py', str(m), os.path.join(GEN, f'anchors_m{m}.json'), '3'], f'fit_m{m}.log')
                for m in (4, 7)])
    sm = json.load(open(os.path.join(GEN, 'smooth.json')))
    assert sm['best_knee'] == 'pade 7/6' and sm['best_law'] == 'knee', 'ClipShapes.cpp implements the [7/6] knee law'
    model = {'pade_reach': sm['pade_reach'], 'band_file': os.path.join(GEN, 'band.json'),
             'modes': {'1': {'kind': 'smooth', 'notch_file': os.path.join(GEN, 'notch.json')}}}
    for m in (2, 3, 5, 6, 8, 4, 7):
        d = json.load(open(os.path.join(GEN, f'anchors_m{m}.json')))
        model['modes'][str(m)] = {'kind': 'anchors', 'file': os.path.join(GEN, f'anchors_m{m}.json'),
                                  'post_hz': d.get('post_hz') or None, 'pre': d.get('pre')}
    json.dump(model, open(os.path.join(GEN, 'model.json'), 'w'), indent=1)
    run([PY, 'gen_cpp.py', os.path.join(GEN, 'model.json'), CPP], 'gen_cpp.log')
    run([PY, 'gen_checks.py', os.path.join(GEN, 'model.json'), TESTH], 'gen_checks.log')
    print(f'pipeline done in {time.time() - t0:.0f} s')


if __name__ == '__main__':
    main()
