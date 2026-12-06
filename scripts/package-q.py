import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ElementTree
import zipfile
from release_dependencies import JUCE_REVISION, CLAP_REVISIONS, clap_binary, clap_sources, add_clap_notices, add_clap_source


ROOT = Path(__file__).resolve().parent.parent
PRODUCT = ROOT / "FX" / "ADI-Q"
VERSION = "0.3.20"
SCOPE = "Development build. Read FEATURE_STATUS.md for implemented features and limitations. No complete feature, sound, host or real-time performance equivalence is claimed. Local preparation only; no upload or installation."
PRODUCTS = (ROOT / "FX" / "ADI Still", PRODUCT, ROOT / "FX" / "ADI-L", ROOT / "FX" / "ADI-Clip")
PATCH_FILES = ("StageJuceForQ.cmake", "PatchJuceTiming.cmake", "DeferredHostGestures.h",
               "PatchJuceInputPriority.cmake", "PendingMouseMovePump.h", "InputDrainObservation.h", "PatchJuceComponentTiming.cmake",
               "PatchJuceFramePacing.cmake", "FramePresentationGate.h",
               "PatchJuceCaptureRecovery.cmake", "MouseCaptureRecovery.h")


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def regular_file(path):
    require(path.is_file() and not path.is_symlink(), f"Not a regular file: {path}")
    require(not (getattr(path.stat(), "st_file_attributes", 0) & 0x400), f"Reparse-point file is not accepted: {path}")


def digest(path):
    regular_file(path)
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def git(directory, *arguments):
    return subprocess.check_output(["git", "-C", str(directory), *arguments], text=True).strip()


def files_under(folder):
    if not folder.exists():
        return []
    require(folder.is_dir() and not folder.is_symlink(), f"Not a regular directory: {folder}")
    items = []
    for path in folder.rglob("*"):
        if "__pycache__" in path.relative_to(folder).parts:
            continue
        require(not path.is_symlink() and not (getattr(path.stat(), "st_file_attributes", 0) & 0x400), f"Linked input is not accepted: {path}")
        if path.is_file():
            items.append(path)
    return sorted(items)


def source_files():
    items = [ROOT / name for name in ("CMakeLists.txt", "CMakePresets.json", "README.md", "LICENSE", "THIRD_PARTY.md", ".gitignore")]
    for name in ("scripts", "Tests", "cmake"):
        items.extend(files_under(ROOT / name))
    for product in PRODUCTS:
        items.extend((product / "CMakeLists.txt", product / "README.md"))
        items.extend(product.glob("*.md"))
        for name in ("Source", "Tests", "ThirdParty"):
            items.extend(files_under(product / name))
    items.append(PRODUCT / "FEATURE_STATUS.md")
    for path in items:
        regular_file(path)
    return sorted(set(items))


def source_inventory():
    inventory = {path.relative_to(ROOT).as_posix(): digest(path) for path in source_files()}
    for required in tuple("cmake/" + name for name in PATCH_FILES) + (
            "FX/ADI-Q/Source/UiTiming.h", "FX/ADI-Q/Source/UiTiming.cpp", "FX/ADI-Q/Tests/GestureRestoreTests.cpp",
            "FX/ADI-Q/Tests/InputPriorityTests.cpp", "FX/ADI-Q/Tests/FramePresentationTests.cpp"):
        require(required in inventory, f"Required build provenance source is missing: {required}")
    return inventory


def bundle_inventory(bundle):
    files = files_under(bundle)
    require(files, "VST3 bundle is missing or empty")
    return {path.relative_to(bundle).as_posix(): digest(path) for path in files}


def validate_dependency(juce):
    require(git(juce, "rev-parse", "HEAD") == JUCE_REVISION, "Unexpected JUCE revision")
    require(not git(juce, "status", "--porcelain", "--untracked-files=normal"), "JUCE checkout is not pristine")


