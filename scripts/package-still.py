import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile
from release_dependencies import JUCE_REVISION, CLAP_REVISIONS, clap_binary, clap_sources, add_clap_notices, add_clap_source


ROOT = Path(__file__).resolve().parent.parent
VERSION = "0.9.1"


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def git(directory, *arguments):
    return subprocess.check_output(["git", "-C", str(directory), *arguments], text=True).strip()


def add_file(archive, source, name):
    require(source.is_file() and not source.is_symlink(), f"Not a regular source file: {source}")
    record = zipfile.ZipInfo(str(name).replace("\\", "/"), (2026, 1, 1, 0, 0, 0))
    record.compress_type = zipfile.ZIP_DEFLATED
    record.external_attr = 0o100644 << 16
    archive.writestr(record, source.read_bytes())


def source_files():
    items = [ROOT / name for name in ("CMakeLists.txt", "CMakePresets.json", "README.md", "LICENSE", "THIRD_PARTY.md", ".gitignore")]
    for folder in (ROOT / "scripts", ROOT / "Tests", ROOT / "cmake"):
        items.extend(path for path in folder.rglob("*") if path.is_file() and "__pycache__" not in path.parts)
    for product in (ROOT / "FX" / "ADI Still", ROOT / "FX" / "ADI-Q", ROOT / "FX" / "ADI-L",
                    ROOT / "FX" / "ADI-Clip"):
        items.append(product / "CMakeLists.txt")
        items.extend(product.glob("*.md"))
        for name in ("Source", "Tests", "ThirdParty"):
            folder = product / name
            if folder.is_dir():
                items.extend(path for path in folder.rglob("*") if path.is_file())
    return sorted(set(items))


def source_inventory():
    inputs = source_files()
    require(all(path.is_file() and not path.is_symlink() for path in inputs), "Source distribution is incomplete")
    return {str(path.relative_to(ROOT)).replace("\\", "/"): digest(path) for path in inputs}


def validate_dependency(juce):
    require(git(juce, "rev-parse", "HEAD") == JUCE_REVISION, "Unexpected dependency revision")
    require(not git(juce, "status", "--porcelain", "--untracked-files=normal"), "Dependency checkout is not pristine")


def build_release(args, juce, build, module, standalone, test_executable, receipt_path):
    cmake = shutil.which(args.cmake)
    require(cmake is not None, "CMake was not found; supply --cmake with its executable path")
    ctest = Path(cmake).with_name("ctest.exe" if Path(cmake).suffix.lower() == ".exe" else "ctest")
    require(ctest.is_file(), f"CTest was not found next to CMake: {ctest}")
    before = source_inventory()
    configure = [cmake, "-S", str(ROOT), "-B", str(build), "-G", "Visual Studio 17 2022", "-A", "x64",
                 "-DADI_JUCE_DIR=" + str(juce), "-DADI_BUILD_STILL=ON",
                 "-DADI_BUILD_Q=OFF", "-DADI_BUILD_L=OFF", "-DADI_BUILD_CLIP=OFF", "-DBUILD_TESTING=ON"]
    compile_command = [cmake, "--build", str(build), "--config", "Release", "--target",
                       "Still_VST3", "Still_CLAP", "Still_Standalone", "StillDspTests", "--parallel", str(args.jobs)]
    test_command = [str(ctest), "--test-dir", str(build), "-C", "Release", "--output-on-failure",
                    "--no-tests=error", "-R", "^StillDspTests$"]
    subprocess.run(configure, check=True)
    clap_sources(build)
    subprocess.run(compile_command, check=True)
    require(module.is_file() and standalone.is_file() and test_executable.is_file(), "Build did not produce all required artifacts")
    subprocess.run(test_command, check=True)
    validate_dependency(juce)
    require(source_inventory() == before, "Sources changed during the release build; freeze edits and rebuild")
    receipt = {
        "schema": 2, "product": "ADI Still", "version": VERSION, "configuration": "Release",
        "clapSHA256": digest(clap_binary(standalone)), "clapSourceRevisions": CLAP_REVISIONS,
        "sourceRoot": str(ROOT), "buildDirectory": str(build),
        "dependencyPath": str(juce), "dependencyRevision": JUCE_REVISION,
        "sourceSHA256": before, "moduleSHA256": digest(module), "standaloneSHA256": digest(standalone),
        "configureCommand": configure, "buildCommand": compile_command,
        "tests": {"passed": True, "command": test_command, "executableSHA256": digest(test_executable)}
    }
    receipt_path.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")


