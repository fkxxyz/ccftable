"""The command line, run in-process."""

import csv
import io

import numpy as np
import pytest

import ccftable
from ccftable.__main__ import main


@pytest.fixture
def table_file(tmp_path):
    table = {
        "when": np.datetime64("2024-05-01T00:00:00", "ms")
        + np.arange(300).astype("timedelta64[ms]") * 1000,
        "price": np.round(10 + np.arange(300) * 0.25, 2),
        "n": np.arange(300, dtype=np.int64) % 7,
    }
    path = tmp_path / "t.ccf"
    ccftable.write(path, ccftable.infer(table), table, chunk_rows=100)
    return path, table


def test_info_and_schema(table_file, capsys):
    path, _ = table_file
    assert main(["info", str(path)]) == 0
    out = capsys.readouterr().out
    assert (
        "300 rows in 3 chunks" in out
        and "when: instant (ms)" in out
        and "price: int, grid 2" in out
    )
    assert main(["info", "--schema", str(path)]) == 0
    assert '"index": "when"' in capsys.readouterr().out


def test_verify_reports_every_bad_file(table_file, tmp_path, capsys):
    path, _ = table_file
    bad = tmp_path / "bad.ccf"
    data = bytearray(path.read_bytes())
    data[-5] ^= 0xFF
    bad.write_bytes(bytes(data))
    assert main(["verify", str(path)]) == 0
    assert main(["verify", str(path), str(bad), str(tmp_path / "missing.ccf")]) == 1
    captured = capsys.readouterr()
    assert (
        "bad.ccf: " in captured.err
        and "missing.ccf" in captured.err
        and f"{path}: ok" in captured.out
    )


def test_export_pack_round_trip(table_file, tmp_path, capsys):
    path, table = table_file
    csv_path = tmp_path / "t.csv"
    assert main(["export", str(path), "-o", str(csv_path)]) == 0
    rows = list(csv.reader(io.StringIO(csv_path.read_text())))
    assert (
        rows[0] == ["when", "price", "n"] and len(rows) == 301 and rows[1][1] == "10.0"
    )
    again = tmp_path / "again.ccf"
    assert main(["pack", str(csv_path), str(again)]) == 0
    got = ccftable.open(again).read()
    np.testing.assert_array_equal(got["price"], table["price"])
    np.testing.assert_array_equal(got["n"], table["n"])
    assert main(["export", str(path), "-c", "n", "--start", "5", "--stop", "8"]) == 0
    assert capsys.readouterr().out.split()[-4:] == ["n", "5", "6", "0"]
    npz = tmp_path / "t.npz"
    assert main(["export", str(path), "-o", str(npz)]) == 0
    np.testing.assert_array_equal(np.load(npz)["n"], table["n"])


def test_info_and_verify_take_a_container(table_file, tmp_path, capsys):
    file, _ = table_file
    container = tmp_path / "c.ccfc"
    ccftable.create_container(container, 4)
    ccftable.put_segment(container, 2, file.read_bytes())
    assert main(["info", str(container)]) == 0
    assert "container of 4 slots, 1 filled" in capsys.readouterr().out
    assert main(["verify", str(container)]) == 0
    assert "ok, 1 segments, 0 dead" in capsys.readouterr().out
    data = bytearray(container.read_bytes())
    data[-5] ^= 0xFF
    container.write_bytes(bytes(data))
    assert main(["verify", str(container)]) == 1
    assert "slot 2" in capsys.readouterr().err
