"""Probe the exported CLAP state extension using archived processor states."""
import argparse
import json
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

from parity import FIXTURES, component_state


# Each pairing supplies a valid state in the same encoding but for a different product.
CASES = {
    "ADI-Q": ("bell", "ADI-L"),
    "ADI-L": ("drive", "ADI-Q"),
    "ADI Still": ("broad", "ADI-Clip"),
    "ADI-Clip": ("four-band", "ADI Still"),
}


def from_fixture(product, stem):
    return component_state((FIXTURES / product / (stem + ".vstpreset")).read_bytes())


def xml_tree(data):
    magic, length = struct.unpack_from("<4sI", data)
    if magic != b"VC2!" or len(data) != 9 + length:
        raise ValueError("Invalid XML fixture")
    return ET.fromstring(data[8:8 + length])


def legacy(product, current):
    if product in {"ADI-Q", "ADI-L"}:
        doc = json.loads(current)
        if product == "ADI-Q":
            doc["version"] = 1
            doc["parameters"] = doc["parameters"][:609]
            doc.pop("midiMappings", None)
        else:
            for key in ("parameters", "comparisonA", "comparisonB"):
                fields = list(doc[key])
                for field in fields[fields.index("exportOversampling"):]:
                    del doc[key][field]
        return json.dumps(doc).encode()

    tree = xml_tree(current)
    if product == "ADI Still":
        tree.remove(tree.find("./PARAM[@id='oversampling']"))
        tree.set("schemaVersion", "2")
    else:
        for field in ("displayMode", "displayScale"):
            del tree.attrib[field]
    body = ET.tostring(tree, encoding="utf-8")
    return struct.pack("<4sI", b"VC2!", len(body)) + body + b"\0"


def check_upgrade(product, old, current):
    if product == "ADI-Q":
        before, after = json.loads(old), json.loads(current)
        assert after["version"] == 5
        assert all(row["value"] == 0 for row in after["parameters"][731:])
        expected_extensions = [f"{field}{index}" for field in ("spectral_slope", "spectral_key") for index in range(24)]
        assert [row["id"] for row in after["parameters"][731:]] == expected_extensions
        assert before["parameters"] == after["parameters"][:609]
    elif product == "ADI-L":
        before, after = json.loads(old), json.loads(current)
        for key in ("parameters", "comparisonA", "comparisonB"):
            for field, value in before[key].items():
                assert value == after[key][field], (key, field)
    else:
        before, after = xml_tree(old), xml_tree(current)
        for param in before.findall("PARAM"):
            restored = after.find("./PARAM[@id='" + param.get("id") + "']")
            assert restored is not None and float(param.get("value")) == float(restored.get("value"))
        if product == "ADI Still":
            assert after.get("schemaVersion") == "3"
            assert float(after.find("./PARAM[@id='oversampling']").get("value")) == 0
        else:
            assert after.get("displayMode") == "0" and after.get("displayScale") == "2"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("product", choices=CASES)
    parser.add_argument("host", type=Path)
    parser.add_argument("module", type=Path)
    args = parser.parse_args()
    case, other = CASES[args.product]
    with tempfile.TemporaryDirectory() as temporary:
        folder = Path(temporary)
        state = from_fixture(args.product, case)
        older = legacy(args.product, state)
        (folder / "state.in").write_bytes(state)
        (folder / "foreign.in").write_bytes(from_fixture(other, "default"))
        (folder / "legacy.in").write_bytes(older)
        subprocess.run([args.host, args.module, "--check-state", folder], check=True)
        check_upgrade(args.product, older, (folder / "upgraded.out").read_bytes())
    print(f"PASS {args.product}: rejected four invalid streams, exact state rollback, current and legacy recall")


if __name__ == "__main__":
    main()