def validate_build_receipt(receipt_path, juce, build, module, standalone, test_executable, inventory):
    require(receipt_path.is_file(), "A verified release build receipt is required; rerun with --build")
    receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
    clap_sources(build)
    require(receipt.get("clapSourceRevisions") == CLAP_REVISIONS and receipt.get("clapSHA256") == digest(clap_binary(standalone)),
            "CLAP source or binary differs from the release receipt")
    require(receipt.get("schema") == 2 and receipt.get("product") == "ADI Still"
            and receipt.get("version") == VERSION and receipt.get("configuration") == "Release",
            "Build receipt describes a different product, version or configuration")
    require(receipt.get("sourceRoot") == str(ROOT) and receipt.get("buildDirectory") == str(build)
            and receipt.get("dependencyPath") == str(juce) and receipt.get("dependencyRevision") == JUCE_REVISION,
            "Build receipt source/dependency paths or revision do not match")
    require(receipt.get("sourceSHA256") == inventory, "Source files differ from the verified build; rerun with --build")
    require(module.is_file() and standalone.is_file() and test_executable.is_file(), "Verified build artifacts are missing")
    require(receipt.get("moduleSHA256") == digest(module) and receipt.get("standaloneSHA256") == digest(standalone),
            "Plugin binaries differ from the verified build; rerun with --build")
    tests = receipt.get("tests", {})
    require(tests.get("passed") is True and tests.get("executableSHA256") == digest(test_executable),
            "Successful matching self-contained checks are required; rerun with --build")


