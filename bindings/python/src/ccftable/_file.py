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

_INTEGER = {1: "i1", 2: "u1", 3: "i2", 4: "u2", 5: "i4", 6: "u4", 7: "i8"}
_CTYPE = {np.dtype(name): code for code, name in {**_INTEGER, 9: "f8"}.items()}
_WORDS = {1: "int", 2: "bits", 3: "instant", 4: "ordinal"}
_UNITS = {1: "s", 2: "ms", 3: "us", 4: "ns"}

# Where a read puts its rows: one structured array, or contiguous arrays by column name.
Destination = np.ndarray | Mapping[str, np.ndarray]


def _ctype(dtype: np.dtype) -> int:
    dtype = np.dtype(dtype).newbyteorder("=")
    if dtype not in _CTYPE:
        raise TypeError(
            f"a column must be an integer array up to 64 bits (not uint64) or a float64 array, not {dtype}"
        )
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
        self.rows, self.chunk_rows, self.chunks = (
            info.rows,
            info.chunk_rows,
            info.chunks,
        )
        self.version, self.nbytes = info.version, info.file_bytes
        self.schema = json.loads(text(lib.ccf_file_schema, self._handle))
        self.columns = []
        for i in range(info.columns):
            column = ffi.new("ccf_column_info *")
            check(lib.ccf_file_column(self._handle, i, column))
            self.columns.append(
                {
                    "name": ffi.string(column.name).decode(),
                    "word": _WORDS[column.word],
                    "stored": np.dtype(_INTEGER[column.stored_type]),
                    "value": np.dtype("f8" if column.value_type == 9 else "i8"),
                    "grid": column.grid,
                    "unit": _UNITS.get(column.unit),
                }
            )
        self.names = [c["name"] for c in self.columns]
        self.index_name = (
            None if info.index_column < 0 else self.names[info.index_column]
        )
        first, last = ffi.new("int64_t *"), ffi.new("int64_t *")
        #: The first and the last value of the index column, from the file's index: nothing is decoded. None when the
        #: file has no index column or no rows.
        self.index_range = (
            (first[0], last[0])
            if check(lib.ccf_file_index_range(self._handle, first, last))
            else None
        )
        self.metadata = {}
        for i in range(check(lib.ccf_file_metadata_count(self._handle))):
            entry = ffi.new("ccf_entry *")
            check(lib.ccf_file_metadata(self._handle, i, entry))
            self.metadata[ffi.string(entry.key).decode()] = bytes(
                ffi.buffer(entry.value, entry.length)
            )

    def __repr__(self) -> str:
        return f"<ccftable.File {self.rows} rows, {len(self.names)} columns, {self.nbytes} bytes>"

    def __enter__(self) -> "File":
        return self

    def __exit__(self, *exception) -> None:
        self.close()

    def close(self) -> None:
        """Releases the file now: its handle and, for a file opened by path, its mapping (a mapped file cannot be replaced
        on Windows). What was read stays valid; using the file afterwards raises `ValueError`. Closing twice is fine.
        """
        handle, self._handle = self._handle, None
        if handle is not None:
            ffi.release(handle)
        self._view = None
        close = getattr(self._source, "close", None)
        if close is not None:
            try:
                close()
            except (
                BufferError
            ):  # a caller's own view of the bytes is alive: the mapping goes with the last of them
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

    def read(
        self,
        columns: Sequence[str] | None = None,
        start: int = 0,
        stop: int | None = None,
        *,
        stored: bool = False,
        out: Destination | None = None,
        workers: int | None = None,
    ):
        """Rows [start, stop) of the named columns (all by default): a dict of arrays, one contiguous array a column.

        The arrays hold the values (`float64` for a `bits` column or an int column with a grid), or the stored integers
        with `stored=True`. With `out`, the rows are written into it and it is returned: either a structured array with a
        field for every wanted column (any order, any layout, any integer or float64 field types), or a dict of
        contiguous arrays by column name (slices of larger arrays, say), whose columns are then the ones to read unless
        `columns` says otherwise. `workers` is the number of threads; the default is the number of cores, at most 8.
        """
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

    def __init__(
        self,
        file: File,
        columns=None,
        start: int = 0,
        stop: int | None = None,
        stored: bool = False,
        out: Destination | None = None,
    ):
        self.file, self.columns, self.start, self.stop, self.stored, self.out = (
            file,
            columns,
            start,
            stop,
            stored,
            out,
        )