def staging_provenance(juce, build):
    cache_path = build / "CMakeCache.txt"
    regular_file(cache_path)
    cache = {}
    for line in cache_path.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith(("#", "//")) or "=" not in line or ":" not in line.split("=", 1)[0]:
            continue
        identifier, value = line.split("=", 1)
        cache[identifier.split(":", 1)[0]] = value
    expected = {"ADI_BUILD_Q": "ON", "ADI_BUILD_STILL": "OFF",
                "BUILD_TESTING": "ON", "ADI_Q_UI_TIMING": "OFF", "CMAKE_GENERATOR": "Visual Studio 17 2022",
                "CMAKE_GENERATOR_PLATFORM": "x64"}
    for identifier, value in expected.items():
        require(cache.get(identifier) == value, f"Normal release configuration requires {identifier}={value}; rerun with --build")
    require(Path(cache.get("ADI_JUCE_DIR", "")).resolve() == juce
            and Path(cache.get("CMAKE_HOME_DIRECTORY", "")).resolve() == ROOT,
            "Build cache source or pristine dependency path does not match")
    stage = build / "_deps" / "adi-q-patches"
    require(stage.is_dir() and stage.resolve() != juce, "A separate staged JUCE dependency is required; rerun with --build")
    wrapper = stage / "modules/juce_audio_plugin_client/juce_audio_plugin_client_VST3.cpp"
    generated_wrapper = build / "_deps" / "adi-vst3-patched.cpp"
    require(digest(wrapper) == digest(generated_wrapper), "Staged VST3 wrapper differs from its configured patch output")
    wrapper_text = wrapper.read_text(encoding="utf-8")
    require("adi::DeferredHostGestures<Vst::ParamID>" in wrapper_text and "deferredGestures.finishAll" in wrapper_text
            and "inSetState" not in wrapper_text, "Staged VST3 gesture fix is missing or stale")
    helper = stage / "modules/juce_audio_plugin_client/adi_DeferredHostGestures.h"
    require(digest(helper) == digest(ROOT / "cmake/DeferredHostGestures.h"), "Staged wrapper helper is stale")
    native = stage / "modules/juce_gui_basics/native"
    for staged_name, generated_name in (
            ("juce_Windowing_windows.cpp", "adi-native-capture-recovery/windowing.cpp"),
            ("juce_VBlank_windows.cpp", "adi-native-input-priority/vblank.cpp"),
            ("juce_Direct2DHwndContext_windows.cpp", "adi-native-frame-pacing/present.cpp")):
        require(digest(native / staged_name) == digest(build / "_deps" / generated_name),
                f"Staged native source differs from its configured behavioral patch: {staged_name}")
    for staged_name, helper_name in (("adi_PendingMouseMovePump.h", "PendingMouseMovePump.h"),
                                     ("adi_InputDrainObservation.h", "InputDrainObservation.h"),
                                     ("adi_FramePresentationGate.h", "FramePresentationGate.h"),
                                     ("adi_MouseCaptureRecovery.h", "MouseCaptureRecovery.h")):
        require(digest(native / staged_name) == digest(ROOT / "cmake" / helper_name),
                f"Staged native helper is stale: {staged_name}")
    windowing_text = (native / "juce_Windowing_windows.cpp").read_text(encoding="utf-8")
    require(all(token in windowing_text for token in (
        "dispatchPendingMouseMovesBeforePaint", "adi::waitForPendingMouseMove", "CreateWaitableTimerExW",
        "CREATE_WAITABLE_TIMER_HIGH_RESOLUTION", "MsgWaitForMultipleObjectsEx", "QS_INPUT | QS_SENDMESSAGE")),
        "Normal build is missing the captured-drag input wait")
    frame_text = (native / "juce_Direct2DHwndContext_windows.cpp").read_text(encoding="utf-8")
    require("adi::recoverAbandonedMouseDown" in windowing_text,
            "Normal build is missing abandoned captured-drag recovery")
    require("adi_FramePresentationGate.h" in frame_text and "GetFrameLatencyWaitableObject" in frame_text,
            "Normal build is missing the Direct2D frame-presentation gate")
    component = "modules/juce_gui_basics/components/juce_Component.cpp"
    require((stage / component).read_text(encoding="utf-8") == (juce / component).read_text(encoding="utf-8"),
            "Normal release contains timing-instrumented component sources")
    selected = build / "_deps" / "adi-juce-9.0.6-src"
    for path in files_under(stage):
        relative = path.relative_to(stage)
        actual = selected / relative
        if path.suffix == ".cpp":
            require(digest(actual.with_name("adiq_" + path.name)) == digest(path)
                    and digest(actual.with_name("stock_" + path.name)) == digest(juce / relative),
                    f"JUCE source branches differ from their verified inputs: {relative}")
            selector = actual.read_text(encoding="utf-8").splitlines()
            require(selector == ["#if defined(ADI_Q_PATCHED_JUCE) && ADI_Q_PATCHED_JUCE",
                                 f'#include "adiq_{path.name}"', "#else", f'#include "stock_{path.name}"', "#endif"],
                    f"Unexpected JUCE source selector: {relative}")
        else:
            require(digest(actual) == digest(path), f"Compiled JUCE header differs: {relative}")
    return {
        "path": str(stage), "variant": "normal", "uiTiming": False, "pristineRevision": JUCE_REVISION,
        "inputWait": True, "framePresentationGate": True, "abandonedMouseDownRecovery": True,
        "patchSHA256": {name: digest(ROOT / "cmake" / name) for name in PATCH_FILES},
        "stagedSHA256": {path.relative_to(stage).as_posix(): digest(path) for path in files_under(stage)},
    }