def main():
    parser = argparse.ArgumentParser(description="Prepare local Windows x64 Still release assets; no upload or installation.")
    parser.add_argument("--juce-dir", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--destination", type=Path, default=ROOT / "FX" / "ADI Still" / "Release")
    parser.add_argument("--build", action="store_true", help="Build and check the exact sources before packaging")
    parser.add_argument("--cmake", default="cmake", help="CMake executable used with --build")
    parser.add_argument("--jobs", type=int, choices=range(1, 17), default=2)
    args = parser.parse_args()
    juce = args.juce_dir.resolve()
    validate_dependency(juce)
    build = args.build_dir.resolve()
    artifacts = build / "FX" / "ADI Still" / "Still_artefacts" / "Release"
    bundle = artifacts / "VST3" / "ADI Still.vst3"
    module = bundle / "Contents" / "x86_64-win" / "ADI Still.vst3"
    standalone = artifacts / "Standalone" / "ADI Still.exe"
    test_executable = build / "FX" / "ADI Still" / "Release" / "StillDspTests.exe"
    receipt_path = build / "release-build-receipt.json"
    destination = args.destination.resolve()
    require(destination.is_relative_to(ROOT / "FX" / "ADI Still"), "Release assets must stay inside the product folder")
    require(not destination.exists(), "Release destination already exists; do not overwrite an existing release")
    if args.build:
        build_release(args, juce, build, module, standalone, test_executable, receipt_path)
    inventory = source_inventory()
    validate_build_receipt(receipt_path, juce, build, module, standalone, test_executable, inventory)
    inputs = source_files()
    clap = clap_sources(build)
    destination.mkdir(parents=True)
    binary_archive = destination / f"ADI-Still-{VERSION}-Windows-x64.zip"
    source_archive = destination / f"ADI-Still-{VERSION}-Source.zip"
    notices = []
    for path in juce.rglob("*"):
        if not path.is_file() or ".git" in path.parts:
            continue
        name = path.name.lower()
        if "license" in name or "licence" in name or name.startswith(("copying", "notice")):
            notices.append(path)
    for relative in (
        "modules/juce_graphics/image_formats/jpglib/README",
        "modules/juce_opengl/opengl/juce_gl.h",
        "modules/juce_box2d/box2d/Box2D.h",
    ):
        path = juce / relative
        if path.is_file():
            notices.append(path)
    with zipfile.ZipFile(binary_archive, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for path in sorted(bundle.rglob("*")):
            if path.is_file():
                add_file(archive, path, Path("ADI Still.vst3") / path.relative_to(bundle))
        add_file(archive, standalone, "Standalone/ADI Still.exe")
        add_file(archive, clap_binary(standalone), "CLAP/ADI Still.clap")
        add_clap_notices(archive, clap, add_file)
        for name in ("README.md", "DSP_DESIGN.md"):
            add_file(archive, ROOT / "FX" / "ADI Still" / name, name)
        for name in ("LICENSE", "THIRD_PARTY.md"):
            add_file(archive, ROOT / name, name)
        for path in sorted(set(notices)):
            add_file(archive, path, Path("Licenses/JUCE") / path.relative_to(juce))
        for name in ("pffft", "mufft", "sse_mathfun"):
            folder = ROOT / "FX" / "ADI Still" / "ThirdParty" / name
            for path in sorted(folder.iterdir()):
                if path.is_file() and path.suffix != ".c" and path.suffix != ".h":
                    add_file(archive, path, Path("Licenses") / name / path.name)
    with tempfile.TemporaryDirectory(prefix="adi-source-") as temporary:
        dependency_archive = Path(temporary) / "dependency.zip"
        subprocess.run(["git", "-C", str(juce), "archive", "--format=zip", "--prefix=third_party/JUCE/",
                        "--output", str(dependency_archive), JUCE_REVISION], check=True)
        with zipfile.ZipFile(dependency_archive) as dependency, zipfile.ZipFile(source_archive, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
            for entry in dependency.infolist():
                if not entry.is_dir():
                    archive.writestr(entry, dependency.read(entry))
            for path in inputs:
                add_file(archive, path, path.relative_to(ROOT))
            add_clap_source(archive, clap)
            archive.writestr("SOURCE-MANIFEST.json", json.dumps({"version": VERSION, "dependencyRevision": JUCE_REVISION,
                            "clapSourceRevisions": CLAP_REVISIONS, "sourceSHA256": inventory}, indent=2))
    for path in (binary_archive, source_archive):
        with zipfile.ZipFile(path) as archive:
            require(archive.testzip() is None, f"Archive CRC failure: {path}")
    validate_dependency(juce)
    require(source_inventory() == inventory, "Sources changed while packaging; do not distribute these archives")
    validate_build_receipt(receipt_path, juce, build, module, standalone, test_executable, inventory)
    receipt = {
        "product": "ADI Still", "version": VERSION, "platform": "Windows x64",
        "clapSHA256": digest(clap_binary(standalone)), "clapSourceRevisions": CLAP_REVISIONS,
        "moduleSHA256": digest(module), "standaloneSHA256": digest(standalone),
        "dependencyRevision": JUCE_REVISION, "sourceSHA256": inventory,
        "buildReceiptSHA256": digest(receipt_path), "selfContainedTestsPassed": True,
        "artifacts": {path.name: {"sha256": digest(path), "bytes": path.stat().st_size} for path in (binary_archive, source_archive)},
        "scope": "Local release preparation only. Source and dependency notices are included. No upload, installation or universal audio/host certification."
    }
    manifest = destination / "release-manifest.json"
    manifest.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    hashes = "".join(f"{digest(path)}  {path.name}\n" for path in (binary_archive, source_archive, manifest))
    (destination / "SHA256SUMS.txt").write_text(hashes, encoding="utf-8")
    print(json.dumps(receipt["artifacts"], indent=2))


if __name__ == "__main__":
    main()
