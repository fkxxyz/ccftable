"""Containers (spec/container.md) through the Python binding: the writer, the reader, and the negative corpus.

The negative corpus is the case list of tools/second_reader/mutations_container.py, run against the library here and
against the second reader by that script: one list, two implementations.
"""

from __future__ import annotations

import os
import sys
from pathlib import Path

import numpy as np
import pytest

ROOT = Path(__file__).resolve().parents[3]
CORPUS = ROOT / "spec" / "conformance"
sys.path.insert(0, str(ROOT / "tools" / "second_reader"))

import ccftable  # noqa: E402
import mutations_container as negative  # noqa: E402
from ccftable._native import check, ffi, lib  # noqa: E402


def corpus(name: str) -> bytes:
    return (CORPUS / f"{name}.ccf").read_bytes()


class Library:
    """The library behind the interface `mutations_container.check` expects."""

    cls = staticmethod(lambda e: type(e).__name__.removesuffix("Error").lower())
    open = staticmethod(ccftable.Container)
    slot = staticmethod(lambda c, k: c.state(k))
    segment = staticmethod(lambda c, k: c.open(k))
    verify = staticmethod(lambda c: c.verify()._asdict())

    @staticmethod
    def plan_put(c, k, segment):
        put = ffi.new("ccf_container_put *")
        check(lib.ccf_container_plan_put(c._view, c.nbytes, k, ffi.from_buffer("uint8_t[]", segment), len(segment), put))
        return {"cut": put.cut, "offset": put.offset, "slot_at": put.slot_at, "slot": bytes(ffi.buffer(put.slot))}


@pytest.mark.parametrize("case", negative.CASES, ids=[c.name for c in negative.CASES])
def test_negative_corpus(case):
    assert negative.check(case, Library) == []


def test_put_and_read_back(tmp_path):
    path = tmp_path / "hours.ccfc"
    ccftable.create_container(path, 24)
    for slot, name in {0: "bars-contiguous", 5: "metadata", 23: "tans-book"}.items():
        ccftable.put_segment(path, slot, corpus(name))
    with ccftable.open_container(path) as container:
        assert container.slots == 24
        assert container.filled() == [0, 5, 23]
        assert container.state(1) == "empty" and container.segment(1) is None and container.open(1) is None
        assert container.verify() == ccftable.ContainerReport(3, 0, 0, 0)
        assert bytes(container.segment(5)) == corpus("metadata")  # the file's bytes, unchanged
        with container.open(0) as file:
            expected = ccftable.File(corpus("bars-contiguous")).read()
            got = file.read()
            assert all(np.array_equal(got[n], expected[n]) for n in expected)


def test_replace_cut_and_dead(tmp_path):
    path = tmp_path / "c.ccfc"
    ccftable.create_container(path, 4)
    ccftable.put_segment(path, 1, corpus("bars-chunks"))
    ccftable.put_segment(path, 1, corpus("metadata"))  # replaces: the old bytes stay, dead
    with ccftable.open_container(path) as container:
        assert container.verify() == ccftable.ContainerReport(1, 1, len(corpus("bars-chunks")), 0)
        assert bytes(container.segment(1)) == corpus("metadata")
    with open(path, "ab") as f:  # a writer that died in the middle of an append
        f.write(b"\0" * 5 + corpus("anchors")[:100])
    with ccftable.open_container(path) as container:
        assert container.verify().tail_bytes == 105
    ccftable.put_segment(path, 2, corpus("empty"))  # cuts the unfinished append
    with ccftable.open_container(path) as container:
        assert container.verify() == ccftable.ContainerReport(2, 1, len(corpus("bars-chunks")), 0)


