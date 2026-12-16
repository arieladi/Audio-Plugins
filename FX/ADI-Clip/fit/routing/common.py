"""Shared helpers for the routing fits. Reads only the recordings, whose folder
is given in the environment variable ADICLIP_RECORDINGS."""
import json, os, csv
import numpy as np
import soundfile as sf

PACK = os.environ.get('ADICLIP_RECORDINGS')
if not PACK:
    raise SystemExit('ADICLIP_RECORDINGS is not set (the folder of recordings)')
PACK = PACK.replace(os.sep, '/')
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, 'out')


def rec(setting, signal, rate=48000):
    x, fs = sf.read(f'{PACK}/recordings/{rate}/{setting}/{signal}.wav', dtype='float64', always_2d=True)
    assert fs == rate
    return x


def sig(signal, rate=48000):
    x, fs = sf.read(f'{PACK}/signals/{rate}/{signal}.wav', dtype='float64', always_2d=True)
    assert fs == rate
    return x


def segments(signal, rate=48000):
    for name in ('segments.json', 'segments_r2.json'):
        d = json.load(open(f'{PACK}/signals/{name}'))
        if str(rate) in d and signal in d[str(rate)]:
            return d[str(rate)][signal]['segments']
    raise KeyError(signal)


def settings_rows():
    with open(f'{PACK}/tables/settings.csv', newline='') as f:
        return list(csv.DictReader(f))


def ensure_out():
    os.makedirs(OUT, exist_ok=True)
    return OUT
