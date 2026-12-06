"""Compare VST3/CLAP outputs, latency and reread exact configuration across host rates."""
import argparse
import json
from pathlib import Path
import numpy as np
from parity import clap_render, component_state, make_state, metrics, vst_module, vst_render

RATES = (44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000)


def stimulus(rate):
    indices = np.arange(max(32768, int(rate * .16)))
    t = indices / rate
    # Different stereo input, both isolated impulse and off-grid active tone bursts.
    env = (t > .025) & (t < .11)
    signal = np.array([env * (.94*np.sin(2*np.pi*(749 + c*89)*t)
                              + .56*np.sin(2*np.pi*(8129 + c*107)*t + .3*c))
                       for c in range(2)], dtype=np.float32)
    signal[:, 0] = (.75, -.625)
    return signal


def configurations(product):
    if product == 'ADI Still':
        return [('normal', {'amount': .58, 'spectral_oversampling': 0.0}),
                ('4x-high', {'amount': .58, 'spectral_oversampling': 1.0,
                             'time_resolution': 2/3, 'band_1_sensitivity_db': .71})]
    return [('single-1x', {'input_gain_db': .64, 'oversampling': 0.0, 'export_oversampling': 0.0, 'soft_mode': 3/7}),
            ('four-32x', {'input_gain_db': .64, 'oversampling': 1.0, 'export_oversampling': 1.0, '4_band_mode': 1.0,
                          'crossover_mid_hz': .61, 'multi_soft_mode_2': 2/7,
                          'multi_soften_2': .72, 'multi_ingain_2_db': .67})]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('product', choices=('ADI Still', 'ADI-Clip'))
    parser.add_argument('--root', type=Path, required=True)
    parser.add_argument('--clap-runner', type=Path, required=True)
    parser.add_argument('--report', type=Path, required=True)
    args = parser.parse_args()
    vst = vst_module(args.root / (args.product + '.vst3'))
    clap = args.root / (args.product + '.clap')
    rows = []
    for name, settings in configurations(args.product):
        preset = make_state(vst, settings)
        expected_state = component_state(preset)
        for rate in RATES:
            signal = stimulus(rate)
            a, latency_a, state_a = vst_render(vst, preset, rate, 256, signal)
            b, latency_b, state_b = clap_render(args.clap_runner, clap, preset, rate, 256, signal)
            result = metrics(a, b)
            states_match = expected_state == component_state(state_a) == state_b
            if args.product == 'ADI-Clip' and name == 'single-1x' and latency_a != 0:
                raise RuntimeError(f'1x bypassed oversampling stage reported {latency_a} samples')
            ok = (result['changed_samples'] == 0 and states_match and latency_a == latency_b
                  and np.max(np.abs(a)) > .01)
            rows.append(dict(rate=rate, config=name, latency=latency_a, clap_latency=latency_b,
                             latency_ms=1000*latency_a/rate, same_state=states_match,
                             signal_peak=float(np.max(np.abs(a))), metrics=result, passed=bool(ok)))
            args.report.write_text(json.dumps(rows, indent=2) + '\n', encoding='utf-8')
            print(name, rate, latency_a, result['max_abs'], bool(ok), flush=True)
    return int(not all(row['passed'] for row in rows))


if __name__ == '__main__':
    raise SystemExit(main())