def test_reader_sees_the_container_as_it_was_and_verify_looks_again(tmp_path):
    path = tmp_path / "c.ccfc"
    ccftable.create_container(path, 3)
    ccftable.put_segment(path, 0, corpus("metadata"))
    with ccftable.open_container(path) as old:
        ccftable.put_segment(path, 1, corpus("bars-gaps"))
        assert old.state(1) == "absent" and old.segment(1) is None
        assert old.verify().filled == 2  # refused on the old length, then verified on the new one
        with ccftable.open_container(path) as new:
            assert new.state(1) == "filled"
    with ccftable.Container(path.read_bytes()[:-1]) as cut:  # no path to look at again: the refusal stands
        with pytest.raises(ccftable.FormatError, match="slot 1"):
            cut.verify()


def test_a_file_outlives_its_container_handle(tmp_path):
    path = tmp_path / "c.ccfc"
    ccftable.create_container(path, 2)
    ccftable.put_segment(path, 0, corpus("metadata"))
    container = ccftable.open_container(path)
    file = container.open(0)
    container.close()  # the mapping stays until the file lets go
    assert file.rows == ccftable.File(corpus("metadata")).rows and len(file.read()) == len(file.names)
    file.close()
    container.close()


def test_writer_refusals(tmp_path):
    path = tmp_path / "c.ccfc"
    ccftable.create_container(path, 2)
    before = path.read_bytes()
    with pytest.raises(FileExistsError):
        ccftable.create_container(path, 2)
    with pytest.raises(ccftable.ArgumentError):
        ccftable.create_container(tmp_path / "none.ccfc", 0)
    with pytest.raises(ccftable.ArgumentError):
        ccftable.put_segment(path, 2, corpus("metadata"))
    with pytest.raises(ccftable.ArgumentError):
        ccftable.put_segment(path, 0, b"")
    with pytest.raises(ccftable.FormatError):
        ccftable.put_segment(path, 0, b"not a file")
    assert path.read_bytes() == before  # no refusal changed the file


# --- the whole write (spec/container.md "Writing", the paragraph on a container written whole) ---------------------------

SEGMENTS = [(5, "metadata"), (0, "bars-contiguous"), (23, "tans-book"), (7, "bars-chunks"), (1, "empty")]


def leftovers(directory: Path, *kept: str) -> list[str]:
    return sorted(p.name for p in directory.iterdir() if p.name not in kept)


def test_write_container_is_put_one_by_one_with_one_fsync(tmp_path, monkeypatch):
    whole, one_by_one = tmp_path / "whole.ccfc", tmp_path / "puts.ccfc"
    flushes, fsync = [], os.fsync
    monkeypatch.setattr(os, "fsync", lambda fd: (flushes.append(fd), fsync(fd)))
    ccftable.write_container(whole, 24, [(slot, corpus(name)) for slot, name in SEGMENTS])
    assert len(flushes) == (2 if os.name == "posix" else 1)  # the file once, then its directory where a directory can be flushed
    monkeypatch.undo()
    ccftable.create_container(one_by_one, 24)
    for slot, name in SEGMENTS:
        ccftable.put_segment(one_by_one, slot, corpus(name))
    assert whole.read_bytes() == one_by_one.read_bytes()  # the same bytes, so the same layout
    with ccftable.open_container(whole) as container:
        assert container.verify() == ccftable.ContainerReport(len(SEGMENTS), 0, 0, 0)
    second = negative.second.Container(whole.read_bytes())  # the second reader, written from the spec alone
    assert second.verify() == {"filled": len(SEGMENTS), "dead": 0, "dead_bytes": 0, "tail_bytes": 0}
    assert leftovers(tmp_path, "whole.ccfc", "puts.ccfc") == []


def test_frozen_containers_without_dead_bytes_are_rebuilt_identically(tmp_path):
    rebuilt = 0
    for path in sorted((CORPUS / "container").glob("*.ccfc")):
        with ccftable.Container(path.read_bytes()) as old:
            if any(old.state(k) == "absent" for k in range(old.slots)):
                continue
            report = old.verify()
            if report.dead or report.tail_bytes:
                continue
            order = sorted(old.filled(), key=lambda k: old._slot(k)[1])  # the order they lie in the file
            segments = [(k, bytes(old.segment(k))) for k in order]
            target = tmp_path / path.name
            ccftable.write_container(target, old.slots, segments)
            assert target.read_bytes() == path.read_bytes(), path.name
            rebuilt += 1
    assert rebuilt == 2  # basic and wide


