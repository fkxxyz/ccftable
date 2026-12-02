"""Open, read, write: the thin typed surface over the C library."""

from __future__ import annotations

import json
import mmap
import os
import tempfile
from pathlib import Path
from typing import Iterable, Mapping, Sequence

import numpy as np

from ._native import ArgumentError, check, ffi, lib, text

_INTEGER = {1: "i1", 2: "u1", 3: "i2", 4: "u2", 5: "i4", 6: "u4", 7: "i8", 8: "u8"}
_CTYPE = {np.dtype("i1"): 1, np.dtype("u1"): 2, np.dtype("i2"): 3, np.dtype("u2"): 4, np.dtype("i4"): 5,
          np.dtype("u4"): 6, np.dtype("i8"): 7, np.dtype("u8"): 8, np.dtype("f8"): 9}
_WORDS = {1: "int", 2: "bits", 3: "instant", 4: "ordinal"}
_UNITS = {1: "s", 2: "ms", 3: "us", 4: "ns"}


def _ctype(dtype: np.dtype) -> int:
    dtype = np.dtype(dtype).newbyteorder("=")
    if dtype not in _CTYPE:
        raise TypeError(f"a column must be an integer or float64 array, not {dtype}")
    return _CTYPE[dtype]


class File:
    """An open file. The bytes stay alive as long as the object does; any number of threads may read it."""

    def __init__(self, source: bytes | bytearray | memoryview | mmap.mmap):
        self._source = source
        self._view = ffi.from_buffer("uint8_t[]", source)
        handle = ffi.new("ccf_file **")
        check(lib.ccf_open(self._view, len(source), handle))
        self._handle = ffi.gc(handle[0], lib.ccf_close)
        info = ffi.new("ccf_info *")
        check(lib.ccf_file_info(self._handle, info))
        self.rows, self.chunk_rows, self.chunks = info.rows, info.chunk_rows, info.chunks
        self.version, self.nbytes = info.version, info.file_bytes
        self.schema = json.loads(text(lib.ccf_file_schema, self._handle))
        self.columns = []
        for i in range(info.columns):
            column = ffi.new("ccf_column_info *")
            check(lib.ccf_file_column(self._handle, i, column))
            self.columns.append({
                "name": ffi.string(column.name).decode(), "word": _WORDS[column.word],
                "stored": np.dtype(_INTEGER[column.stored_type]),
                "value": np.dtype("f8" if column.value_type == 9 else "i8"),
                "grid": column.grid, "unit": _UNITS.get(column.unit),
            })
        self.names = [c["name"] for c in self.columns]
        self.index_name = None if info.index_column < 0 else self.names[info.index_column]
        first, last = ffi.new("int64_t *"), ffi.new("int64_t *")
        #: The first and the last value of the index column, from the file's index: nothing is decoded. None when the
        #: file has no index column or no rows.
        self.index_range = (first[0], last[0]) if check(lib.ccf_file_index_range(self._handle, first, last)) else None
        self.metadata = {}
        for i in range(check(lib.ccf_file_metadata_count(self._handle))):
            entry = ffi.new("ccf_entry *")
            check(lib.ccf_file_metadata(self._handle, i, entry))
            self.metadata[ffi.string(entry.key).decode()] = bytes(ffi.buffer(entry.value, entry.length))

    def __repr__(self) -> str:
        return f"<ccftable.File {self.rows} rows, {len(self.names)} columns, {self.nbytes} bytes>"

    def __enter__(self) -> "File":
        return self

    def __exit__(self, *exception) -> None:
        self.close()

    def close(self) -> None:
        """Releases the file now: its handle and, for a file opened by path, its mapping (a mapped file cannot be replaced
        on Windows). What was read stays valid; using the file afterwards raises `ValueError`. Closing twice is fine."""
        handle, self._handle = self._handle, None
        if handle is not None:
            ffi.release(handle)
        self._view = None
        close = getattr(self._source, "close", None)
        if close is not None:
            try:
                close()
            except BufferError:  # a caller's own view of the bytes is alive: the mapping goes with the last of them
                pass

    def _live(self):
        if self._handle is None:
            raise ValueError("the file is closed")
        return self._handle

    def range_rows(self, start: int, stop: int) -> tuple[int, int]:
        """The rows `(first, stop)` whose index values are in [start, stop), in the index column's own unit."""
        first, rows = ffi.new("int64_t *"), ffi.new("int64_t *")
        check(lib.ccf_range_rows(self._live(), start, stop, first, rows))
        return first[0], first[0] + rows[0]

    def read(self, columns: Sequence[str] | None = None, start: int = 0, stop: int | None = None, *,
             stored: bool = False, out: np.ndarray | None = None, workers: int | None = None):
        """Rows [start, stop) of the named columns (all by default): a dict of arrays, one contiguous array a column.

        The arrays hold the values (`float64` for a `bits` column or an int column with a grid), or the stored integers
        with `stored=True`. With `out`, the rows are written into it and it is returned: either a structured array with a
        field for every wanted column (any order, any layout, any integer or float64 field types), or a dict of
        contiguous arrays by column name (slices of larger arrays, say), whose columns are then the ones to read unless
        `columns` says otherwise. `workers` is the number of threads; the default is the number of cores, at most 8."""
        return read_many([Request(self, columns, start, stop, stored, out)], workers)[0]

    def verify(self, workers: int | None = None) -> None:
        """Decodes every frame and checks every chunk; raises a `CcfError` on the first problem."""
        check(lib.ccf_verify(self._live(), workers or 0))


