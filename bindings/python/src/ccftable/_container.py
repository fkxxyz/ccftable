"""Containers: many files in one, each in a numbered slot (spec/container.md).

A `Container` reads one; `create_container` and `put_segment` write one. The writer works on the path and needs one writer
at a time, which the application provides (a lock): the format has none.
"""

from __future__ import annotations

import mmap
import os
import tempfile
from pathlib import Path
from typing import Iterable, NamedTuple

from ._file import File
from ._native import ArgumentError, FormatError, check, ffi, lib


_STATES = {lib.CCF_SLOT_EMPTY: "empty", lib.CCF_SLOT_FILLED: "filled", lib.CCF_SLOT_ABSENT: "absent"}


class ContainerReport(NamedTuple):
    """What `Container.verify` found: the slots holding a segment (each verified as a file), the segments no slot names
    (replaced, or never committed) with their bytes, and the bytes after the last complete segment (an unfinished
    append)."""

    filled: int
    dead: int
    dead_bytes: int
    tail_bytes: int


class Container:
    """An open container. The bytes stay alive as long as the object does; any number of threads may read it.

    A slot is a number from 0 to `slots - 1`; what it stands for is the application's. The container is read as it was
    when it was opened: a segment put since is absent until it is opened again.
    """

    def __init__(self, source: bytes | bytearray | memoryview | mmap.mmap, path: str | os.PathLike | None = None):
        self._source = source
        self._path = None if path is None else Path(path)
        self._view = ffi.from_buffer("uint8_t[]", source)
        #: The number of slots; a container whose header is refused raises `FormatError` here.
        self.slots = check(lib.ccf_container_slots(self._view, len(source)))
        self.nbytes = len(source)

    def __repr__(self) -> str:
        return f"<ccftable.Container {self.slots} slots, {self.nbytes} bytes>"

    def __enter__(self) -> "Container":
        return self

    def __exit__(self, *exception) -> None:
        self.close()

    def close(self) -> None:
        """Releases the container now, and its mapping when it was opened by path. A file opened from a slot keeps the
        mapping alive until it is closed; closing twice is fine."""
        self._view = None
        close = getattr(self._source, "close", None)
        if close is not None:
            try:
                close()
            except BufferError:  # a file opened from a slot is alive: the mapping goes with the last of them
                pass

    def _live(self):
        if self._view is None:
            raise ValueError("the container is closed")
        return self._view

    def _slot(self, slot: int) -> tuple[int, int, int]:
        offset, length = ffi.new("uint64_t *"), ffi.new("uint32_t *")
        state = check(lib.ccf_container_slot(self._live(), self.nbytes, slot, offset, length))
        return state, offset[0], length[0]

    def state(self, slot: int) -> str:
        """"empty", "filled", or "absent": the slot names a segment that ends beyond the bytes this container was opened
        on, so it was put after. A slot the format refuses raises `FormatError` naming it."""
        return _STATES[self._slot(slot)[0]]

    def segment(self, slot: int) -> memoryview | None:
        """The bytes of the file in `slot`, without copying, or None when the slot is empty or its segment was put after
        this container was opened. A slot the format refuses raises `FormatError` naming it; the others stay readable."""
        state, offset, length = self._slot(slot)
        if state != lib.CCF_SLOT_FILLED:
            return None
        return memoryview(self._source)[offset : offset + length]

    def open(self, slot: int) -> File | None:
        """The file in `slot` as a `File` that reads the container's bytes in place, or None as for `segment`."""
        segment = self.segment(slot)
        return None if segment is None else File(segment)

    def filled(self) -> list[int]:
        """The slots that hold a segment, in order."""
        return [k for k in range(self.slots) if self._slot(k)[0] == lib.CCF_SLOT_FILLED]

    def verify(self, workers: int | None = None) -> ContainerReport:
        """Checks every slot, the walk of the segments and every live segment as a file; raises a `CcfError` on the first
        problem, naming the slot. When it refuses and the file has changed length since it was opened (a writer committed
        meanwhile), it looks once more at the file as it is now."""
        try:
            return self._verify(workers)
        except FormatError:
            if self._path is None or os.path.getsize(self._path) == self.nbytes:
                raise
        with open_container(self._path) as again:
            return again._verify(workers)

    def _verify(self, workers: int | None) -> ContainerReport:
        report = ffi.new("ccf_container_report *")
        check(lib.ccf_container_verify(self._live(), self.nbytes, workers or 0, report))
        return ContainerReport(report.filled, report.dead, report.dead_bytes, report.tail_bytes)


def _map(f) -> mmap.mmap | bytes:
    return mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) if os.fstat(f.fileno()).st_size else b""


