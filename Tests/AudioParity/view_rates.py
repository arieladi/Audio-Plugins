"""Render both analyser classes separately at every supported project rate."""
import argparse
import json
import re
import subprocess
from pathlib import Path

from pedalboard import VST3Plugin

from parity import clap_render, component_state, module_hash, vst_module, vst_render
from rate_formats import RATES, stimulus


def changed_preset(preset, name):
    # Equal-length substitutions preserve the chunk table of the host's saved preset.
    if name == "ADI-View Send":
        if preset.count(b'enabled="1"') != 1:
            raise ValueError("Unexpected default Send state")
        return preset.replace(b'enabled="1"', b'enabled="0"')
    # New receivers can have the user's startup screens, including just one tab.
    header = re.search(rb'<View\s[^>]*>', preset)
    if header is None:
        raise ValueError("Missing View state")
    saved = header.group()
    strip = re.search(rb'\bstrip="([01])"', saved)
    active = re.search(rb'\bactive="(\d+)"', saved)
    if strip is None or active is None:
        raise ValueError("Missing View screen settings")
    other = saved.replace(strip.group(), b'strip="0"' if strip[1] == b'1' else b'strip="1"')
    screens = len(re.findall(rb'<Screen\s', preset))
    alternatives = [str(i).encode() for i in range(screens) if i != int(active[1]) and len(str(i)) == len(active[1])]
    if alternatives:
        other = other.replace(active.group(), b'active="' + alternatives[-1] + b'"')
    result = preset[:header.start()] + other + preset[header.end():]
    return result.replace(b'name="Main"', b'name="Work"', 1) if b'name="Main"' in result else result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, type=Path, help="Folder containing the two-format release")
    parser.add_argument("--clap-runner", required=True, type=Path)
    parser.add_argument("--report", required=True, type=Path)
    args = parser.parse_args()
    vst = vst_module(args.root / "ADI-View.vst3")
    clap = args.root / "ADI-View.clap"
    classes = {"ADI-View": "audio.adi.view", "ADI-View Send": "audio.adi.view-send"}
    found = subprocess.check_output([str(args.clap_runner), str(clap), "--list-ids"], text=True).splitlines()
    if sorted(found) != sorted(classes.values()):
        raise RuntimeError(f"Unexpected CLAP classes {found!r}")
    names = VST3Plugin.get_plugin_names_for_file(str(vst))
    if sorted(names) != sorted(classes):
        raise RuntimeError(f"Unexpected VST3 effects {names!r}")

    rows = []
    report = {"modules": {"vst3": module_hash(vst), "clap": module_hash(clap)}, "cases": rows}
    for name, plugin_id in classes.items():
        instance = VST3Plugin(str(vst), plugin_name=name)
        preset = instance.preset_data
        del instance  # release its saved identity before testing another instance
        other_preset = changed_preset(preset, name)
        for rate in RATES:
            signal = stimulus(rate)
            for block in (64, 257, 2048):
                saved = other_preset if block == 257 else preset
                expected_state = component_state(saved)
                a, va, sa = vst_render(vst, saved, rate, block, signal, plugin_name=name)
                b, vb, sb = clap_render(args.clap_runner, clap, saved, rate, block, signal, plugin_id=plugin_id)
                pcm_equal = (a.tobytes() == signal.tobytes() == b.tobytes())
                state_equal = component_state(sa) == expected_state == sb
                rows.append(dict(effect=name, rate=rate, frames_per_block=block, vst3_latency=va,
                                 clap_latency=vb, changed_settings=(block == 257), exact_audio=pcm_equal, exact_state=state_equal))
                args.report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
                if va != 0 or vb != 0 or not pcm_equal or not state_equal:
                    raise RuntimeError(str(rows[-1]))
    print(f"Passed {len(rows)} zero-latency audio and state cases in both formats")


if __name__ == "__main__":
    main()
