"""Independent reader of a CCF container, written from spec/container.md only (a segment is read by reader.py).

A container is bytes. `Container(data)` refuses what the spec says a reader refuses; `slot` and `open_slot` read one slot;
`verify` is the walk; `plan_put` is what a writer decides before it touches the file; `create` is the first write.
"""

import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import reader  # noqa: E402
from reader import CcfError, FormatError  # noqa: E402

MAGIC = b"CCFC"
MAX_SLOTS = 1 << 16
MAX_SEGMENT = (1 << 32) - 1
MAX_CONTAINER = (1 << 63) - 1


class ArgumentError(CcfError):
    cls = "argument"


def crc(data):
    return zlib.crc32(data) & 0xFFFFFFFF


def up8(n):
    return (n + 7) & ~7


def create(slots):
    """The bytes of a new container: the header and a slot table of zero bytes."""
    if not 1 <= slots <= MAX_SLOTS:
        raise ArgumentError(f"{slots} slots is outside 1 to 65536")
    head = struct.pack("<4sHHI", MAGIC, 1, 0, slots)
    return head + struct.pack("<I", crc(head)) + bytes(16 * slots)


class Container:
    def __init__(self, data):
        self.data = data = bytes(data)
        if len(data) < 16:
            raise FormatError(f"container of {len(data)} bytes is shorter than its 16-byte header")
        magic, version, required, slots, header_crc = struct.unpack_from("<4sHHII", data)
        if magic != MAGIC:
            raise FormatError(f"not a CCF container: magic {magic!r}")
        if version != 1:
            raise FormatError(f"container version {version} is not readable")
        if required:
            raise FormatError(f"required bit {(required & -required).bit_length() - 1} is set and not understood")
        if slots == 0 or slots > MAX_SLOTS:
            raise FormatError(f"slot_count {slots} is outside 1 to 65536")
        if crc(data[:12]) != header_crc:
            raise FormatError("header_crc does not match the header")
        self.slots = slots
        self.start = 16 + 16 * slots
        if len(data) < self.start:
            raise FormatError(f"container of {len(data)} bytes ends inside its {slots} slots")

    def _slot_bytes(self, k):
        if not 0 <= k < self.slots:
            raise ArgumentError(f"slot {k} is outside 0 to {self.slots - 1}")
        return self.data[16 + 16 * k:32 + 16 * k]

    def _parse(self, k):
        """('empty',) or ('filled', offset, length) of a sound slot; FormatError naming slot k otherwise."""
        raw = self._slot_bytes(k)
        if raw == bytes(16):
            return ("empty",)
        offset, length, slot_crc = struct.unpack("<QII", raw)
        if crc(raw[:12]) != slot_crc:
            raise FormatError(f"slot {k}: slot_crc does not match")
        if offset % 8:
            raise FormatError(f"slot {k}: offset {offset} is not a multiple of 8")
        if offset < self.start:
            raise FormatError(f"slot {k}: offset {offset} is below the start of the segments, {self.start}")
        if length == 0:
            raise FormatError(f"slot {k}: length is 0")
        if offset + length >= 1 << 64:
            raise FormatError(f"slot {k}: offset + length wraps")
        return ("filled", offset, length)

    def slot(self, k):
        """('empty',), ('filled', offset, length), or ('absent', offset, length) when the segment ends past the bytes."""
        s = self._parse(k)
        if s[0] == "filled" and s[1] + s[2] > len(self.data):
            return ("absent", s[1], s[2])
        return s

    def segment(self, k):
        s = self.slot(k)
        return None if s[0] != "filled" else self.data[s[1]:s[1] + s[2]]

    def open_slot(self, k):
        """The segment of slot k read as a CCF file, or None when the slot is empty or absent."""
        seg = self.segment(k)
        return None if seg is None else reader.Ccf(seg)

    def walk(self):
        """[(offset, length)] of the complete CCF files from the start of the segments, and the end of the last."""
        data, pos, out, end = self.data, self.start, [], self.start
        while len(data) - pos >= 48 and data[pos:pos + 4] == b"CCF\x00":
            chunks, columns, section = struct.unpack_from("<III", data, pos + 20)
            payload = struct.unpack_from("<Q", data, pos + 32)[0]
            total = 48 + section + chunks * (16 + 12 * columns) + payload
            if total >= 1 << 64 or total > len(data) - pos:
                break
            out.append((pos, total))
            end = pos + total
            nxt = up8(end)
            if any(data[end:min(nxt, len(data))]):
                break
            pos = nxt
        return out, end

    def verify(self):
        """The walk and the slot rules, then every live segment as a CCF file: {filled, dead, dead_bytes, tail_bytes}."""
        slots = [(k, self._parse(k)) for k in range(self.slots)]
        filled = [(k, s[1], s[2]) for k, s in slots if s[0] == "filled"]
        segments, end = self.walk()
        by_offset = {o: n for o, n in segments}
        named = {}
        for k, offset, length in filled:
            if offset + length > len(self.data):
                raise FormatError(f"slot {k}: its segment ends at {offset + length}, past the end of the file")
            if offset not in by_offset:
                where = "in the unfinished tail" if offset >= end else "not at the start of a segment"
                raise FormatError(f"slot {k}: offset {offset} is {where}")
            if by_offset[offset] != length:
                raise FormatError(f"slot {k}: length {length} differs from the segment's {by_offset[offset]}")
            if offset in named:
                raise FormatError(f"slots {named[offset]} and {k} name the same segment")
            named[offset] = k
        for offset, k in named.items():
            try:
                reader.Ccf(self.data[offset:offset + by_offset[offset]]).read()
            except CcfError as e:
                raise type(e)(f"slot {k}: {e.args[0]}") from None
        dead = [(o, n) for o, n in segments if o not in named]
        return {"filled": len(filled), "dead": len(dead), "dead_bytes": sum(n for _, n in dead),
                "tail_bytes": len(self.data) - end}

    def plan_put(self, k, segment):
        """What a writer does to put `segment` in slot k: cut the file at `cut`, write zeros up to `offset` and the
        segment there, then the 16 bytes `slot` at `slot_at`. Refuses as the spec's Writing chapter says."""
        self._slot_bytes(k)
        if not 0 < len(segment) <= MAX_SEGMENT:
            raise ArgumentError(f"a segment of {len(segment)} bytes is empty or has 2^32 bytes or more")
        reader.Ccf(segment)
        cut = self.start
        for j in range(self.slots):
            try:
                s = self.slot(j)
            except FormatError as e:
                if j == k:
                    continue
                raise FormatError(f"the container is damaged: {e.args[0]}") from None
            if s[0] == "absent":
                if j == k:
                    continue
                raise FormatError(f"the container is damaged: slot {j} ends past the end of the file")
            if s[0] == "filled":
                cut = max(cut, s[1] + s[2])
        offset = up8(cut)
        if offset + len(segment) > MAX_CONTAINER:
            raise ArgumentError("the container would pass 2^63 - 1 bytes")
        body = struct.pack("<QI", offset, len(segment))
        return {"cut": cut, "offset": offset, "slot_at": 16 + 16 * k, "slot": body + struct.pack("<I", crc(body))}


def apply_put(data, plan, segment):
    """The container after the three steps of Writing, as bytes."""
    data = bytearray(data[:plan["cut"]])
    data += bytes(plan["offset"] - len(data)) + segment
    data[plan["slot_at"]:plan["slot_at"] + 16] = plan["slot"]
    return bytes(data)
