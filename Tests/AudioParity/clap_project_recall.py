"""Save an archived CLAP state and effect ID, then reopen that session with a replacement module."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import subprocess

from parity import component_state, stimulus


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("host", "original", "candidate", "preset", "output"):
        parser.add_argument("--" + argument, type=Path, required=True)
    parser.add_argument("--id", required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=False)
    pcm = stimulus().T.astype("<f4").tobytes()

    def render(module, directory, plugin_id, state):
        directory.mkdir()
        (directory / "input.f32").write_bytes(pcm)
        (directory / "state.in").write_bytes(state)
        result = subprocess.run([args.host, module, "48000", "257", directory, "--id", plugin_id],
                                capture_output=True, text=True, check=True, timeout=120)
        return int(result.stdout.strip().splitlines()[-1]), (directory / "state.out").read_bytes(), (directory / "output.f32").read_bytes()

    original_ids = subprocess.check_output([args.host, args.original, "--list-ids"], text=True).splitlines()
    if args.id not in original_ids:
        raise ValueError("Saved CLAP effect ID is absent from the original module")
    latency, saved, expected = render(args.original, args.output / "save", args.id, component_state(args.preset.read_bytes()))
    session = args.output / "song.json"
    session.write_text(json.dumps({"effectId": args.id, "state": base64.b64encode(saved).decode("ascii")}), encoding="utf-8")

    document = json.loads(session.read_text(encoding="utf-8"))
    recalled = render(args.candidate, args.output / "reopen", document["effectId"],
                      base64.b64decode(document["state"], validate=True))
    if recalled != (latency, saved, expected):
        raise RuntimeError("Opening the saved effect ID changed the latency, state, or stereo PCM")
    report = {"effectId": args.id, "preset": args.preset.name, "latency": latency, "frames": len(expected) // 8,
              "pcmSha256": hashlib.sha256(expected).hexdigest(), "stateSha256": hashlib.sha256(saved).hexdigest(),
              "oldModule": hashlib.sha256(args.original.read_bytes()).hexdigest(),
              "newModule": hashlib.sha256(args.candidate.read_bytes()).hexdigest()}
    (args.output / "result.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report))


if __name__ == "__main__":
    main()

