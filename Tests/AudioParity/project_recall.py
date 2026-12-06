"""Save an old host project, substitute each VST3 at its original path, then reopen it."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import xml.etree.ElementTree as ET


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def module_bytes(bundle):
    return next((bundle / "Contents" / "x86_64-win").glob("*.vst3")) if bundle.is_dir() else bundle


def stage(source, path):
    if source.is_dir():
        shutil.copytree(source, path, dirs_exist_ok=True)
    else:
        shutil.copyfile(source, path)
    if digest(module_bytes(source)) != digest(module_bytes(path)):
        raise ValueError("Staged module differs from source")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--host", type=Path, required=True)
    ap.add_argument("--original", type=Path, required=True)
    ap.add_argument("--candidate", type=Path, required=True)
    ap.add_argument("--audio-baseline", type=Path,
                    help="optional previously approved DSP build to recall the same project and supply expected audio")
    ap.add_argument("--output", type=Path, required=True, help="fresh directory for evidence")
    ap.add_argument("--allow-rescan", action="store_true", help="accept recovery by ID after rescanning the plug-in")
    args = ap.parse_args()
    evidence = args.output.resolve()
    evidence.mkdir(parents=True, exist_ok=False)
    install = evidence / "VST3"
    install.mkdir()
    target = install / args.original.name
    project = evidence / "old.filtergraph"

    def invoke(mode, name):
        prefix = evidence / name
        result = subprocess.run([str(args.host.resolve()), mode, str(target), str(project), str(prefix)],
                                capture_output=True, text=True)
        (evidence / (name + ".log")).write_text(result.stdout + result.stderr, encoding="utf-8")
        if result.returncode:
            raise RuntimeError(f"{name} failed: {result.stdout}{result.stderr}")
        return result.stdout.strip()

    stage(args.original, target)
    invoke("save", "old-saved")
    old_open = invoke("open", "old-opened")
    if "direct=1" not in old_open:
        raise ValueError("Original could not directly open its own project")
    pinned_project = digest(project)
    # Move our temporary copy out of the scanner directory to make it impossible
    # for an old binary or manifest to survive a differently packaged replacement.
    target.rename(evidence / ("archived-" + target.name))
    stage(args.candidate, target)
    new_open = invoke("open", "new-opened")
    if args.audio_baseline:
        target.rename(evidence / ("candidate-" + target.name))
        stage(args.audio_baseline, target)
        reference_open = invoke("open", "audio-reference")
        if "direct=1" not in reference_open:
            raise ValueError("Approved DSP baseline could not directly open the original project")
    if digest(project) != pinned_project:
        raise ValueError("Old project was rewritten")

    def parameters(stem):
        xml = ET.parse(evidence / (stem + ".xml")).getroot()
        return int(xml.get("latency")), [(p.get("name"), float(p.get("value"))) for p in xml]

    old_state, new_state = parameters("old-opened"), parameters("new-opened")
    summary = dict(original_open=old_open, replacement_open=new_open,
                   project_sha256=pinned_project, original_sha256=digest(module_bytes(args.original)),
                   candidate_sha256=digest(module_bytes(args.candidate)), parameters=len(old_state[1]),
                   original_latency=old_state[0], candidate_latency=new_state[0],
                   parameters_and_latency_exact=old_state == new_state,
                   original_audio_sha256=digest(evidence / "old-opened.f32"),
                   candidate_audio_sha256=digest(evidence / "new-opened.f32"))
    summary["historical_audio_exact"] = summary["original_audio_sha256"] == summary["candidate_audio_sha256"]
    if args.audio_baseline:
        ref_state = parameters("audio-reference")
        if old_state != ref_state:
            raise ValueError("Approved DSP baseline disagrees with the old project parameter state")
        summary["audio_baseline_module_sha256"] = digest(module_bytes(args.audio_baseline))
        summary["expected_audio_sha256"] = digest(evidence / "audio-reference.f32")
    else:
        summary["expected_audio_sha256"] = summary["original_audio_sha256"]
    summary["audio_exact"] = summary["expected_audio_sha256"] == summary["candidate_audio_sha256"]
    summary["opened_without_rescan"] = "direct=1" in new_open
    (evidence / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary, indent=2))
    return int(not (summary["parameters_and_latency_exact"] and summary["audio_exact"]
                    and (summary["opened_without_rescan"] or args.allow_rescan)))


if __name__ == "__main__":
    raise SystemExit(main())
