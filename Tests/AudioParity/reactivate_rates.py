"""Change project rate with the same loaded plug-in and compare an independent instance."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

import numpy as np
from pedalboard import ExternalPluginReloadType, VST3Plugin
from parity import component_state, module_hash, vst_module
from rate_formats import stimulus


def check_product(vst, clap, name, effect_id, runner, initial_preset=None):
    retained = VST3Plugin(str(vst), plugin_name=name)
    retained._reload_type = ExternalPluginReloadType.ClearsAudioOnReset
    if initial_preset is not None:
        retained.preset_data = initial_preset
    preset = retained.preset_data
    settings = component_state(preset)
    sequence = (44100, 768000, 48000, 705600, 88200, 384000, 96000, 352800, 176400, 192000, 44100)
    results = []
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "state.in").write_bytes(settings)
        for rate in set(sequence):
            stimulus(rate).T.astype("<f4").tofile(folder / f"{rate}.f32")
        command = [str(runner), str(clap), "--cycle-rates", tmp, "--id", effect_id]
        output = subprocess.check_output(command, text=True).splitlines()
        if len(output) != len(sequence):
            raise ValueError(f"Missing CLAP transitions for {name}")
        for rate, line in zip(sequence, output):
            observed_rate, clap_latency, clap_peak, clap_error = line.split()
            if int(observed_rate) != rate:
                raise ValueError(f"Unexpected CLAP sequence at {rate}")
            signal = stimulus(rate)
            fresh = VST3Plugin(str(vst), plugin_name=name)
            fresh._reload_type = ExternalPluginReloadType.ClearsAudioOnReset
            fresh.preset_data = preset
            # Pedalboard trims latency for a complete offline render. Both objects take
            # the same reset path; ClearsAudioOnReset retains the processor object.
            actual = retained.process(signal.copy(), rate, 257, reset=True)
            expected = fresh.process(signal.copy(), rate, 257, reset=True)
            if (actual.shape != signal.shape or expected.shape != signal.shape
                    or not np.isfinite(actual).all() or not np.isfinite(expected).all()):
                raise ValueError(f"Invalid VST3 audio for {name} at {rate}")
            latency = retained.reported_latency_samples
            if latency != fresh.reported_latency_samples or latency != int(clap_latency):
                raise ValueError(f"Latency mismatch for {name} at {rate}")
            if component_state(retained.preset_data) != settings:
                raise ValueError(f"Changed VST3 state for {name} at {rate}")
            results.append(dict(rate=rate, latency=latency, clapPeak=float(clap_peak),
                                vstPeak=float(np.max(np.abs(actual))), clapVsFresh=float(clap_error),
                                vstVsInput=float(np.max(np.abs(actual.astype(np.float64)-signal))),
                                vstVsFresh=float(np.max(np.abs(actual.astype(np.float64)-expected)))))
            del fresh
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vst3", required=True, type=Path)
    parser.add_argument("--clap", required=True, type=Path)
    parser.add_argument("--clap-runner", required=True, type=Path)
    parser.add_argument("--vst-name", required=True)
    parser.add_argument("--clap-id", required=True)
    parser.add_argument("--report", required=True, type=Path)
    parser.add_argument("--preset", type=Path, help="Start both instances from this saved VST3 preset")
    args = parser.parse_args()
    vst = vst_module(args.vst3)
    preset = args.preset.read_bytes() if args.preset else None
    results = check_product(vst, args.clap, args.vst_name, args.clap_id, args.clap_runner, preset)
    report = dict(product=args.vst_name, vst3=module_hash(vst), clap=module_hash(args.clap), results=results)
    if preset is not None:
        report["presetSha256"] = hashlib.sha256(preset).hexdigest()
    args.report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    failed = [r["rate"] for r in results if min(r["vstPeak"], r["clapPeak"]) <= 0
              or r["clapVsFresh"] != 0 or r["vstVsFresh"] != 0]
    if failed:
        raise ValueError(f"{args.vst_name} rate changes differ from fresh rendering at {failed}")


if __name__ == "__main__":
    main()
