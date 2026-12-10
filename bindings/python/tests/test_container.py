"""Containers (spec/container.md) through the Python binding: the writer, the reader, and the negative corpus.

The negative corpus is the case list of tools/second_reader/mutations_container.py, run against the library here and
against the second reader by that script: one list, two implementations.
"""

from __future__ import annotations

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