def commands(cmake, juce, build, jobs):
    ctest = Path(cmake).with_name("ctest.exe" if Path(cmake).suffix.lower() == ".exe" else "ctest")
    configure = [str(cmake), "-S", str(ROOT), "-B", str(build), "-G", "Visual Studio 17 2022", "-A", "x64",
                 "-DADI_JUCE_DIR=" + str(juce), "-DADI_BUILD_Q=ON", "-DADI_BUILD_STILL=OFF",
                 "-DADI_BUILD_L=OFF", "-DADI_BUILD_CLIP=OFF", "-DADI_Q_UI_TIMING=OFF", "-DBUILD_TESTING=ON"]
    compile_command = [str(cmake), "--build", str(build), "--config", "Release", "--target",
                       "ADIQ_VST3", "ADIQ_CLAP", "ADIQ_Standalone", "ADIQTests", "--parallel", str(jobs)]
    test_command = [str(ctest), "--test-dir", str(build), "-C", "Release", "--output-on-failure",
                    "--no-tests=error", "-R", "^ADIQTests$", "--output-junit", str(build / "adi-q-ctest.xml")]
    return configure, compile_command, test_command


def validate_test_report(path):
    regular_file(path)
    report = ElementTree.parse(path).getroot()
    tests = list(report.iter("testcase"))
    require(len(tests) == 1 and tests[0].get("name") == "ADIQTests", "CTest report does not contain exactly ADIQTests")
    require(not any(list(report.iter(tag)) for tag in ("failure", "error", "skipped")), "CTest reports failures or skipped checks")
    require(tests[0].get("status", "run") == "run", "ADIQTests was not executed")