def open_container(path: str | os.PathLike) -> Container:
    """Maps a container; nothing is read until a slot is."""
    with open(path, "rb") as f:
        return Container(_map(f), path)


def _fsync_directory(directory: Path) -> None:
    if os.name != "posix":
        return
    descriptor = os.open(directory, os.O_RDONLY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def _head(slots: int) -> bytes:
    """The header and `slots` empty slots (1 to 65,536); `ArgumentError` outside that."""
    need = check(lib.ccf_container_create(slots, ffi.NULL, 0))
    head = ffi.new("uint8_t[]", need)
    check(lib.ccf_container_create(slots, head, need))
    return bytes(ffi.buffer(head))


def create_container(path: str | os.PathLike, slots: int) -> None:
    """A new container of `slots` empty slots (1 to 65,536), atomically: it is complete or absent. Raises
    `FileExistsError` when there is a file at `path`."""
    head = _head(slots)
    path = Path(path)
    if path.exists():
        raise FileExistsError(f"{path} exists")
    descriptor, temporary = tempfile.mkstemp(dir=path.parent, prefix=path.name + ".", suffix=".tmp")
    try:
        with os.fdopen(descriptor, "wb") as f:
            f.write(head)
            f.flush()
            os.fsync(f.fileno())
        os.replace(temporary, path)
    except BaseException:
        os.unlink(temporary)
        raise
    _fsync_directory(path.parent)


def write_container(
    path: str | os.PathLike,
    slots: int,
    segments: Iterable[tuple[int, bytes | bytearray | memoryview]],
) -> None:
    """Writes a whole container of `slots` slots holding `segments`, an iterable of `(slot, file bytes)`, with one flush
    instead of the two a segment of `put_segment` costs. The segments are taken one at a time and written as they come, so
    a generator that reads each from disk keeps one in memory.

    The container is written to a temporary name beside `path` and renamed over it when it is complete and durable: it
    appears whole or not at all, and a container already at `path` is replaced (a reader that has it open keeps the old
    file). Any refusal (`ArgumentError` for a slot named twice, outside the table or an empty segment, `FormatError` for
    a segment that is not a file) or error of the iterable removes the temporary and leaves `path` as it was. The result
    has no dead segment and no tail; the same segments put one by one in the same order give the same bytes.
    """
    head = bytearray(_head(slots))
    path = Path(path)
    descriptor, temporary = tempfile.mkstemp(dir=path.parent, prefix=path.name + ".", suffix=".tmp")
    try:
        with os.fdopen(descriptor, "wb") as f:
            f.write(head)
            named, end, put = set(), 0, ffi.new("ccf_container_put *")
            for slot, data in segments:
                segment = ffi.from_buffer("uint8_t[]", data)
                check(lib.ccf_container_plan_add(slots, slot, end, segment, len(segment), put))
                if slot in named:
                    raise ArgumentError(f"slot {slot} is named twice")
                named.add(slot)
                f.write(bytes(put.offset - put.cut))
                f.write(data)
                head[put.slot_at : put.slot_at + 16] = ffi.buffer(put.slot)
                end = put.offset + len(segment)
            f.seek(0)
            f.write(head)
            f.flush()
            os.fsync(f.fileno())
        os.replace(temporary, path)
    except BaseException:
        os.unlink(temporary)
        raise
    _fsync_directory(path.parent)


def put_segment(path: str | os.PathLike, slot: int, data: bytes | bytearray | memoryview) -> None:
    """Puts the file `data` (the bytes `dumps` returns, or a `.ccf` file's) in `slot` of the container at `path`, in the
    order the spec gives: an unfinished append is cut, the segment is appended and made durable, then the slot is
    written in place and made durable. A segment already in the slot is replaced; its bytes stay, dead, until the
    container is rewritten.

    The caller guarantees that no other process writes the container meanwhile; readers may read throughout. Refuses
    (`FormatError`) a segment that is not a file, and a container damaged outside `slot` (put a segment in the damaged
    slot first); `ArgumentError` for a slot the container does not have or an empty segment.
    """
    segment = ffi.from_buffer("uint8_t[]", data)
    with open(path, "r+b") as f:
        mapping, view, put = _map(f), None, ffi.new("ccf_container_put *")
        try:
            view = ffi.from_buffer("uint8_t[]", mapping)
            check(lib.ccf_container_plan_put(view, len(mapping), slot, segment, len(data), put))
        finally:
            view = None  # the mapping cannot be closed while a pointer into it lives
            getattr(mapping, "close", lambda: None)()
        f.truncate(put.cut)
        f.seek(put.cut)
        f.write(bytes(put.offset - put.cut))
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
        f.seek(put.slot_at)
        f.write(bytes(ffi.buffer(put.slot)))
        f.flush()
        os.fsync(f.fileno())