def _wanted(request: Request) -> list[str]:
    """The columns a request reads, checked against the file."""
    out = request.out
    if request.columns is not None:
        names = list(request.columns)
    else:
        names = list(out) if isinstance(out, Mapping) else request.file.names
    for name in names:
        if name not in request.file.names:
            raise KeyError(f"no column {name!r}")
    return names


def _rows_of(request: Request) -> tuple[int, int]:
    """The first row and the number of rows a request reads."""
    start = request.start or 0
    stop = (
        request.file.rows
        if request.stop is None
        else min(request.stop, request.file.rows)
    )
    return start, max(0, stop - start)


def _arrays_sinks(request: Request, names: list[str], rows: int):
    """One contiguous destination array a column: the caller's (`out` a dict) or new ones; returns the C sinks and what
    must stay alive while the library writes into them."""
    file, given = request.file, request.out or {}
    dtype_of = "stored" if request.stored else "value"
    arrays = {}
    for name in names:
        array = (
            given[name]
            if name in given
            else np.empty(rows, file.columns[file.names.index(name)][dtype_of])
        )
        if array.ndim != 1 or len(array) < rows or not array.flags.c_contiguous:
            raise ValueError(
                f"out[{name!r}] must be a contiguous one-dimensional array of at least {rows} rows"
            )
        arrays[name] = array
    sinks, keep = ffi.new("ccf_sink[]", len(names)), []
    for sink, name in zip(sinks, names):
        array = arrays[name]
        slot = ffi.new("ccf_slot[]", 1)
        slot[0].column, slot[0].type = file.names.index(name), _ctype(array.dtype)
        slot[0].offset, slot[0].multiplier = 0, 1
        sink.base = ffi.cast("uint8_t *", ffi.from_buffer(array)) if rows else ffi.NULL
        sink.stride, sink.slots, sink.slot_count = max(array.itemsize, 1), slot, 1
        keep.append(slot)
    return sinks, arrays, [sinks, keep, arrays]


def _record_sink(request: Request, names: list[str], rows: int):
    """One sink that fills a field of a structured array for every wanted column."""
    out = request.out
    if out.dtype.names is None or len(out) < rows:
        raise ValueError(
            "out must be a structured array of at least as many rows as are read"
        )
    slots, sinks = ffi.new("ccf_slot[]", len(names)), ffi.new("ccf_sink[]", 1)
    for slot, name in zip(slots, names):
        field_dtype, offset = out.dtype.fields[name][:2]
        slot.column, slot.type = request.file.names.index(name), _ctype(field_dtype)
        slot.offset, slot.multiplier = offset, 1
    sinks[0].base = ffi.cast("uint8_t *", ffi.from_buffer(out)) if rows else ffi.NULL
    sinks[0].stride, sinks[0].slots, sinks[0].slot_count = (
        max(out.strides[0], 1),
        slots,
        len(names),
    )
    return sinks, out, [sinks, slots, out]


def read_many(
    requests: Iterable[Request | File], workers: int | None = None
) -> Reading:
    """Reads several files in one call: one pool of threads decodes the chunks of all of them, so a month a file
    and a hundred files cost one start-up. The results come in the order of the requests.
    """
    requests = [Request(r) if isinstance(r, File) else r for r in requests]
    items, results, keep = ffi.new("ccf_read_item[]", len(requests)), [], []
    for item, request in zip(items, requests):
        names, (start, rows) = _wanted(request), _rows_of(request)
        make = _record_sink if isinstance(request.out, np.ndarray) else _arrays_sinks
        sinks, result, alive = make(request, names, rows)
        results.append(result)
        keep.append(alive)
        item.file, item.first_row, item.rows = request.file._live(), start, rows
        item.sinks, item.sink_count = sinks, len(sinks)
    chunks = check(lib.ccf_read(items, len(requests), workers or 0))
    return Reading(results, chunks)