class Reading(list):
    """What `read_many` returns: the results in the order of the requests, and `chunks`, the number of chunks decoded to
    produce them (a chunk is decoded once for each request that wants a row of it)."""

    def __init__(self, results, chunks: int):
        super().__init__(results)
        self.chunks = chunks


class Request:
    """One read of `read_many`: the arguments of `File.read` for one file."""

    def __init__(self, file: File, columns=None, start: int = 0, stop: int | None = None, stored: bool = False,
                 out: np.ndarray | None = None):
        self.file, self.columns, self.start, self.stop, self.stored, self.out = file, columns, start, stop, stored, out


def read_many(requests: Iterable[Request | File], workers: int | None = None) -> Reading:
    """Reads several files in one call: one pool of threads decodes the chunks of all of them, so a month a file
    and a hundred files cost one start-up. The results come in the order of the requests."""
    requests = [Request(r) if isinstance(r, File) else r for r in requests]
    items, results, keep = ffi.new("ccf_read_item[]", len(requests)), [], []
    for item, request in zip(items, requests):
        file = request.file
        out = request.out
        if request.columns is not None:
            wanted = list(request.columns)
        else:
            wanted = list(out) if isinstance(out, Mapping) else file.names
        by_name = {c["name"]: i for i, c in enumerate(file.columns)}
        for name in wanted:
            if name not in by_name:
                raise KeyError(f"no column {name!r}")
        start = request.start or 0
        stop = file.rows if request.stop is None else min(request.stop, file.rows)
        rows = max(0, stop - start)
        if out is None or isinstance(out, Mapping):
            given = out or {}
            arrays = {n: given[n] if n in given else np.empty(rows, file.columns[by_name[n]]["stored" if request.stored else "value"]) for n in wanted}
            for n in wanted:
                if arrays[n].ndim != 1 or len(arrays[n]) < rows or not arrays[n].flags.c_contiguous:
                    raise ValueError(f"out[{n!r}] must be a contiguous one-dimensional array of at least {rows} rows")
            sinks, slots = ffi.new("ccf_sink[]", len(wanted)), []
            for k, name in enumerate(wanted):
                one = ffi.new("ccf_slot[]", 1)
                one[0].column, one[0].type, one[0].offset, one[0].multiplier = by_name[name], _ctype(arrays[name].dtype), 0, 1
                slots.append(one)
                sinks[k].base = ffi.cast("uint8_t *", ffi.from_buffer(arrays[name])) if rows else ffi.NULL
                sinks[k].stride, sinks[k].slots, sinks[k].slot_count = max(arrays[name].itemsize, 1), one, 1
            keep += [sinks, slots, arrays]
            results.append(arrays)
        else:
            if out.dtype.names is None or len(out) < rows:
                raise ValueError("out must be a structured array of at least as many rows as are read")
            sinks, slots = ffi.new("ccf_sink[]", 1), ffi.new("ccf_slot[]", len(wanted))
            for k, name in enumerate(wanted):
                field_dtype, offset = out.dtype.fields[name][:2]
                slots[k].column, slots[k].type, slots[k].offset, slots[k].multiplier = by_name[name], _ctype(field_dtype), offset, 1
            sinks[0].base = ffi.cast("uint8_t *", ffi.from_buffer(out)) if rows else ffi.NULL
            sinks[0].stride, sinks[0].slots, sinks[0].slot_count = max(out.strides[0], 1), slots, len(wanted)
            keep += [sinks, slots, out]
            results.append(out)
        item.file, item.first_row, item.rows, item.sinks, item.sink_count = file._live(), start, rows, sinks, len(sinks)
    chunks = check(lib.ccf_read(items, len(requests), workers or 0))
    return Reading(results, chunks)


