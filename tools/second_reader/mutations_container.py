"""Malformed and unusual containers, and what spec/container.md says a reader and a writer do with each.

    python tools/second_reader/mutations_container.py

runs every case against the second reader (container.py). The cases are also the negative corpus of libccf: the Python
tests run the same `CASES` against the library through `check`, so there is one list and two implementations.

A case is `Case(name, bytes, expect)`; `expect` has any of
  open      "format" when the container itself is refused (nothing else is then looked at)
  slots     {slot: "empty" | "filled" | "absent" | "format" | "argument"}: what reading the slot gives
  segments  {slot: "ok" | "format"}: whether the slot's segment opens as a CCF file
  verify    "ok" or the class of the refusal; `report` is the exact report of an ok verification
  puts      [(slot, corpus case, outcome)]: "ok" puts the segment and the result must verify, else the class of the refusal
"""

import os
import struct
import sys
from dataclasses import dataclass, field

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
CONF = os.path.join(HERE, "..", "..", "spec", "conformance")
import container as second  # noqa: E402
from container import crc, up8  # noqa: E402


def corpus(name):
    with open(f"{CONF}/{name}.ccf", "rb") as f:
        return f.read()


@dataclass
class Case:
    name: str
    data: bytes
    expect: dict = field(default_factory=dict)


def seal(slots):
    """A slot's 16 bytes from an offset and a length, with a valid checksum."""
    body = struct.pack("<QI", *slots)
    return body + struct.pack("<I", crc(body))


def with_slot(data, k, raw):
    return data[:16 + 16 * k] + raw + data[32 + 16 * k:]


def with_header(data, version=1, required=0, slots=None):
    slots = struct.unpack_from("<I", data, 8)[0] if slots is None else slots
    head = struct.pack("<4sHHI", b"CCFC", version, required, slots)
    return head + struct.pack("<I", crc(head)) + data[16:]


def put(data, k, segment):
    plan = second.Container(data).plan_put(k, segment)
    return second.apply_put(data, plan, segment)


# Six slots; 2 and 4 are empty. bars-chunks is 7267 bytes, so five zero bytes follow it, and metadata is 405.
NAMES = {0: "bars-contiguous", 1: "bars-chunks", 3: "metadata", 5: "ordinal-index"}


def base(slots=6, names=None):
    data = second.create(slots)
    for k, name in (names or NAMES).items():
        data = put(data, k, corpus(name))
    return data


def offsets(data):
    c = second.Container(data)
    return {k: c.slot(k)[1:] for k in range(c.slots) if c.slot(k)[0] != "empty"}