def build_release(args, juce, build, bundle, module, standalone, test_executable, receipt_path):
    located = shutil.which(args.cmake)
    require(located is not None, "CMake was not found; supply --cmake with its executable path")
    cmake = Path(located).resolve()
    configure, compile_command, test_command = commands(cmake, juce, build, args.jobs)
    require(Path(test_command[0]).is_file(), "CTest was not found next to CMake")
    before = source_inventory()
    subprocess.run(configure, check=True)
    clap_sources(build)
    staging = staging_provenance(juce, build)
    subprocess.run(compile_command, check=True)
    for path in (module, clap_binary(standalone), standalone, test_executable):
        regular_file(path)
    subprocess.run(test_command, check=True)
    test_report = build / "adi-q-ctest.xml"
    validate_test_report(test_report)
    validate_dependency(juce)
    require(source_inventory() == before, "Sources changed during the build; freeze edits and rebuild")
    require(staging_provenance(juce, build) == staging, "Staged JUCE sources changed during the build")
    receipt = {
        "schema": 3, "product": "ADI-Q", "version": VERSION, "configuration": "Release", "developmentBuild": True,
        "clapSHA256": digest(clap_binary(standalone)), "clapSourceRevisions": CLAP_REVISIONS,
        "variant": "normal", "uiTiming": False, "dependencyStaging": staging,
        "sourceRoot": str(ROOT), "buildDirectory": str(build), "cmakePath": str(cmake), "jobs": args.jobs,
        "dependencyPath": str(juce), "dependencyRevision": JUCE_REVISION,
        "sourceSHA256": before, "bundleSHA256": bundle_inventory(bundle),
        "moduleSHA256": digest(module), "standaloneSHA256": digest(standalone),
        "configureCommand": configure, "buildCommand": compile_command,
        "tests": {"passed": True, "command": test_command, "executableSHA256": digest(test_executable), "reportSHA256": digest(test_report)}
    }
    temporary = receipt_path.with_suffix(".json.tmp")
    temporary.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    temporary.replace(receipt_path)


def validate_build_receipt(receipt_path, juce, build, bundle, module, standalone, test_executable, inventory):
    require(receipt_path.is_file(), "A matching successful build/test receipt is required; rerun with --build")
    receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
    clap_sources(build)
    require(receipt.get("clapSourceRevisions") == CLAP_REVISIONS and receipt.get("clapSHA256") == digest(clap_binary(standalone)),
            "CLAP source or binary differs from the release receipt")
    require(receipt.get("schema") == 3 and receipt.get("product") == "ADI-Q" and receipt.get("version") == VERSION
            and receipt.get("configuration") == "Release" and receipt.get("developmentBuild") is True,
            "Build receipt describes another product, version or configuration")
    require(receipt.get("variant") == "normal" and receipt.get("uiTiming") is False,
            "Diagnostic/timing builds cannot be packaged as normal releases")
    require(receipt.get("dependencyStaging") == staging_provenance(juce, build),
            "Staged dependency differs from the verified normal build; rerun with --build")
    require(receipt.get("sourceRoot") == str(ROOT) and receipt.get("buildDirectory") == str(build)
            and receipt.get("dependencyPath") == str(juce) and receipt.get("dependencyRevision") == JUCE_REVISION,
            "Build receipt source/dependency paths or revision do not match")
    require(receipt.get("sourceSHA256") == inventory, "Sources differ from the verified build; rerun with --build")
    require(receipt.get("bundleSHA256") == bundle_inventory(bundle) and receipt.get("moduleSHA256") == digest(module)
            and receipt.get("standaloneSHA256") == digest(standalone), "Binaries differ from the verified build; rerun with --build")
    jobs = receipt.get("jobs")
    require(type(jobs) is int and 1 <= jobs <= 16 and isinstance(receipt.get("cmakePath"), str), "Invalid build tool receipt")
    configure, compile_command, test_command = commands(receipt["cmakePath"], juce, build, jobs)
    require(receipt.get("configureCommand") == configure and receipt.get("buildCommand") == compile_command,
            "Receipt does not contain the required build configuration and targets")
    tests = receipt.get("tests", {})
    test_report = build / "adi-q-ctest.xml"
    require(tests.get("passed") is True and tests.get("command") == test_command
            and tests.get("executableSHA256") == digest(test_executable) and tests.get("reportSHA256") == digest(test_report),
            "Matching successful self-contained checks are required; rerun with --build")
    validate_test_report(test_report)
    return receipt


def add_file(archive, source, name):
    regular_file(source)
    record = zipfile.ZipInfo(str(name).replace("\\", "/"), (2026, 1, 1, 0, 0, 0))
    record.compress_type = zipfile.ZIP_DEFLATED
    record.external_attr = 0o100644 << 16
    archive.writestr(record, source.read_bytes())


def notice_files(folder):
    return [path for path in files_under(folder) if ".git" not in path.relative_to(folder).parts
            and (any(word in path.name.lower() for word in ("license", "licence", "copyright"))
                 or path.name.lower().startswith(("copying", "notice", "upstream", "adi-origin")))]


