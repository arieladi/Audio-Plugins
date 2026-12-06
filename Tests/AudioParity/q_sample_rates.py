"""Check the shipping EQ through the two host interfaces at each device rate."""
import argparse
import json
from pathlib import Path

import numpy as np

import parity


RATES = (44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000)
TONES = (400, 1840, 8000)


def stimulus(rate):
    time = np.arange(rate * 3 // 5, dtype=np.float64) / rate
    signal = sum(.04 * np.sin(2 * np.pi * frequency * time) for frequency in TONES)
    return np.stack((signal, -.75 * signal)).astype(np.float32)


def levels(audio, rate):
    count = rate // 10
    sample = np.arange(count, dtype=np.float64)
    return np.array([abs(np.dot(audio[0, -count:], np.exp(-2j * np.pi * frequency * sample / rate)))
                     for frequency in TONES])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--runner", type=Path, required=True)
    parser.add_argument("--report", type=Path, required=True)
    args = parser.parse_args()
    vst = parity.vst_module(args.root / "ADI-Q.vst3")
    clap = args.root / "ADI-Q.clap"
    bell = (parity.FIXTURES / "ADI-Q" / "bell.vstpreset").read_bytes()
    plugin = parity.VST3Plugin(str(vst))
    plugin.preset_data = bell
    plugin.parameters["band_1_spectral"].raw_value = 1
    spectral = plugin.preset_data
    del plugin
    results = {"vst3_sha256": parity.module_hash(vst), "clap_sha256": parity.module_hash(clap), "cases": []}
    for index, rate in enumerate(RATES):
        audio = stimulus(rate)
        for name, preset, delay in (("bell", bell, 0), ("spectral", spectral, 2048 << (index // 2))):
            a, latency_a, state_a = parity.vst_render(vst, preset, rate, 512, audio)
            b, latency_b, state_b = parity.clap_render(args.runner, clap, preset, rate, 512, audio)
            reference_state = parity.component_state(preset)
            # The VST wrapper may append controller state to the VST preset.
            states_equal = parity.component_state(state_a) == state_b
            preserved = reference_state == state_b or parity.q_spectral_state_migration(reference_state, state_b)
            gains = 20 * np.log10(levels(a, rate) / levels(audio, rate))
            comparison = parity.metrics(a, b)
            passed = (states_equal and preserved and latency_a == latency_b == delay
                      and comparison["changed_samples"] == 0 and np.isfinite(gains).all()
                      and abs(gains[1] - 7.2) < .05 and max(gains[0], gains[2]) < 1.5)
            row = dict(rate=rate, mode=name, delay=latency_a, clap_delay=latency_b,
                       milliseconds=latency_a * 1000 / rate, state_equal=states_equal, preset_preserved=preserved,
                       gains_db=gains.tolist(), **comparison, passed=bool(passed))
            results["cases"].append(row)
            args.report.write_text(json.dumps(results, indent=2) + "\n")
            print(rate, name, latency_a, gains.round(4), comparison["max_abs"], row["passed"], flush=True)
    return int(any(not row["passed"] for row in results["cases"]))


if __name__ == "__main__":
    raise SystemExit(main())