def open_file(path: str | os.PathLike) -> File:
    """Maps a file; nothing is decoded until a read."""
    with open(path, "rb") as f:
        size = os.fstat(f.fileno()).st_size
        return File(mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) if size else b"")


def read(path: str | os.PathLike, columns: Sequence[str] | None = None, start: int = 0, stop: int | None = None, **options):
    """`open(path).read(...)`."""
    return open_file(path).read(columns, start, stop, **options)


def dumps(schema: Mapping | str, columns: Mapping[str, np.ndarray], *, chunk_rows: int = 0,
          metadata: Mapping[str, bytes] | None = None, workers: int | None = None) -> bytes:
    """A whole table as the bytes of a file. An integer array holds stored integers and a `float64` array holds values;
    the library decodes what it wrote and compares it with the input before it returns, so a table that is not exactly
    representable by its schema raises `DataError` instead of being stored altered."""
    raw = (schema if isinstance(schema, str) else json.dumps(schema)).encode()
    arrays = {name: np.ascontiguousarray(a.view("i8") if a.dtype.kind == "M" else a) for name, a in columns.items()}
    rows = len(next(iter(arrays.values()))) if arrays else 0
    for name, array in arrays.items():
        # The library is told one row count: a shorter column would be read past its end.
        if array.ndim != 1 or len(array) != rows:
            raise ArgumentError(f"column {name!r} holds {array.shape} values against {rows} rows in the first column")
    keep, inputs = [], ffi.new("ccf_input[]", len(arrays))
    for k, (name, array) in enumerate(arrays.items()):
        key = ffi.new("char[]", name.encode())
        keep += [array, key]
        inputs[k].name, inputs[k].type = key, _ctype(array.dtype)
        inputs[k].data = ffi.from_buffer(array) if rows else ffi.NULL
        inputs[k].stride = array.itemsize if rows else 0
    entries = ffi.new("ccf_entry[]", len(metadata or {}))
    for k, (key, value) in enumerate((metadata or {}).items()):
        name, blob = ffi.new("char[]", key.encode()), ffi.from_buffer("uint8_t[]", value)
        keep += [name, blob]
        entries[k].key, entries[k].value, entries[k].length = name, blob, len(value)
    out, size = ffi.new("uint8_t **"), ffi.new("int64_t *")
    check(lib.ccf_encode(raw, len(raw), inputs, len(arrays), rows, chunk_rows, entries, len(metadata or {}), workers or 0,
                         out, size))
    try:
        return bytes(ffi.buffer(out[0], size[0]))
    finally:
        lib.ccf_free(out[0])


def write(path: str | os.PathLike, schema: Mapping | str, columns: Mapping[str, np.ndarray], **options) -> int:
    """`dumps` into a file, atomically: the file is complete or absent, never partial. Returns its size."""
    data = dumps(schema, columns, **options)
    path = Path(path)
    descriptor, temporary = tempfile.mkstemp(dir=path.parent, prefix=path.name + ".", suffix=".tmp")
    try:
        with os.fdopen(descriptor, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(temporary, path)
    except BaseException:
        os.unlink(temporary)
        raise
    return len(data)


def vocabulary() -> dict:
    """Every word of the schema language with its parameters, ranges, defaults and rules: the text of `spec/vocabulary.md`."""
    return json.loads(text(lib.ccf_vocabulary))


def normalize(schema: Mapping | str) -> dict:
    """The canonical form of a valid schema (defaults omitted); raises `SchemaError` when it is not valid."""
    raw = (schema if isinstance(schema, str) else json.dumps(schema)).encode()
    return json.loads(text(lib.ccf_schema_normalize, raw, len(raw)))