def leading_notice(path):
    if path.suffix.lower() not in (".c", ".cc", ".cpp", ".cxx", ".h", ".hpp", ".hxx", ".inl"):
        return ""
    lines = path.read_text(encoding="utf-8-sig", errors="replace").splitlines()
    retained = []
    in_block = False
    for line in lines:
        stripped = line.strip()
        if in_block:
            retained.append(line)
            in_block = "*/" not in line
        elif not stripped or stripped.startswith("//"):
            retained.append(line)
        elif stripped.startswith("/*"):
            retained.append(line)
            in_block = "*/" not in line
        else:
            break
    text = "\n".join(retained).strip()
    return text if any(word in text.lower() for word in ("copyright", "license", "licence", "spdx")) else ""


def package_assets(stage, juce, build, bundle, module, standalone, test_executable, receipt_path, inventory):
    clap = clap_sources(build)
    binary_archive = stage / f"ADI-Q-{VERSION}-Windows-x64.zip"
    source_archive = stage / f"ADI-Q-{VERSION}-Source.zip"
    verification = {
        "product": "ADI-Q", "version": VERSION, "developmentBuild": True,
        "variant": "normal", "uiTiming": False, "dependencyStaging": staging_provenance(juce, build),
        "dependencyRevision": JUCE_REVISION, "sourceSHA256": inventory,
        "clapSourceRevisions": CLAP_REVISIONS, "clapSHA256": digest(clap_binary(standalone)),
        "moduleSHA256": digest(module), "standaloneSHA256": digest(standalone), "bundleSHA256": bundle_inventory(bundle),
        "testExecutableSHA256": digest(test_executable), "testReportSHA256": digest(build / "adi-q-ctest.xml"),
        "buildReceiptSHA256": digest(receipt_path), "selfContainedTestsPassed": True, "scope": SCOPE,
    }
    notices = notice_files(juce)
    for relative in ("modules/juce_graphics/image_formats/jpglib/README", "modules/juce_opengl/opengl/juce_gl.h", "modules/juce_box2d/box2d/Box2D.h"):
        if (juce / relative).is_file():
            notices.append(juce / relative)
    third_party_files = []
    third_party_notices = []
    for product in PRODUCTS:
        third_party_files.extend(files_under(product / "ThirdParty"))
        third_party_notices.extend(notice_files(product / "ThirdParty"))
    for relative in ("ZLEqualizer/LICENSE.md", "ZLEqualizer/UPSTREAM.txt", "ZLEqualizer/zldsp_fft/LICENSE.md", "highway/LICENSE", "highway/ADI-ORIGIN.txt"):
        require(PRODUCT / "ThirdParty" / relative in third_party_notices, f"Required dependency notice is missing: {relative}")
    header_notices = []
    for path in third_party_files:
        notice = leading_notice(path)
        if notice:
            header_notices.append(path.relative_to(ROOT).as_posix() + "\n" + notice)
    with zipfile.ZipFile(binary_archive, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for path in files_under(bundle):
            add_file(archive, path, Path("ADI-Q.vst3") / path.relative_to(bundle))
        add_file(archive, standalone, "Standalone/ADI-Q.exe")
        add_file(archive, clap_binary(standalone), "CLAP/ADI-Q.clap")
        add_clap_notices(archive, clap, add_file)
        add_file(archive, build / "adi-q-ctest.xml", "Validation/adi-q-ctest.xml")
        for name in ("README.md", "FEATURE_STATUS.md", "VALIDATION.md", "SPECTRAL_DESIGN.md"):
            add_file(archive, PRODUCT / name, name)
        for name in ("LICENSE", "THIRD_PARTY.md"):
            add_file(archive, ROOT / name, name)
        for path in sorted(set(notices)):
            add_file(archive, path, Path("Licenses/JUCE") / path.relative_to(juce))
        for path in sorted(set(third_party_notices)):
            add_file(archive, path, Path("Licenses") / path.relative_to(ROOT))
        archive.writestr("Licenses/SOURCE-NOTICES.txt", "\n\n".join(header_notices) + "\n")
        archive.writestr("BUILD-VERIFICATION.json", json.dumps(verification, indent=2) + "\n")
    with tempfile.TemporaryDirectory(prefix="adi-q-source-") as temporary:
        dependency_archive = Path(temporary) / "dependency.zip"
        subprocess.run(["git", "-C", str(juce), "archive", "--format=zip", "--prefix=third_party/JUCE/",
                        "--output", str(dependency_archive), JUCE_REVISION], check=True)
        with zipfile.ZipFile(dependency_archive) as dependency, zipfile.ZipFile(source_archive, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
            for entry in dependency.infolist():
                if not entry.is_dir():
                    archive.writestr(entry, dependency.read(entry))
            for path in source_files():
                add_file(archive, path, path.relative_to(ROOT))
            add_clap_source(archive, clap)
            archive.writestr("SOURCE-MANIFEST.json", json.dumps(verification, indent=2) + "\n")
    for path in (binary_archive, source_archive):
        with zipfile.ZipFile(path) as archive:
            require(archive.testzip() is None, f"Archive CRC failure: {path}")
            require(len(archive.namelist()) == len(set(archive.namelist())), f"Duplicate archive names: {path}")
    validate_dependency(juce)
    require(source_inventory() == inventory, "Sources changed while packaging; archives will not be released")
    validate_build_receipt(receipt_path, juce, build, bundle, module, standalone, test_executable, inventory)
    verification["platform"] = "Windows x64"
    verification["artifacts"] = {path.name: {"sha256": digest(path), "bytes": path.stat().st_size} for path in (binary_archive, source_archive)}
    manifest = stage / "release-manifest.json"
    manifest.write_text(json.dumps(verification, indent=2) + "\n", encoding="utf-8")
    checksums = "".join(f"{digest(path)}  {path.name}\n" for path in (binary_archive, source_archive, manifest))
    (stage / "SHA256SUMS").write_text(checksums, encoding="utf-8")
    (stage / "SHA256SUMS.txt").write_text(checksums, encoding="utf-8")
    return verification["artifacts"]


def main():
    parser = argparse.ArgumentParser(description="Prepare verified ADI-Q development build and corresponding-source archives; no upload or installation.")
    parser.add_argument("--juce-dir", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-q-juce9")
    parser.add_argument("--destination", type=Path, default=PRODUCT / "Release" / VERSION)
    parser.add_argument("--build", action="store_true", help="Build and run the exact self-contained checks before packaging")
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--jobs", type=int, choices=range(1, 17), default=2)
    args = parser.parse_args()
    juce = args.juce_dir.resolve()
    build = args.build_dir.resolve()
    artifacts = build / "FX" / "ADI-Q" / "ADIQ_artefacts" / "Release"
    bundle = artifacts / "VST3" / "ADI-Q.vst3"
    module = bundle / "Contents" / "x86_64-win" / "ADI-Q.vst3"
    standalone = artifacts / "Standalone" / "ADI-Q.exe"
    test_executable = build / "FX" / "ADI-Q" / "Release" / "ADIQTests.exe"
    receipt_path = build / "adi-q-build-receipt.json"
    destination = args.destination.resolve()
    require(destination != PRODUCT and destination.is_relative_to(PRODUCT), "Release assets must stay inside the product folder")
    require(not destination.exists(), "Destination already exists; existing releases are never overwritten")
    validate_dependency(juce)
    if args.build:
        build_release(args, juce, build, bundle, module, standalone, test_executable, receipt_path)
    inventory = source_inventory()
    validate_build_receipt(receipt_path, juce, build, bundle, module, standalone, test_executable, inventory)
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".adi-q-package-", dir=destination.parent) as temporary:
        stage = Path(temporary) / "release"
        stage.mkdir()
        artifacts = package_assets(stage, juce, build, bundle, module, standalone, test_executable, receipt_path, inventory)
        require(not destination.exists(), "Destination appeared during packaging; refusing overwrite")
        stage.rename(destination)
    print(json.dumps(artifacts, indent=2))


if __name__ == "__main__":
    main()
