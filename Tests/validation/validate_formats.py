"""Run the format validators against explicitly named release artifacts."""

import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import plistlib
import subprocess
import sys


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def module_path(bundle):
    if bundle.is_file():
        return bundle
    if sys.platform == "darwin":
        with (bundle / "Contents/Info.plist").open("rb") as stream:
            name = plistlib.load(stream)["CFBundleExecutable"]
        return bundle / "Contents/MacOS" / name
    if sys.platform == "win32":
        return bundle / "Contents/x86_64-win" / bundle.name
    modules = list(bundle.glob("Contents/*-linux/*.so"))
    if len(modules) != 1:
        raise ValueError(f"Expected one platform module in {bundle}")
    return modules[0]


def validate(bundle, args):
    suffix = bundle.suffix.lower()
    result_dir = args.output / bundle.name
    result_dir.mkdir(exist_ok=False)
    env = os.environ.copy()
    editor = False
    if suffix == ".vst3":
        editor = args.with_editor
        tool = args.pluginval
        # pluginval accepts settings from the environment even in command-line mode.
        for option in ("STRICTNESS_LEVEL", "RANDOM_SEED", "TIMEOUT_MS", "VERBOSE",
                       "SKIP_GUI_TESTS", "DATA_FILE", "OUTPUT_DIR", "OUTPUT_FILENAME",
                       "REPEAT", "RANDOMISE", "SAMPLE_RATES", "BLOCK_SIZES", "VST3VALIDATOR"):
            env.pop(option, None)
        command = [tool, "--strictness-level", "10", "--random-seed", "1130",
                   "--timeout-ms", "180000", "--output-dir", result_dir]
        if not editor:
            command.append("--skip-gui-tests")
        command.extend(["--validate", bundle])
    elif suffix == ".clap":
        tool = args.clap_validator
        command = [tool, "validate", "--json", "--jobs", "1", bundle]
    else:
        raise ValueError(f"Unsupported format: {bundle}")
    if tool is None:
        raise ValueError(f"Supply the validator for {suffix}")
    report = {"artifact": str(bundle), "module_sha256": sha256(module_path(bundle)),
              "tool_sha256": sha256(tool), "command": list(map(str, command)),
              "editor_tests": editor}
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    with (result_dir / "stdout.log").open("wb") as stdout, (result_dir / "stderr.log").open("wb") as stderr:
        proc = subprocess.run(command, stdout=stdout, stderr=stderr, env=env, creationflags=flags)
    report["exit_code"] = proc.returncode
    output = (result_dir / "stdout.log").read_text(encoding="utf-8", errors="replace")
    if suffix == ".clap":
        # A loaded library may print its own diagnostics before the report.
        lines = output.splitlines()
        start = next((i for i, line in enumerate(lines) if line.strip() == "{"), None)
        if start is None:
            return {**report, "passed": False, "error": "No clap-validator JSON report"}
        report["library_stdout"] = lines[:start]
        results = json.loads("\n".join(lines[start:]))["results"]
        tally = Counter(row["status"]["code"] for row in results)
        report["tests"] = dict(tally)
        report["issues"] = [row for row in results if row["status"]["code"] not in ("success", "skipped")]
        passed = (tally["success"] > 0 and set(tally) <= {"success", "skipped", "warning"}
                  and any("plugin-instance" in row["test"] and row["status"]["code"] == "success"
                          for row in results))
    else:
        # Some hosts redirect pluginval's stdout. Its own report is authoritative.
        logs = list(result_dir.glob("*.txt"))
        if len(logs) == 1:
            output = logs[0].read_text(encoding="utf-8", errors="replace")
        lines = output.splitlines()
        report["tests_started"] = sum(line.startswith("Starting tests in:") for line in lines)
        passed = ("Strictness level: 10" in lines and f"Num plugins found: {args.expected_classes}" in lines
                  and bool(lines) and lines[-1].strip() == "SUCCESS")
    report["passed"] = proc.returncode == 0 and passed
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path, help="New directory for this run")
    parser.add_argument("--pluginval", type=Path, help="Path to the pluginval executable")
    parser.add_argument("--clap-validator", type=Path, help="Path to the clap-validator executable")
    parser.add_argument("--expected-classes", type=int, default=1, help="Expected number of VST3 effects in the supplied module")
    parser.add_argument("--with-editor", action="store_true", help="Include pluginval tests which open native windows")
    parser.add_argument("bundles", nargs="+", type=Path)
    args = parser.parse_args()
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=False)
    reports = []
    for path in args.bundles:
        try:
            report = validate(path.resolve(strict=True), args)
        except (KeyError, OSError, TypeError, ValueError) as exc:
            report = {"artifact": str(path), "passed": False, "error": str(exc)}
        reports.append(report)
        print(f"{'PASS' if report['passed'] else 'FAIL'} {path.name}", flush=True)
    (args.output / "summary.json").write_text(json.dumps(reports, indent=2) + "\n", encoding="utf-8")
    return int(any(not report["passed"] for report in reports))


if __name__ == "__main__":
    sys.exit(main())
