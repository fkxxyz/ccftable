"""Writes the container part of the conformance corpus: spec/conformance/container/NAME.ccfc with NAME.json.

    CCF_LIBRARY=/path/to/libccf.so python tools/corpus/make_containers.py [OUT_DIR]

Every segment is a file of spec/conformance/ copied unchanged, so a reader checks a segment by comparing bytes with that
file. The sidecar states each filled or absent slot, whether verification must pass, and its report. Like the files, the
containers are frozen: this script writes new cases and refuses to replace an existing one.
"""

from __future__ import annotations

import json
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "bindings" / "python" / "src"))

import ccftable  # noqa: E402

FILES = ROOT / "spec" / "conformance"
BASIC = {0: "bars-contiguous", 1: "bars-chunks", 3: "metadata", 5: "tans-rank"}


def file_bytes(name: str) -> bytes:
    return (FILES / f"{name}.ccf").read_bytes()


def build(path: Path, slots: int, puts: list[tuple[int, str]]) -> None:
    ccftable.create_container(path, slots)
    for slot, name in puts:
        ccftable.put_segment(path, slot, file_bytes(name))


def cases(work: Path) -> list[dict]:
    basic = work / "basic.ccfc"
    build(basic, 6, sorted(BASIC.items()))
    data = basic.read_bytes()
    dead, wide = work / "dead.ccfc", work / "wide.ccfc"
    build(dead, 6, sorted(BASIC.items()) + [(3, "bars-gaps")])
    build(wide, 300, [(0, "empty"), (299, "no-index")])
    return [
        {"name": "basic", "data": data, "slots": BASIC,
         "note": "six slots, four filled with files of the corpus and two empty; the file in slot 1 has 7267 bytes, so five zero bytes follow it"},
        {"name": "dead", "data": dead.read_bytes(), "slots": {**BASIC, 3: "bars-gaps"},
         "note": "slot 3 was put twice: the first segment (metadata) stays in the file, named by no slot, and is not read"},
        {"name": "unfinished", "data": data + bytes(5) + file_bytes("anchors")[:100], "slots": BASIC,
         "note": "an append that did not finish: five zero bytes and the first 100 bytes of a file after the last segment"},
        {"name": "absent", "data": data[:-1], "slots": {**BASIC, 5: None},
         "note": "the file ends one byte inside the segment of slot 5, as a reader sees a container a writer is appending to: "
                 "slot 5 is absent for it, and verification refuses"},
        {"name": "wide", "data": wide.read_bytes(), "slots": {0: "empty", 299: "no-index"},
         "note": "300 slots, two filled: the segments start after a table of 4800 bytes"},
    ]


def describe(case: dict) -> dict:
    """The sidecar: what a correct reader finds, taken from the library and checked against what was built."""
    data = case["data"]
    with ccftable.Container(data) as c:
        slots = {}
        for k in range(c.slots):
            state = c.state(k)
            if state == "empty":
                continue
            entry = {"state": state}
            if state == "filled":
                entry["file"] = case["slots"][k]
                assert bytes(c.segment(k)) == file_bytes(entry["file"])
            else:
                assert case["slots"][k] is None
            slots[str(k)] = entry
        try:
            report, verify = c.verify()._asdict(), "ok"
        except ccftable.FormatError:
            report, verify = None, "refused"
    return {"note": case["note"], "slot_count": c.slots, "bytes": len(data), "slots": slots, "verify": verify,
            "report": report}


def main() -> None:
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else FILES / "container"
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as work:
        for case in cases(Path(work)):
            target = out / f"{case['name']}.ccfc"
            if target.exists():
                print(f"{case['name']}: exists, kept")
                continue
            target.write_bytes(case["data"])
            (out / f"{case['name']}.json").write_text(json.dumps(describe(case), indent=1) + "\n")
            print(f"{case['name']:12} {len(case['data']):7} bytes")


if __name__ == "__main__":
    main()