def test_write_container_replaces_one(tmp_path):
    path = tmp_path / "c.ccfc"
    ccftable.create_container(path, 3)
    ccftable.put_segment(path, 0, corpus("bars-chunks"))
    ccftable.put_segment(path, 0, corpus("metadata"))  # leaves a dead segment
    reader = ccftable.open_container(path)
    assert reader.verify().dead == 1
    kept = bytes(reader.segment(0))
    if os.name == "nt":
        reader.close()  # Windows does not replace a file that is mapped
    ccftable.write_container(path, 3, [(0, kept)])  # a rewrite that drops the dead bytes
    if os.name != "nt":
        assert bytes(reader.segment(0)) == kept  # the reader that has the old file keeps it
        reader.close()
    with ccftable.open_container(path) as reader:
        assert reader.verify() == ccftable.ContainerReport(1, 0, 0, 0)
    assert leftovers(tmp_path, "c.ccfc") == []


def test_a_refused_segment_leaves_nothing_and_the_old_container(tmp_path):
    path = tmp_path / "c.ccfc"
    ccftable.create_container(path, 4)
    ccftable.put_segment(path, 2, corpus("metadata"))
    before = path.read_bytes()
    bad = [(0, corpus("bars-chunks")), (1, b"not a file"), (3, corpus("metadata"))]
    for target in (path, tmp_path / "new.ccfc"):
        with pytest.raises(ccftable.FormatError):
            ccftable.write_container(target, 4, bad)
    assert path.read_bytes() == before and leftovers(tmp_path, "c.ccfc") == []
    for refused in ([(4, corpus("metadata"))], [(0, b"")], [(-1, corpus("metadata"))]):
        with pytest.raises(ccftable.ArgumentError):
            ccftable.write_container(path, 4, refused)
    with pytest.raises(ccftable.ArgumentError):
        ccftable.write_container(path, 0, [])
    assert path.read_bytes() == before and leftovers(tmp_path, "c.ccfc") == []


def test_a_slot_named_twice_is_refused(tmp_path):
    path = tmp_path / "c.ccfc"
    with pytest.raises(ccftable.ArgumentError, match="slot 2 is named twice"):
        ccftable.write_container(path, 4, [(2, corpus("metadata")), (3, corpus("empty")), (2, corpus("empty"))])
    assert leftovers(tmp_path) == []


def test_segments_come_from_a_generator_one_at_a_time(tmp_path):
    path, seen = tmp_path / "c.ccfc", []

    def lazy():
        for slot, name in SEGMENTS:
            # Asked for while the container is being written: its temporary is already there, and `path` is not yet.
            seen.append([p.name.endswith(".tmp") for p in tmp_path.iterdir()])
            yield slot, bytearray(corpus(name))

    ccftable.write_container(path, 24, lazy())
    assert seen == [[True]] * len(SEGMENTS)
    with ccftable.open_container(path) as container:
        assert container.filled() == sorted(slot for slot, _ in SEGMENTS)

    def failing():
        yield 0, corpus("metadata")
        raise RuntimeError("the source broke")

    before = path.read_bytes()
    with pytest.raises(RuntimeError):
        ccftable.write_container(path, 24, failing())
    assert path.read_bytes() == before and leftovers(tmp_path, "c.ccfc") == []


def test_no_segments_is_create_container(tmp_path):
    ccftable.write_container(tmp_path / "a.ccfc", 7, iter(()))
    ccftable.create_container(tmp_path / "b.ccfc", 7)
    assert (tmp_path / "a.ccfc").read_bytes() == (tmp_path / "b.ccfc").read_bytes()
