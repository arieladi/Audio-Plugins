"""Sample-wise migration gate. See README.md for fixture provenance and invocation."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

import numpy as np
from pedalboard import ExternalPluginReloadType, VST3Plugin

HERE = Path(__file__).resolve().parent
FIXTURES = HERE / "fixtures"
CASES = json.loads((HERE / "cases.json").read_text())
FORMATS = ((44100, 127), (48000, 512))


def stimulus():
    """Generate identical f32 input on every platform, including silence and transients."""
    n = 24576
    out = np.zeros((2, n), dtype=np.float32)
    state = 0x1A24F00D
    for i in range(n):
        state ^= (state << 13) & 0xFFFFFFFF
        state ^= state >> 17
        state ^= (state << 5) & 0xFFFFFFFF
        if i < 1024:
            if i == 0:
                out[:, i] = (0.875, -0.625)
            continue
        if i >= n - 4096:
            continue
        level = 1 if i < 8192 else 5
        for channel, period in enumerate((128, 109)):
            triangle = 2 * abs(2 * (i % period) - period) - period
            noise = ((state >> (8 * channel)) & 255) - 128
            sample = (triangle * 29 + noise * 5) * level
            if i % (763 + 89 * channel) == 0:
                sample = 26000 if channel == 0 else -30000
            out[channel, i] = sample / 16384
    return out


def sha(data):
    return hashlib.sha256(data).hexdigest()


def vst_module(bundle):
    # Pedalboard on Windows opens the inner module; the bundle is used on macOS.
    if sys.platform == "win32" and bundle.is_dir():
        return next((bundle / "Contents" / "x86_64-win").glob("*.vst3"))
    return bundle


def module_hash(module):
    if module.is_file():
        return sha(module.read_bytes())
    binaries = [f for pattern in ("Contents/MacOS/*", "Contents/*-linux/*.so") for f in module.glob(pattern)
                if f.is_file()]
    if len(binaries) != 1:
        raise ValueError(f"Cannot identify executable for {module}")
    return sha(binaries[0].read_bytes())


def component_state(preset):
    """Read the native processor state from the VST3 Comp chunk for CLAP migration."""
    if preset[:4] != b"VST3":
        raise ValueError("Not a VST3 preset")
    offset, = struct.unpack_from("<Q", preset, 40)
    if preset[offset:offset + 4] != b"List":
        raise ValueError("Invalid VST3 preset table")
    count, = struct.unpack_from("<I", preset, offset + 4)
    for i in range(count):
        tag, pos, length = struct.unpack_from("<4sQQ", preset, offset + 8 + 20 * i)
        if tag == b"Comp":
            chunk = preset[pos:pos + length]
            magic = b"JUCEPrivateData"
            if len(chunk) != length or not chunk.endswith(magic):
                raise ValueError("Unrecognized native component state")
            size, = struct.unpack_from("<Q", chunk, len(chunk) - len(magic) - 8)
            tail = size + 16 + len(magic)  # 8 reserved zero bytes and the size
            if not 0 <= tail < len(chunk):
                raise ValueError("Invalid JUCE private trailer")
            return chunk[:-tail]
    raise ValueError("VST3 preset lacks processor state")


def q_spectral_state_migration(previous, current):
    """Verify every original field and the defaults appended by each later schema."""
    old = json.loads(previous)
    new = json.loads(current)
    version = old.get("version")
    target = new.get("version")
    counts = {3: 731, 4: 755}
    if (old.get("format") != "ADI-Q-State" or version not in counts
            or target not in (4, 5) or target <= version or len(old["parameters"]) != counts[version]):
        return False
    additions = {4: "spectral_slope", 5: "spectral_key"}
    defaults = [{"id": f"{additions[schema]}{index}", "value": 0}
                for schema in range(version + 1, target + 1) for index in range(24)]
    return new == {**old, "version": target, "parameters": old["parameters"] + defaults}


def metrics(expected, actual):
    if expected.shape != actual.shape or not np.isfinite(actual).all():
        raise ValueError(f"invalid output shape/values: {actual.shape}")
    d = actual.astype(np.float64) - expected
    changed = actual.view(np.uint32) != expected.view(np.uint32)
    maximum = np.unravel_index(np.argmax(np.abs(d)), d.shape)
    return {"changed_samples": int(changed.sum()),
            "signed_zero_changes": int(np.count_nonzero(changed & (d == 0))),
            "max_abs": float(np.abs(d[maximum])),
            "max_at_channel_frame": [int(i) for i in maximum] if changed.any() else None,
            "rms": float(np.sqrt(np.mean(d * d)))}


def make_state(module, settings):
    plugin = VST3Plugin(str(module))
    if settings:
        params = plugin.parameters
        for name, value in settings.items():
            params[name].raw_value = value
    return plugin.preset_data


def vst_render(module, preset, sample_rate, block_size, x, sequence="fresh", *, plugin_name=None):
    plugin = VST3Plugin(str(module), plugin_name=plugin_name)
    if sequence == "active":
        plugin._reload_type = ExternalPluginReloadType.ClearsAudioOnReset
        plugin.process(np.zeros((2, block_size), np.float32), sample_rate, block_size, reset=True)
        plugin.preset_data = preset
        before = plugin.preset_data
        if plugin.reported_latency_samples:
            raise ValueError("Active-recall fixture expects a zero-latency path")
        out = plugin.process(x.copy(), sample_rate, block_size, reset=False)
        return np.ascontiguousarray(out), plugin.reported_latency_samples, before
    # Pedalboard probes new effects with default-mode audio during construction.
    # Reinstantiate before rendering so an edited preset starts without that history.
    plugin._reload_type = ExternalPluginReloadType.PersistsAudioOnReset
    if sequence == "after-default":
        plugin.process(np.zeros((2, 512), np.float32), 44100, 512, reset=True)
        plugin._reload_type = ExternalPluginReloadType.ClearsAudioOnReset
    if preset is not None:
        plugin.preset_data = preset
    before = plugin.preset_data
    out = plugin.process(x.copy(), sample_rate, block_size, reset=True)
    return np.ascontiguousarray(out), plugin.reported_latency_samples, before


def clap_render(runner, module, preset, sample_rate, block_size, x, sequence="fresh", *, plugin_id=None):
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        if preset is not None:
            (folder / "state.in").write_bytes(component_state(preset))
        x.T.astype("<f4").tofile(folder / "input.f32")
        args = [str(runner), str(module), str(sample_rate), str(block_size), str(folder)]
        if sequence == "after-default":
            args.append("--prime-default")
        elif sequence == "active":
            args.append("--active-preset")
        elif sequence == "running":
            args.append("--running-preset")
        if plugin_id is not None:
            args.extend(("--id", plugin_id))
        result = subprocess.run(args, capture_output=True, text=True, timeout=60)
        if result.returncode:
            raise RuntimeError(f"CLAP host exited {result.returncode}: {result.stderr.strip()}")
        latency = int(result.stdout.strip().splitlines()[-1])
        out = np.fromfile(folder / "output.f32", "<f4").reshape(-1, 2).T.copy()
        return out, latency, (folder / "state.out").read_bytes()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--root", type=Path, required=True, help="directory of plugin bundles")
    p.add_argument("--plugin", action="append", choices=sorted(CASES), help="test a subset")
    p.add_argument("--case", action="append", help="test a named case (repeatable)")
    p.add_argument("--capture", action="store_true", help="generate references only from the archived Windows binaries")
    p.add_argument("--corrected-q", action="store_true", help="use the independently verified bell-correction PCM for edited ADI-Q states")
    p.add_argument("--clap-runner", type=Path, help="test CLAP instead of VST3")
    p.add_argument("--report", type=Path, help="write detailed metrics as JSON")
    p.add_argument("--save-renders", type=Path, help="archive candidate renders by module SHA-256 for the next build")
    p.add_argument("--compare-renders", type=Path, help="compare to a saved candidate directory containing its named renders")
    args = p.parse_args()
    if args.capture and args.clap_runner:
        p.error("baseline capture requires VST3")
    if args.capture and args.compare_renders:
        p.error("capture always uses the original pinned fixture directory")
    if args.corrected_q and (args.capture or args.compare_renders):
        p.error("--corrected-q is a separate comparison with its own PCM references")
    if args.compare_renders and len(args.plugin or []) != 1:
        p.error("--compare-renders requires exactly one --plugin")
    fixture = stimulus()
    rows = []
    for product in args.plugin or CASES:
        target = args.root / (product + (".clap" if args.clap_runner else ".vst3"))
        # The historical product name uses a space. Preserve state and identity across a later rename.
        if not target.exists() and product == "ADI Still":
            target = args.root / ("ADI-Still" + target.suffix)
        if not target.exists():
            raise FileNotFoundError(target)
        module = target if args.clap_runner else vst_module(target)
        binary_hash = module_hash(module)
        if args.compare_renders and args.save_renders and (args.save_renders / binary_hash).resolve() == args.compare_renders.resolve():
            p.error("reference and candidate render directories must be different")
        if args.capture and binary_hash != CASES[product]["archive"]:
            raise ValueError(f"unexpected baseline binary: {module}")
        folder = FIXTURES / product
        if args.capture:
            folder.mkdir(parents=True, exist_ok=True)
        settings = CASES[product]["settings"]
        active_cases = CASES[product].get("recall_while_active", [])
        cases = [(key, key, "fresh") for key in settings]
        cases.extend((key, source, "after-default") for key, source in CASES[product].get("primed", {}).items())
        cases.extend((key + "-active", key, "active") for key in active_cases)
        if args.corrected_q and args.clap_runner and product == "ADI-Q":
            cases.extend((key + "-running", key, "running") for key in active_cases)
        for case, state_name, sequence in cases:
            if args.case and case not in args.case:
                continue
            source = folder / (state_name + ".vstpreset")
            if args.capture and sequence == "fresh":
                source.write_bytes(make_state(module, settings[state_name]))
            preset = source.read_bytes()
            for rate, block in FORMATS:
                name = f"{case}-{rate}-{block}"
                archive = folder / (name + ".npz")
                # A CLAP instance receives one prepare on a fresh recall. The VST3
                # host's full reset re-prepares the EQ, changing its startup ramp.
                # Compare to the archived VST3 with one uninterrupted activation.
                if args.clap_runner and case in active_cases:
                    archive = folder / f"{case}-active-{rate}-{block}.npz"
                if args.corrected_q and product == "ADI-Q" and case != "default":
                    archive = folder / "corrected-bell" / archive.name
                    if sequence == "running":
                        archive = archive.parent / f"{state_name}-active-{rate}-{block}.npz"
                    elif args.clap_runner:
                        # These two CLAP state loads both precede the first audio callback.
                        # The host's frame-zero VST3 render with one prepare is their reference.
                        ref_case = CASES[product]["first_callback_references"][state_name]
                        archive = archive.parent / f"{ref_case}-{rate}-{block}.npz"
                if args.compare_renders:
                    archive = args.compare_renders / f"{name}.npz"
                def run(state):
                    if args.clap_runner:
                        return clap_render(args.clap_runner, module, state, rate, block, fixture, sequence)
                    return vst_render(module, state, rate, block, fixture, sequence)
                out, latency, state = run(None if case == "default" else preset)
                if args.save_renders:
                    destination = args.save_renders / binary_hash
                    destination.mkdir(parents=True, exist_ok=True)
                    np.savez_compressed(destination / f"{name}.npz", audio=out, latency=latency)
                if args.capture:
                    if not np.isfinite(out).all() or not np.any(out):
                        raise ValueError(f"invalid reference for {product}/{name}")
                    np.savez_compressed(archive, audio=out, latency=latency)
                with np.load(archive, allow_pickle=False) as ref:
                    delta = metrics(ref["audio"], out)
                    reference_latency = int(ref["latency"])
                if args.clap_runner and case in active_cases:
                    reprepare_dir = folder / "corrected-bell" if args.corrected_q else folder
                    with np.load(reprepare_dir / (name + ".npz"), allow_pickle=False) as reprepared:
                        delta["relative_to_vst3_reprepare"] = metrics(reprepared["audio"], out)
                # Load the actual file into another instance. Check the default as well as edited presets.
                if args.clap_runner:
                    # The CLAP runner reloads the saved CLAP bytes into a second, fresh instance itself.
                    expected_state = component_state(preset)
                else:
                    recalled, recalled_latency, saved_again = run(state)
                    if metrics(out, recalled)["changed_samples"] or recalled_latency != latency:
                        raise ValueError(f"unstable render after state recall for {product}/{name}")
                    expected_state = preset
                    if state != saved_again:
                        raise ValueError(f"unstable serialized state for {product}/{name}")
                state_exact = state == expected_state
                state_migrated = False
                if product == "ADI-Q" and not state_exact:
                    native_state = state if args.clap_runner else component_state(state)
                    state_migrated = q_spectral_state_migration(component_state(preset), native_state)
                delta.update(plugin=product, module_sha256=binary_hash, case=case,
                             reference=str(archive.relative_to(folder).as_posix()) if archive.is_relative_to(folder) else archive.name,
                             rate=rate, block=block, latency=latency,
                             expected_latency=reference_latency, state_exact=state_exact, state_migrated=state_migrated)
                rows.append(delta)
                print(json.dumps(delta), flush=True)
    if not rows:
        p.error("no matching cases")
    if args.report:
        args.report.write_text(json.dumps(rows, indent=2) + "\n", encoding="utf-8")
    return int(any(row["changed_samples"] or row["latency"] != row["expected_latency"] or
                   not (row["state_exact"] or row["state_migrated"]) for row in rows))


if __name__ == "__main__":
    sys.exit(main())
