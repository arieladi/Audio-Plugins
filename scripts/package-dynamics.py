"""Package validated Windows VST3 and CLAP modules from the dynamics products."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import zipfile

from release_dependencies import JUCE_REVISION, add_clap_notices, clap_sources


ROOT = Path(__file__).resolve().parents[1]
RATES = {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000}


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def member(archive, path, name):
    info = zipfile.ZipInfo(Path(name).as_posix(), (2026, 1, 1, 0, 0, 0))
    info.compress_type = zipfile.ZIP_DEFLATED
    info.external_attr = 0o100644 << 16
    archive.writestr(info, path.read_bytes())


def package(args):
    bundle = args.modules / (args.product + ".vst3")
    vst = bundle / "Contents/x86_64-win" / bundle.name
    clap = args.modules / (args.product + ".clap")
    binaries = {path.name: digest(path) for path in (vst, clap)}
    reports = json.loads(args.validators.read_text(encoding="utf-8-sig"))
    passed = {Path(r["artifact"]).name: r["module_sha256"].lower() for r in reports if r["passed"]}
    if any(passed.get(name) != sha for name, sha in binaries.items()):
        raise ValueError("Validation reports must pass for both exact modules")
    rates = json.loads(args.rates.read_text(encoding="utf-8-sig"))
    if set(rates["rates_hz"]) != RATES or rates["modules"] != binaries:
        raise ValueError("Rate receipt must cover all ten rates and match both binary hashes")
    revision = subprocess.check_output(["git", "-C", args.juce, "rev-parse", "HEAD"], text=True).strip()
    if revision != JUCE_REVISION:
        raise ValueError("JUCE notice tree differs from the suite revision")
    clap_tree = clap_sources(args.build)
    args.zip.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.zip.parent) as temporary:
        target = Path(temporary) / "review.zip"
        with zipfile.ZipFile(target, "w") as archive:
            for path in sorted(bundle.rglob("*")):
                if path.is_file():
                    member(archive, path, path.relative_to(args.modules))
            member(archive, clap, clap.name)
            for name in ("LICENSE", "THIRD_PARTY.md"):
                member(archive, ROOT / name, name)
            add_clap_notices(archive, clap_tree, member)
            tracked = subprocess.check_output(["git", "-C", args.juce, "ls-files", "-z"]).decode().split("\0")
            for name in sorted(filter(None, tracked)):
                base = Path(name).name.lower()
                if any(t in base for t in ("license", "licence", "copyright")) or base.startswith(("notice", "copying")) or name in (
                    "modules/juce_graphics/image_formats/jpglib/README",
                    "modules/juce_opengl/opengl/juce_gl.h",
                    "modules/juce_box2d/box2d/Box2D.h",
                ):
                    member(archive, args.juce / name, Path("Licenses/JUCE") / name)
            member(archive, args.rates, "Validation/sample-rates.json")
        with zipfile.ZipFile(target) as archive:
            if archive.testzip() or len(archive.namelist()) != len(set(archive.namelist())):
                raise ValueError("Invalid archive")
            for path in (vst, clap):
                if hashlib.sha256(archive.read(path.relative_to(args.modules).as_posix())).hexdigest() != binaries[path.name]:
                    raise ValueError(f"Binary mismatch for {path.name}")
        if args.zip.exists() and digest(args.zip) != digest(target):
            raise ValueError("The destination already contains a different build")
        target.replace(args.zip)
    print(digest(args.zip), args.zip)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("product", choices=("ADI-G", "ADI-DS", "ADI-C"))
    for argument in ("modules", "validators", "rates", "build", "juce", "zip"):
        parser.add_argument("--" + argument, type=Path, required=True)
    package(parser.parse_args())
