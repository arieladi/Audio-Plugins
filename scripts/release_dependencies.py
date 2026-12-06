"""Provenance and corresponding source for CLAP release artifacts."""
from pathlib import Path
import subprocess
import tempfile
import zipfile


JUCE_REVISION = "654bdbc7a9db0dae90849b44abe91f339e9f0768"
CLAP_REVISIONS = {
    ".": "3837f4a6ed2ab0ba46aba69ae5b7041c7c64ce74",
    "clap-libs/clap": "195b42a004144fab0b3cf95e9c067187d15365b7",
    "clap-libs/clap-helpers": "a380c978f429103e08afc1d17e9efbf3e3c96ee2",
}


def clap_binary(standalone):
    return standalone.parent.parent / "CLAP" / (standalone.stem + ".clap")


def clap_sources(build):
    override = "FETCHCONTENT_SOURCE_DIR_ADI_CLAP:PATH="
    root = build / "_deps" / "adi_clap-src"
    for line in (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if line.startswith(override) and line[len(override):]:
            root = Path(line[len(override):])
            break
    for relative, revision in CLAP_REVISIONS.items():
        directory = root / relative
        def git(*args):
            return subprocess.check_output(["git", "-C", directory, *args], text=True).strip()
        if Path(git("rev-parse", "--show-toplevel")).resolve() != directory.resolve():
            raise RuntimeError(f"Missing CLAP dependency checkout at {directory}")
        if git("rev-parse", "HEAD") != revision or git("status", "--porcelain", "--untracked-files=normal"):
            raise RuntimeError(f"Unexpected CLAP dependency revision or dirty working tree at {directory}")
    return root


def add_clap_notices(archive, root, write_file):
    for relative in CLAP_REVISIONS:
        name = "LICENSE.md" if relative == "." else "LICENSE"
        write_file(archive, root / relative / name, Path("Licenses/CLAP") / relative / name)


def add_clap_source(archive, root):
    with tempfile.TemporaryDirectory(prefix="adi-clap-source-") as scratch:
        target = Path(scratch) / "source.zip"
        for relative, revision in CLAP_REVISIONS.items():
            prefix = (Path("third_party/clap-juce-extensions") / relative).as_posix() + "/"
            subprocess.run(["git", "-C", root / relative, "archive", "--format=zip", "--prefix=" + prefix,
                            "--output", target, revision], check=True)
            with zipfile.ZipFile(target) as source:
                for entry in source.infolist():
                    if not entry.is_dir():
                        archive.writestr(entry, source.read(entry))
