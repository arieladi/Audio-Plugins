"""The whole routing fit pipeline, from an empty output folder:
  ADICLIP_RECORDINGS=<recordings folder> python fit/routing/run_all.py
empties fit/routing/out, runs fit_split.py, fit_midside.py, fit_output.py (each reads
only the recordings) and gen_constants.py, which rewrites
FX/ADI-Clip/Source/RoutingConstants.h. Logs go to fit/routing/out/<script>.log."""
import os, shutil, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, 'out')
shutil.rmtree(OUT, ignore_errors=True)
os.makedirs(OUT)
for s in ('fit_split.py', 'fit_midside.py', 'fit_output.py', 'gen_constants.py'):
    t = time.time()
    with open(os.path.join(OUT, s.replace('.py', '.log')), 'w') as log:
        r = subprocess.run([sys.executable, '-u', os.path.join(HERE, s)], cwd=HERE, stdout=log, stderr=subprocess.STDOUT)
    print(f'{s}: exit {r.returncode}, {time.time() - t:.0f} s', flush=True)
    if r.returncode:
        sys.exit(r.returncode)