def open_file(path: str | os.PathLike) -> File:
    """Maps a file; nothing is decoded until a read."""
    with open(path, "rb") as f:
        size = os.fstat(f.fileno()).st_size
        return File(mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) if size else b"")


def read(
    path: str | os.PathLike,
    columns: Sequence[str] | None = None,
    start: int = 0,
    stop: int | None = None,
    **options,
):
    """`open(path).read(...)`."""
    return open_file(path).read(columns, start, stop, **options)


def dumps(
    schema: Mapping | str,
    columns: Mapping[str, np.ndarray],
    *,
    chunk_rows: int = 0,
    metadata: Mapping[str, bytes] | None = None,
    workers: int | None = None,
) -> bytes:
    """A whole table as the bytes of a file. An integer array holds stored integers and a `float64` array holds values;
    the library decodes what it wrote and compares it with the input before it returns, so a table that is not exactly
    representable by its schema raises `DataError` instead of being stored altered."""
    raw = (schema if isinstance(schema, str) else json.dumps(schema)).encode()
    arrays = {
        name: np.ascontiguousarray(a.view("i8") if a.dtype.kind == "M" else a)
        for name, a in columns.items()
    }
    rows = len(next(iter(arrays.values()))) if arrays else 0
    for name, array in arrays.items():
        # The library is told one row count: a shorter column would be read past its end.
        if array.ndim != 1 or len(array) != rows:
            raise ArgumentError(
                f"column {name!r} holds {array.shape} values against {rows} rows in the first column"
            )
    keep, inputs = [], ffi.new("ccf_input[]", len(arrays))
    for k, (name, array) in enumerate(arrays.items()):
        key = ffi.new("char[]", name.encode())
        keep += [array, key]
        inputs[k].name, inputs[k].type = key, _ctype(array.dtype)
        inputs[k].data = ffi.from_buffer(array) if rows else ffi.NULL
        inputs[k].stride = array.itemsize if rows else 0
    entries = ffi.new("ccf_entry[]", len(metadata or {}))
    for k, (key, value) in enumerate((metadata or {}).items()):
        name, blob = ffi.new("char[]", key.encode()), ffi.from_buffer(
            "uint8_t[]", value
        )
        keep += [name, blob]
        entries[k].key, entries[k].value, entries[k].length = name, blob, len(value)
    out, size = ffi.new("uint8_t **"), ffi.new("int64_t *")
    check(
        lib.ccf_encode(
            raw,
            len(raw),
            inputs,
            len(arrays),
            rows,
            chunk_rows,
            entries,
            len(metadata or {}),
            workers or 0,
            out,
            size,
        )
    )
    try:
        return bytes(ffi.buffer(out[0], size[0]))
    finally:
        lib.ccf_free(out[0])


def write(
    path: str | os.PathLike,
    schema: Mapping | str,
    columns: Mapping[str, np.ndarray],
    **options,
) -> int:
    """`dumps` into a file, atomically: the file is complete or absent, never partial. Returns its size."""
    data = dumps(schema, columns, **options)
    path = Path(path)
    descriptor, temporary = tempfile.mkstemp(
        dir=path.parent, prefix=path.name + ".", suffix=".tmp"
    )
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


def isa() -> str:
    """The newest instruction set the decode loops run on: "baseline", "v3" (x86-64-v3) or "v4" (AVX-512; only the
    byte-plane pass has a v4 copy, the rest runs v3). The environment variable `CCF_ISA=baseline|v3|v4` caps the choice;
    every copy gives the same bits."""
    return ffi.string(lib.ccf_isa()).decode()
