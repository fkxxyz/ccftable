"""Open, read, write: the thin typed surface over the C library."""

from __future__ import annotations

import json
import mmap
from pathlib import Path

import numpy as np

from ._native import check, ffi, lib, text

_INTEGER = {1: "i1", 2: "u1", 3: "i2", 4: "u2", 5: "i4", 6: "u4", 7: "i8", 8: "u8"}
_CTYPE = {np.dtype("i1"): 1, np.dtype("u1"): 2, np.dtype("i2"): 3, np.dtype("u2"): 4, np.dtype("i4"): 5,
          np.dtype("u4"): 6, np.dtype("i8"): 7, np.dtype("u8"): 8, np.dtype("f8"): 9}
_WORDS = {1: "int", 2: "bits", 3: "instant", 4: "ordinal"}


class File:
    """An open file. The bytes stay alive as long as the object does."""

    def __init__(self, source: bytes | bytearray | memoryview | mmap.mmap):
        self._source = source
        self._view = ffi.from_buffer("uint8_t[]", source)
        handle = ffi.new("ccf_file **")
        check(lib.ccf_open(self._view, len(source), handle))
        self._handle = ffi.gc(handle[0], lib.ccf_close)
        info = ffi.new("ccf_info *")
        check(lib.ccf_file_info(self._handle, info))
        self.rows, self.chunk_rows, self.chunks = info.rows, info.chunk_rows, info.chunks
        self.index_column = None if info.index_column < 0 else info.index_column
        self.version, self.file_bytes = info.version, info.file_bytes
        self.schema = json.loads(text(lib.ccf_file_schema, self._handle))
        self.columns = []
        for i in range(info.columns):
            column = ffi.new("ccf_column_info *")
            check(lib.ccf_file_column(self._handle, i, column))
            self.columns.append({
                "name": ffi.string(column.name).decode(), "word": _WORDS[column.word],
                "stored": np.dtype(_INTEGER[column.stored_type]),
                "value": np.dtype("f8" if column.value_type == 9 else "i8"),
                "grid": column.grid, "unit": column.unit,
            })
        self.names = [c["name"] for c in self.columns]
        self.metadata = {}
        for i in range(check(lib.ccf_file_metadata_count(self._handle))):
            entry = ffi.new("ccf_entry *")
            check(lib.ccf_file_metadata(self._handle, i, entry))
            self.metadata[ffi.string(entry.key).decode()] = bytes(ffi.buffer(entry.value, entry.length))

    @property
    def index_name(self) -> str | None:
        return None if self.index_column is None else self.names[self.index_column]

    def range_rows(self, start: int, stop: int) -> tuple[int, int]:
        first, rows = ffi.new("int64_t *"), ffi.new("int64_t *")
        check(lib.ccf_range_rows(self._handle, start, stop, first, rows))
        return first[0], rows[0]

    def read(self, columns=None, first_row: int = 0, rows: int | None = None, stored: bool = False, workers: int = 0,
             out: np.ndarray | None = None) -> dict[str, np.ndarray] | np.ndarray:
        """Rows [first_row, first_row + rows) of the named columns: the values, or the stored integers.

        Without `out` the result is a dict with one contiguous array a column. With `out`, a structured array with a field
        per wanted column (any field order, any layout), it is filled in place and returned."""
        wanted = self.names if columns is None else list(columns)
        by_name = {c["name"]: i for i, c in enumerate(self.columns)}
        unknown = [n for n in wanted if n not in by_name]
        if unknown:
            raise KeyError(f"no column {unknown[0]!r}")
        rows = (len(out) if out is not None else self.rows - first_row) if rows is None else rows
        keep = []

        def slot_of(name: str, dtype: np.dtype, offset: int, slot) -> None:
            slot.column, slot.type, slot.offset, slot.multiplier = by_name[name], _CTYPE[np.dtype(dtype)], offset, 1

        if out is None:
            arrays = {n: np.empty(rows, self.columns[by_name[n]]["stored" if stored else "value"]) for n in wanted}
            sinks, keep = ffi.new("ccf_sink[]", len(wanted)), [arrays]
            for k, name in enumerate(wanted):
                slots = ffi.new("ccf_slot[]", 1)
                slot_of(name, arrays[name].dtype, 0, slots[0])
                keep.append(slots)
                sinks[k].base = ffi.cast("uint8_t *", ffi.from_buffer(arrays[name])) if rows else ffi.NULL
                sinks[k].stride, sinks[k].slots, sinks[k].slot_count = arrays[name].itemsize, slots, 1
            result = arrays
        else:
            if out.dtype.names is None or len(out) < rows:
                raise ValueError("out must be a structured array of at least `rows` rows")
            sinks, slots = ffi.new("ccf_sink[]", 1), ffi.new("ccf_slot[]", len(wanted))
            for k, name in enumerate(wanted):
                field_dtype, offset = out.dtype.fields[name][:2]
                slot_of(name, field_dtype, offset, slots[k])
            keep.append(slots)
            sinks[0].base = ffi.cast("uint8_t *", ffi.from_buffer(out)) if rows else ffi.NULL
            sinks[0].stride, sinks[0].slots, sinks[0].slot_count = out.strides[0], slots, len(wanted)
            result = out
        item = ffi.new("ccf_read_item *")
        item.file, item.first_row, item.rows, item.sinks, item.sink_count = self._handle, first_row, rows, sinks, len(sinks)
        check(lib.ccf_read(item, 1, workers))
        return result

    def verify(self, workers: int = 0) -> None:
        check(lib.ccf_verify(self._handle, workers))


def open_file(path: str | Path) -> File:
    with open(path, "rb") as f:
        mapped = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) if Path(path).stat().st_size else b""
    return File(mapped)


def write(schema: dict | str, columns: dict[str, np.ndarray], chunk_rows: int = 0, metadata: dict[str, bytes] | None = None,
          workers: int = 0) -> bytes:
    """A whole table in one call; the library reads it back and compares it before returning."""
    schema_text = schema if isinstance(schema, str) else json.dumps(schema)
    raw = schema_text.encode()
    rows = len(next(iter(columns.values()))) if columns else 0
    keep, inputs = [], ffi.new("ccf_input[]", len(columns))
    for k, (name, array) in enumerate(columns.items()):
        array = np.asarray(array)
        keep.append(array)
        key = ffi.new("char[]", name.encode())
        keep.append(key)
        inputs[k].name, inputs[k].type = key, _CTYPE[array.dtype]
        inputs[k].data = ffi.from_buffer(array) if rows else ffi.NULL
        inputs[k].stride = array.strides[0] if rows else 0
    entries = ffi.new("ccf_entry[]", len(metadata or {}))
    for k, (key, value) in enumerate((metadata or {}).items()):
        name, blob = ffi.new("char[]", key.encode()), ffi.from_buffer("uint8_t[]", value)
        keep += [name, blob]
        entries[k].key, entries[k].value, entries[k].length = name, blob, len(value)
    out, size = ffi.new("uint8_t **"), ffi.new("int64_t *")
    check(lib.ccf_encode(raw, len(raw), inputs, len(columns), rows, chunk_rows, entries, len(metadata or {}), workers, out, size))
    try:
        return bytes(ffi.buffer(out[0], size[0]))
    finally:
        lib.ccf_free(out[0])


def vocabulary() -> dict:
    return json.loads(text(lib.ccf_vocabulary))


def normalize(schema: dict | str) -> dict:
    raw = (schema if isinstance(schema, str) else json.dumps(schema)).encode()
    return json.loads(text(lib.ccf_schema_normalize, raw, len(raw)))