def build():
    B = base()
    at = offsets(B)
    end = max(o + n for o, n in at.values())
    start = 16 + 16 * 6
    partial = corpus("bars-gaps")[:100]
    cases = []

    def add(name, data, **expect):
        cases.append(Case(name, data, expect))

    GOOD = {"slots": {0: "filled", 1: "filled", 2: "empty", 3: "filled", 4: "empty", 5: "filled"}, "verify": "ok",
            "segments": {0: "ok", 1: "ok", 3: "ok", 5: "ok"}, "report": {"filled": 4, "dead": 0, "dead_bytes": 0, "tail_bytes": 0}}
    add("base", B, **GOOD)
    add("head only", second.create(6), verify="ok", slots={0: "empty", 5: "empty"},
        report={"filled": 0, "dead": 0, "dead_bytes": 0, "tail_bytes": 0})
    add("65536 slots", second.create(65536), verify="ok", slots={0: "empty", 65535: "empty", 65536: "argument"})
    add("slot number past the table", B, slots={6: "argument", 7: "argument"})

    # --- the header
    add("magic", b"CCFD" + B[4:], open="format")
    add("magic, one byte", b"C", open="format")
    add("empty file", b"", open="format")
    add("15 bytes", B[:15], open="format")
    add("version 2", with_header(B, version=2), open="format")
    add("version 2, checksum not repaired", B[:4] + struct.pack("<H", 2) + B[6:], open="format")
    add("version 0", with_header(B, version=0), open="format")
    add("required bit 0", with_header(B, required=1), open="format")
    add("required bit 15", with_header(B, required=0x8000), open="format")
    add("slot_count 0", with_header(B, slots=0), open="format")
    add("slot_count 65537", with_header(B, slots=65537), open="format")
    add("slot_count 4 billion", with_header(B, slots=0xFFFFFFFF), open="format")
    add("header_crc", B[:12] + struct.pack("<I", struct.unpack_from("<I", B, 12)[0] ^ 1) + B[16:], open="format")
    add("slot_count changed, checksum not repaired", B[:8] + struct.pack("<I", 7) + B[12:], open="format")
    add("ends one byte inside the slot table", B[:start - 1], open="format")
    add("ends inside the slot table", B[:20], open="format")
    add("slot_count 7 with a table of 6", with_header(B, slots=7), slots={0: "format", 6: "format"}, verify="format")

    # --- one slot
    add("slot_crc", with_slot(B, 0, B[16:28] + bytes([B[28] ^ 1, 0, 0, 0])), slots={0: "format", 1: "filled", 3: "filled", 2: "empty"})
    add("slot nearly empty", with_slot(B, 2, bytes(15) + b"\1"), slots={2: "format", 3: "filled"})
    add("slot offset 4 mod 8", with_slot(B, 3, seal((at[3][0] + 4, at[3][1]))), slots={3: "format", 5: "filled"})
    add("slot offset 1 mod 8", with_slot(B, 3, seal((at[3][0] + 1, at[3][1]))), slots={3: "format"})
    add("slot offset 8 below the segments", with_slot(B, 3, seal((start - 8, at[3][1]))), slots={3: "format"})
    add("slot offset 0", with_slot(B, 3, seal((0, at[3][1]))), slots={3: "format"})
    add("slot length 0", with_slot(B, 3, seal((at[3][0], 0))), slots={3: "format"})
    add("slot end wraps", with_slot(B, 3, seal((2 ** 64 - 8, 16))), slots={3: "format"})
    add("slot at the start of the segments", with_slot(B, 2, seal((start, 40))), slots={2: "filled"})
    add("slot offset 2^63", with_slot(B, 3, seal((2 ** 63, at[3][1]))), slots={3: "absent"}, verify="format")
    add("slot beyond the end of the file", B[:end - 1], slots={5: "absent", 3: "filled", 0: "filled"}, verify="format",
        segments={3: "ok"})
    add("every segment beyond", B[:start], slots={0: "absent", 1: "absent", 2: "empty", 3: "absent", 5: "absent"}, verify="format")

    # --- the walk
    add("a replaced segment is dead", put(B, 3, corpus("metadata")), verify="ok", slots={3: "filled"},
        report={"filled": 4, "dead": 1, "dead_bytes": at[3][1], "tail_bytes": 0})
    dead = put(B, 3, corpus("metadata"))
    add("a dead segment's payload is not read", dead[:at[3][0] + at[3][1] - 1] + bytes([dead[at[3][0] + at[3][1] - 1] ^ 255]) +
        dead[at[3][0] + at[3][1]:], verify="ok", report={"filled": 4, "dead": 1, "dead_bytes": at[3][1], "tail_bytes": 0})
    add("a dead segment's magic", dead[:at[3][0]] + b"XCF\0" + dead[at[3][0] + 4:], verify="format")
    add("zero padding after the last segment", B + bytes(5), verify="ok", report={**GOOD["report"], "tail_bytes": 5})
    add("an unfinished append", B + bytes(end % 8 and 8 - end % 8) + partial, verify="ok", slots=GOOD["slots"],
        report={**GOOD["report"], "tail_bytes": len(B) + (end % 8 and 8 - end % 8) + len(partial) - end})
    add("47 bytes after the last segment", B + bytes(5) + partial[:47], verify="ok", report={**GOOD["report"], "tail_bytes": 52})
    tail_at = up8(end)
    add("a slot in the unfinished tail", with_slot(B + bytes(tail_at - end) + partial, 4, seal((tail_at, 100))), verify="format",
        slots={4: "filled"})
    add("a slot in the unfinished tail, segment past the end", with_slot(B + bytes(tail_at - end) + partial, 4, seal((tail_at, 5000))),
        verify="format", slots={4: "absent"})
    add("a slot in the middle of a segment", with_slot(B, 3, seal((at[3][0] + 8, at[3][1] - 8))), verify="format",
        slots={3: "filled"}, segments={3: "format"})
    add("a slot shorter than its segment", with_slot(B, 3, seal((at[3][0], at[3][1] - 8))), verify="format",
        slots={3: "filled"}, segments={3: "format"})
    add("a slot longer than its segment", with_slot(B, 5, seal((at[5][0], at[5][1] + 8))), verify="format",
        slots={5: "absent"})
    add("two slots, one segment", with_slot(B, 2, seal(at[3])), verify="format", slots={2: "filled", 3: "filled"})
    add("padding that is not zero", B[:at[1][0] + at[1][1]] + b"\0\0\1" + B[at[1][0] + at[1][1] + 3:], verify="format")
    add("padding of zeros, last byte one", B[:at[1][0] + at[1][1] + 4] + b"\1" + B[at[1][0] + at[1][1] + 5:], verify="format")
    huge = b"CCF\0" + bytes(12) + struct.pack("<IIII", *[0xFFFFFFFF] * 4) + bytes(16)
    add("a header whose length wraps ends the walk", B + bytes(tail_at - end) + huge, verify="ok",
        report={**GOOD["report"], "tail_bytes": len(B) + tail_at - end + 48 - end})
    add("a header whose length passes the end", B + bytes(tail_at - end) + corpus("bars-gaps")[:48], verify="ok",
        report={**GOOD["report"], "tail_bytes": len(B) + tail_at - end + 48 - end})
    last = at[3][0] + at[3][1] - 1
    add("a live segment with a bad frame", B[:last] + bytes([B[last] ^ 1]) + B[last + 1:], verify="format",
        slots={3: "filled"}, segments={3: "ok"})
    add("a complete segment no slot names is dead", B + bytes(tail_at - end) + corpus("metadata"), verify="ok",
        report={**GOOD["report"], "dead": 1, "dead_bytes": len(corpus("metadata"))})
    add("a live segment of another version", B[:at[3][0] + 4] + struct.pack("<H", 2) + B[at[3][0] + 6:], verify="format",
        slots={3: "filled"}, segments={3: "format", 0: "ok"})
    add("a live segment that is not a file", with_slot(B, 2, seal((start, 40))), verify="format", segments={2: "format"})

    # --- the writer
    P = {"puts": [(4, "metadata", "ok")]}
    add("put in an empty slot", B, **P)
    add("put in a filled slot", B, puts=[(3, "bars-gaps", "ok")])
    add("put in slot 0 of an empty container", second.create(3), puts=[(0, "empty", "ok")])
    add("put cuts an unfinished append", B + bytes(5) + partial, puts=[(2, "anchors", "ok")])
    add("put cuts a dead segment at the end", B + bytes(tail_at - end) + corpus("metadata"), puts=[(2, "anchors", "ok")])
    add("put pads the last segment to 8", put(second.create(2), 0, corpus("bars-chunks")), puts=[(1, "bars-chunks", "ok")])
    add("put in a torn slot", with_slot(B, 3, B[16 + 48:28 + 48] + bytes(4)), puts=[(3, "metadata", "ok")])
    add("put in a slot that is beyond the file", B[:end - 1], puts=[(5, "ordinal-index", "ok")])
    add("put with another slot torn", with_slot(B, 3, B[16 + 48:28 + 48] + bytes(4)), puts=[(4, "metadata", "format")])
    add("put with another slot beyond the file", B[:end - 1], puts=[(4, "metadata", "format")])
    add("put in slot 6", B, puts=[(6, "metadata", "argument")])
    add("put a segment that is not a file", B, puts=[(4, b"CCF\0" + bytes(100), "format")])
    add("put an empty segment", B, puts=[(4, b"", "argument")])
    add("put a segment of another version", B, puts=[(4, corpus("metadata")[:4] + struct.pack("<H", 2) + corpus("metadata")[6:], "format")])
    return cases


