import numpy as np, time, sys
from fitlib import *
from lsherm import *
from lsfit import Recording
from curves import filtered_pairs, fit_hermite
S=settings_index()
import os, json
GEN = os.environ.get('FIT_OUT', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'gen'))


def pre_specs(path=None):
    """Tape and Amp filters in front of the curve, from fit_linear.py."""
    lin = json.load(open(path or os.path.join(GEN, 'linear.json')))
    t = dict(zip(lin['4']['names'], lin['4']['snapped']))
    a = dict(zip(lin['7']['names'], lin['7']['snapped']))
    return {4: {'gain_db': t['gain_db'], 'filters': [{'kind': 'hp1', 'hz': t['pre_hz']},
                {'kind': 'peak', 'hz': t['bell_hz'], 'q': t['bell_q'], 'db': t['bell_db']},
                {'kind': 'highshelf', 'hz': t['shelf_hz'], 'q': t['shelf_q'], 'db': t['shelf_db']}]},
            7: {'gain_db': a['gain_db'], 'filters': [{'kind': 'hp1', 'hz': a['pre_hz']}]}},         {m: lin[str(m)]['snapped'][lin[str(m)]['names'].index('post_hz')] for m in (3, 4, 5, 6, 7, 8)}


# where the pieces of a curve meet (in units of the Threshold); EDGES_NEAR adds
# shorter pieces around the Threshold, where a curve meets its clamp
EDGES = (0.5, 1, 2, 4, 8, 16, 32, 64)
EDGES_NEAR = (0.5, 0.75, 0.875, 1, 1.0625, 1.125, 1.25, 1.5, 2, 4, 8, 16, 32, 64)
# EDGES_NEAR where the louder Input Gain recordings of the same curve are in the
# fit (Threshold 0 dB: they put enough samples above the Threshold to set the
# shorter pieces; at the other Thresholds the shorter
# pieces fitted worse, -62 against -142 dB for Amp at -12 dB)
PRE, POST_HZ = pre_specs() if os.path.exists(os.path.join(GEN, 'linear.json')) else ({}, {})
from shapemodel import pre_filter
def anchor_fit(mode1, soft, thr, sigs=('step100','step1k','sweeps','music_drums','harm1k','memory'), extra=(), nk=24, passes=4, verbose=True, start_fn=None, free_passes=0):
    T=10**(thr/20); pre=PRE[mode1]
    name=f'm{mode1}_soft{soft}'+(f'_thr{thr}' if thr else '')
    names=[name]+[name+e for e in extra]
    recs=[]
    for nm in names:
        if nm not in S: continue
        for sg in sigs:
            if has_recording(48000,nm,sg):
                recs.append(Recording(nm,S[nm],48000,sg,pre=lambda u,fs: pre_filter(pre,u,fs),post_hz=POST_HZ.get(mode1,10)))
    zmax=max(np.abs(r.z).max() for r in recs)
    edges=[0.0]+[e*T for e in (EDGES_NEAR if extra else EDGES) if e*T<zmax*1.05]
    if edges[-1]<zmax: edges.append(zmax*1.05)
    segs=[np.linspace(a,b,nk) for a,b in zip(edges[:-1],edges[1:])]
    B=HermiteBasis({1:segs,-1:segs})
    # start: a soft knee from 1-s to T
    kk=min(1-soft/100,T)
    def f0(sg,a):
        a=np.asarray(a,float)
        return np.where(a<=kk,a, kk+(T-kk)*1.02*np.tanh((a-kk)/max(T-kk,1e-9)/1.02)) if T>kk else np.minimum(a*1.0001,T*1.5)
    # start_fn: a curve to start from (fit_filtered_mode.py: the neighbouring
    # Soften's result where the soft-knee start does not converge)
    c0=B.coefficients_from(start_fn if start_fn is not None else f0)
    t=time.time()
    from lsherm import solve_runs
    c=solve_runs(recs,B,c0,T,passes=passes,verbose=verbose,free_passes=free_passes)
    D,P=report(recs,B,c,T)
    if verbose:
        for r,d,p in zip(recs,D,P): print(f'  {r.name:40s} D {d:7.1f}  P {p:7.1f}')
        print('  time', round(time.time()-t,1), 'K', B.K)
    return B,c,recs,(D,P)
if __name__=='__main__':
    anchor_fit(int(sys.argv[1]),int(sys.argv[2]),int(sys.argv[3]))
def anchor_fit_exact(mode1, soft, thr, sigs=('step100','step1k','sweeps'), extra=(), nk=24, passes=3, verbose=True, c_init=None):
    T=10**(thr/20); pre=PRE[mode1]
    name=f'm{mode1}_soft{soft}'+(f'_thr{thr}' if thr else '')
    recs=[]
    for nm in [name]+[name+e for e in extra]:
        if nm not in S: continue
        for sg in sigs:
            if has_recording(48000,nm,sg):
                recs.append(Recording(nm,S[nm],48000,sg,pre=lambda u,fs: pre_filter(pre,u,fs),post_hz=POST_HZ.get(mode1,10)))
    zmax=max(np.abs(r.z).max() for r in recs)
    edges=[0.0]+[e*T for e in (EDGES_NEAR if extra else EDGES) if e*T<zmax*1.05]
    if edges[-1]<zmax: edges.append(zmax*1.05)
    segs=[np.linspace(a,b,nk) for a,b in zip(edges[:-1],edges[1:])]
    B=HermiteBasis({1:segs,-1:segs})
    kk=min(1-soft/100,T)
    def f0(sg,a):
        a=np.asarray(a,float)
        return np.where(a<=kk,a, kk+(T-kk)*1.02*np.tanh((a-kk)/max(T-kk,1e-9)/1.02)) if T>kk else np.minimum(a*1.0001,T*1.5)
    c0=B.coefficients_from(f0) if c_init is None else c_init
    t=time.time()
    from lsherm import solve_exact
    c=solve_exact(recs,B,c0,T,passes=passes,verbose=verbose)
    D,P=report(recs,B,c,T)
    if verbose:
        for r,d,p in zip(recs,D,P): print(f'  {r.name:40s} D {d:7.1f}  P {p:7.1f}')
        print('  time', round(time.time()-t,1), 'K', B.K)
    return B,c,recs,(D,P)
