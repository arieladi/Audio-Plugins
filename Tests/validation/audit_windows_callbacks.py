"""Count Windows critical-section entries and heap calls during warm VST3 or CLAP callbacks."""
import argparse
from collections import Counter
import ctypes
import hashlib
import json
import os
from pathlib import Path
import re
import site
import subprocess
import sys


def render(module, effect=None):
    import numpy as np
    from pedalboard import VST3Plugin

    kernel = ctypes.windll.kernel32
    if not kernel.IsDebuggerPresent():
        raise RuntimeError("Run the probe through the console debugger")
    plugin = VST3Plugin(str(module), plugin_name=effect) if effect else VST3Plugin(str(module))
    single = np.zeros((2, 256), dtype=np.float32)
    multiple = np.zeros((2, 4096), dtype=np.float32)
    plugin.process(multiple, 48000, buffer_size=256, reset=False)
    kernel.DebugBreak()
    plugin.process(single, 48000, buffer_size=256, reset=False)
    kernel.DebugBreak()
    plugin.process(multiple, 48000, buffer_size=256, reset=False)
    kernel.DebugBreak()


def debugger_commands():
    lines = ["g", "lmf", "r @$t0 = @$tid", ".echo ADI-ONE"]
    lines.append(r'bp ntdll!RtlEnterCriticalSection ".if (@$tid == @$t0) { .printf \"ENTER %p %p\\n\", poi(@rsp), @rcx }; gc"')
    for kind, api in (("allocate", "RtlAllocateHeap"), ("reallocate", "RtlReAllocateHeap"), ("free", "RtlFreeHeap")):
        lines.append(f'bp ntdll!{api} ".if (@$tid == @$t0) {{ .echo HEAP-{kind}; kn 15; .echo HEAP-END }}; gc"')
    return "\n".join(lines + ["g", ".echo ADI-SIXTEEN", "g", ".echo ADI-END", "bc *", "q", ""])


def examine(log, module):
    bounds = None
    for match in re.finditer(r"^([\da-f`]+) ([\da-f`]+)\s+(\S+)\s+([A-Za-z]:\\[^\r\n]+)$", log, re.M):
        if os.path.normcase(match[4].strip()) == os.path.normcase(str(module)):
            bounds = (int(match[1].replace("`", ""), 16), int(match[2].replace("`", ""), 16), match[3])
            break
    if bounds is None:
        raise ValueError("Requested plug-in missing from debugger module table")
    base, end, name = bounds
    frames = re.compile(r"^[a-f\d]+\s+\S+\s+\S+\s+" + re.escape(name) + r"[!+]", re.I)
    reports = {}
    for count, start, finish in ((1, "ADI-ONE", "ADI-SIXTEEN"), (16, "ADI-SIXTEEN", "ADI-END")):
        payload = log.split("\n" + start + "\n")[1].split("\n" + finish + "\n")[0]
        locks, heap, objects = Counter(), Counter(), set()
        active_heap = None
        plugin_frame = False
        windows_entries = 0
        windows_heap_events = 0
        for line in payload.splitlines():
            if line.startswith("ENTER "):
                _, address, obj = line.split()
                site_rva = int(address, 16)
                windows_entries += 1
                if base <= site_rva < end:
                    locks[hex(site_rva - base)] += 1
                    objects.add(obj)
            elif line == "HEAP-END":
                if active_heap:
                    windows_heap_events += 1
                if active_heap and plugin_frame:
                    heap[active_heap] += 1
                active_heap = None
            elif line.startswith("HEAP-"):
                active_heap = line[5:]
                plugin_frame = False
            elif active_heap and frames.search(line):
                plugin_frame = True
        if windows_entries == 0 or windows_heap_events == 0:
            raise ValueError("Missing lock or heap events from the render process")
        reports[str(count)] = {"module_lock_entries_by_rva": dict(locks), "distinct_module_lock_objects": len(objects),
                                "heap_events_with_module_frame": dict(heap), "process_lock_entries": windows_entries,
                                "process_heap_events": windows_heap_events}
    return reports


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("module", type=Path)
    parser.add_argument("--cdb", type=Path)
    parser.add_argument("--output", type=Path, help="New directory for the raw trace and report")
    parser.add_argument("--clap-host", type=Path, help="The native Windows CLAP audit host built for this test")
    parser.add_argument("--automate", action="store_true", help="Send one changed parameter event each CLAP callback")
    parser.add_argument("--effect", help="Descriptor to test in a multi-effect module (VST3 name or CLAP ID)")
    parser.add_argument("--render", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    module = args.module.resolve(strict=True)
    if module.is_dir():
        module = (module / "Contents/x86_64-win" / module.name).resolve(strict=True)
    if args.render:
        render(module, args.effect)
        return 0
    if sys.platform != "win32" or args.cdb is None or args.output is None:
        parser.error("Windows x64, --cdb and --output are required")
    is_clap = module.suffix.lower() == ".clap"
    if is_clap != bool(args.clap_host) or (args.automate and not is_clap):
        parser.error("Pass --clap-host with CLAP modules. --automate is available for CLAP only.")
    cdb = args.cdb.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    commands = output / "commands.txt"
    commands.write_text(debugger_commands(), encoding="ascii")
    raw = output / "cdb.log"
    env = os.environ.copy()
    env["PYTHONPATH"] = os.pathsep.join([*site.getsitepackages(), env.get("PYTHONPATH", "")])
    env["_NO_DEBUG_HEAP"] = "1"
    env["_NT_SYMBOL_PATH"] = str(cdb.parent)
    env.pop("ADI_CLAP_PROBE_AUTOMATE", None)
    if is_clap:
        host = args.clap_host.resolve(strict=True)
        (output / "input.f32").write_bytes(bytes(256 * 2 * 4 * 64))
        host_command = [host, module, "48000", "256", output]
        if args.effect:
            host_command.extend(["--id", args.effect])
        if args.automate:
            env["ADI_CLAP_PROBE_AUTOMATE"] = "1"
    else:
        host_command = [sys._base_executable, "-B", Path(__file__).resolve(), module, "--render"]
        if args.effect:
            host_command.extend(["--effect", args.effect])
    with raw.open("wb") as stream:
        result = subprocess.run([cdb, "-sins", "-G", "-cf", commands, *host_command], env=env,
                                stdout=stream, stderr=subprocess.STDOUT, timeout=180,
                                creationflags=subprocess.CREATE_NO_WINDOW, check=True)
    log = raw.read_text(encoding="utf-8", errors="replace")
    if "\nADI-END\n" not in log:
        raise RuntimeError(f"Incomplete debugger marker sequence in {raw}")
    reports = examine(log, module)
    data = {"module": str(module), "sha256": hashlib.sha256(module.read_bytes()).hexdigest(),
            "debugger_exit": result.returncode, "format": module.suffix.lower(),
            "automation": args.automate, "silent_blocks": reports}
    if args.effect:
        data["effect"] = args.effect
    if is_clap:
        data["test_host_sha256"] = hashlib.sha256(host.read_bytes()).hexdigest()
        if args.automate:
            data["parameter"] = re.search(r"^Automating (.+)$", log, re.M).group(1)
    (output / "report.json").write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(data, indent=2))
    return int(any(row["module_lock_entries_by_rva"] or row["heap_events_with_module_frame"]
                   for row in reports.values()))


if __name__ == "__main__":
    sys.exit(main())