CASES = build()


def check(case, impl):
    """What `impl` does with the case, compared with its expectation; returns the list of differences.

    `impl` has `open(bytes)`, `slot(container, k)` -> "empty" | "filled" | "absent", `segment(container, k)` which opens the
    slot's segment as a file, `verify(container)` -> dict, and `plan_put(container, k, segment)` -> dict; each raises an
    exception whose class name or `cls` is the class of the refusal, and `impl.cls(exception)` names it."""
    expect, diffs = case.expect, []

    def run(call, *args):
        try:
            return "ok", call(*args)
        except Exception as e:  # noqa: BLE001
            return impl.cls(e), None

    got, container = run(impl.open, case.data)
    if expect.get("open"):
        return [] if got == expect["open"] else [f"open: expected {expect['open']}, got {got}"]
    if got != "ok":
        return [f"open: expected ok, got {got}"]
    for k, want in expect.get("slots", {}).items():
        got, state = run(impl.slot, container, k)
        got = state if got == "ok" else got
        if got != want:
            diffs.append(f"slot {k}: expected {want}, got {got}")
    for k, want in expect.get("segments", {}).items():
        got, _ = run(impl.segment, container, k)
        if got != want:
            diffs.append(f"segment {k}: expected {want}, got {got}")
    if "verify" in expect:
        got, report = run(impl.verify, container)
        if got != expect["verify"]:
            diffs.append(f"verify: expected {expect['verify']}, got {got}")
        elif "report" in expect and report != expect["report"]:
            diffs.append(f"verify report: expected {expect['report']}, got {report}")
    for k, what, want in expect.get("puts", []):
        segment = what if isinstance(what, bytes) else corpus(what)
        got, plan = run(impl.plan_put, container, k, segment)
        if got != want:
            diffs.append(f"put in slot {k}: expected {want}, got {got}")
        if got != "ok":
            continue
        ref = second.Container(case.data).plan_put(k, segment)
        if plan != ref:
            diffs.append(f"put in slot {k}: plan {plan} differs from the second reader's {ref}")
            continue
        after = second.apply_put(case.data, plan, segment)
        got, again = run(impl.open, after)
        if got != "ok":
            diffs.append(f"after the put in slot {k}: open gives {got}")
            continue
        got, _ = run(impl.verify, again)
        if got != "ok":
            diffs.append(f"after the put in slot {k}: verify gives {got}")
        if second.Container(after).segment(k) != segment:
            diffs.append(f"after the put in slot {k}: the slot holds other bytes")
    return diffs


class SecondReader:
    cls = staticmethod(lambda e: getattr(e, "cls", type(e).__name__))
    open = staticmethod(second.Container)
    slot = staticmethod(lambda c, k: c.slot(k)[0])
    segment = staticmethod(lambda c, k: c.open_slot(k))
    verify = staticmethod(lambda c: c.verify())
    plan_put = staticmethod(lambda c, k, segment: c.plan_put(k, segment))


def main():
    bad = 0
    for case in CASES:
        diffs = check(case, SecondReader)
        bad += bool(diffs)
        print(("ok   " if not diffs else "DIFF ") + f"{case.name:55s}", "; ".join(diffs))
    print(f"{len(CASES)} cases, {bad} differ")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
