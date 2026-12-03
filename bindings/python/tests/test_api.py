"""The Python surface: reading, writing, the batch read, the words, the presets and `infer`."""

import mmap

import numpy as np
import pytest

import ccftable
from ccftable import presets, words as w


def bars(rows=5000, seed=1):
    rng = np.random.default_rng(seed)
    close = np.cumsum(rng.integers(-30, 31, rows)) + 2_000_000
    open_ = np.concatenate(([close[0]], close[:-1])) + rng.integers(-3, 4, rows)
    high = np.maximum(open_, close) + rng.integers(0, 20, rows)
    low = np.minimum(open_, close) - rng.integers(0, 20, rows)
    return {
        "timestamp": 1_600_000_000_000 + np.arange(rows, dtype=np.int64) * 60_000,
        "open": open_ / 1e4,
        "high": high / 1e4,
        "low": low / 1e4,
        "close": close / 1e4,
        "volume": rng.integers(0, 10_000, rows) / 10,
    }


def test_ohlcv_round_trips_by_name_and_range(tmp_path):
    table = bars()
    path = tmp_path / "bars.ccf"
    ccftable.write(
        path,
        presets.ohlcv(interval=60_000),
        table,
        chunk_rows=1000,
        metadata={"note": b"hello"},
    )
    f = ccftable.open(path)
    assert (
        f.rows == 5000
        and f.chunks == 5
        and f.index_name == "timestamp"
        and f.metadata == {"note": b"hello"}
    )
    assert not list(tmp_path.glob("*.tmp"))
    assert f.index_range == (int(table["timestamp"][0]), int(table["timestamp"][-1]))
    got = f.read()
    for name, values in table.items():
        np.testing.assert_array_equal(got[name], values)
    first, stop = f.range_rows(table["timestamp"][1234], table["timestamp"][2345])
    assert (first, stop) == (1234, 2345)
    part = f.read(["close", "timestamp"], first, stop)
    assert list(part) == ["close", "timestamp"]
    np.testing.assert_array_equal(part["close"], table["close"][1234:2345])
    stored = f.read(["close"], stored=True)["close"]
    assert stored.dtype == np.int64 and stored[0] == round(table["close"][0] * 1e4)


def test_read_into_a_structured_array_and_many_files():
    table = bars(3000)
    dtype = np.dtype(
        {
            "names": ["close", "timestamp", "volume"],
            "formats": ["<f8", "<i8", "<f8"],
            "offsets": [8, 0, 24],
            "itemsize": 48,
        }
    )
    files = [
        ccftable.File(
            ccftable.dumps(presets.ohlcv(interval=60_000), table, chunk_rows=700)
        )
        for _ in range(3)
    ]
    out = np.zeros(3000, dtype)
    assert (
        ccftable.read_many(
            [ccftable.Request(files[0], ["close", "timestamp", "volume"], out=out)]
        )[0]
        is out
    )
    np.testing.assert_array_equal(out["close"], table["close"])
    np.testing.assert_array_equal(out["timestamp"], table["timestamp"])
    many = ccftable.read_many(
        [
            ccftable.Request(f, ["close"], 100 * k, 100 * k + 500)
            for k, f in enumerate(files)
        ]
    )
    for k, got in enumerate(many):
        np.testing.assert_array_equal(
            got["close"], table["close"][100 * k : 100 * k + 500]
        )
    assert ccftable.read_many([]) == []


def test_errors_have_the_spec_classes():
    assert issubclass(ccftable.CcfError, ValueError)
    with pytest.raises(ccftable.FormatError):
        ccftable.File(b"not a ccf file at all" * 10)
    one = {"a": np.zeros(2, "i8")}
    with pytest.raises(
        ccftable.SchemaError
    ):  # words that are each valid but cannot be combined
        ccftable.dumps(
            {
                "columns": [
                    {
                        "name": "a",
                        "value": w.value.int(8, grid="block"),
                        "code": w.code.tans_size_class(mantissa=1),
                    }
                ]
            },
            one,
        )
    with pytest.raises(
        ccftable.FormatError
    ):  # an unknown word, a parameter outside its range
        ccftable.dumps({"columns": [{"name": "a", "value": {"word": "nope"}}]}, one)
    with pytest.raises(ccftable.FormatError):
        ccftable.dumps(
            {"columns": [{"name": "a", "value": {"word": "int", "bytes": 3}}]}, one
        )
    schema = presets.trades(price_grid=2)
    with pytest.raises(ccftable.DataError):
        ccftable.dumps(
            schema,
            {
                "t": np.array([1, 2], "i8"),
                "price": np.array([1.005, 2.0]),
                "size": np.array([1, 1], "i8"),
            },
        )
    f = ccftable.File(
        ccftable.dumps(
            schema,
            {
                "t": np.array([1, 2], "i8"),
                "price": np.array([1.0, 2.0]),
                "size": np.array([1, 1], "i8"),
            },
        )
    )
    with pytest.raises(KeyError):
        f.read(["nope"])


def test_columns_of_different_lengths_are_refused_not_read_past_their_end():
    schema = ccftable.infer({"a": np.arange(4), "b": np.arange(4)})
    with pytest.raises(ccftable.ArgumentError, match="column 'b'"):
        ccftable.dumps(schema, {"a": np.arange(4), "b": np.arange(3)})
    with pytest.raises(ccftable.ArgumentError, match="column 'b'"):
        ccftable.dumps(schema, {"a": np.arange(4), "b": np.zeros((4, 2), "i8")})


def test_empty_table_and_mmap(tmp_path):
    schema = infer_of = ccftable.infer({"a": np.zeros(0, "i8")})
    path = tmp_path / "empty.ccf"
    ccftable.write(path, schema, {"a": np.zeros(0, "i8")})
    f = ccftable.open(path)
    assert f.rows == 0 and len(f.read()["a"]) == 0 and f.index_range is None
    assert isinstance(f._source, mmap.mmap)


def test_words_are_generated_and_checked():
    assert w.value.int(bytes=8, signed=True, grid=2) == {
        "word": "int",
        "bytes": 8,
        "signed": True,
        "grid": 2,
    }
    assert w.value.int(8, grid=0) == {"word": "int", "bytes": 8}  # a default is omitted
    assert w.value.int(bytes=1, grid="block")["grid"] == "block"
    assert w.code.tans_size_class(mantissa=3, zigzag=True) == {
        "word": "tans.size-class",
        "mantissa": 3,
        "zigzag": True,
    }
    assert w.feature.class_(radix=4, lag=1, source="a") == {
        "word": "class",
        "radix": 4,
        "lag": 1,
        "source": "a",
    }
    with pytest.raises(TypeError, match="no parameter 'widht'"):
        w.value.int(bytes=8, widht=1)
    with pytest.raises(TypeError, match="needs 'bytes'"):
        w.value.int()
    assert w.value.int.__doc__.startswith("A stored integer")


def test_every_word_helper_builds_a_schema_the_library_accepts():
    """A schema from the helpers and the same schema as JSON text normalise to one canonical form."""
    schema = presets.trades(price_grid=2, size_grid=3)
    assert ccftable.normalize(schema) == ccftable.normalize(
        __import__("json").dumps(schema)
    )


def test_trades_preset_beats_planes_on_a_tick_like_table():
    rng = np.random.default_rng(7)
    rows = 20_000
    t = 1_700_000_000_000_000 + np.cumsum(
        rng.choice([0, 0, 0, 1, 40, 900, 15_000], rows)
    ).astype(np.int64)
    price = np.round(100 + np.cumsum(rng.choice([-0.01, 0, 0, 0, 0.01, 0.02], rows)), 2)
    size = rng.choice([1, 1, 1, 2, 5, 10, 100, 200, 7], rows).astype(np.int64)
    table = {"t": t, "price": price, "size": size}
    modelled = ccftable.dumps(presets.trades(price_grid=2), table)
    plain = ccftable.dumps(ccftable.infer(table), table)
    got = ccftable.File(modelled).read()
    assert all(np.array_equal(got[k], v) for k, v in table.items())
    assert len(modelled) < len(plain)


def test_infer_stores_any_table_exactly():
    rng = np.random.default_rng(3)
    rows = 3000
    table = {
        "when": np.datetime64("2024-01-01T00:00:00", "ms")
        + np.cumsum(rng.integers(0, 5000, rows)).astype("timedelta64[ms]"),
        "price": np.round(50 + np.cumsum(rng.normal(0, 0.05, rows)), 3),
        "ratio": rng.normal(size=rows),  # not on any decimal grid: bit patterns
        "nan": np.where(rng.random(rows) < 0.1, np.nan, 1.5),  # NaN: bit patterns
        "count": rng.integers(0, 200, rows).astype(np.uint8),
        "delta": rng.integers(-1000, 1000, rows).astype(np.int16),
        "walk": np.cumsum(rng.integers(-5, 6, rows)).astype(np.int64),
        "big": rng.integers(-(2**62), 2**62, rows),
    }
    schema = ccftable.infer(table)
    assert schema["index"] == "when"
    by_name = {c["name"]: c for c in schema["columns"]}
    assert (
        by_name["ratio"]["value"]["word"] == "bits"
        and by_name["nan"]["value"]["word"] == "bits"
    )
    assert by_name["price"]["value"]["grid"] == 3
    assert (
        by_name["walk"]["predict"]["word"] == "anchor"
        and by_name["count"].get("predict") is None
    )
    assert by_name["big"]["value"]["word"] == "ordinal"
    f = ccftable.File(ccftable.dumps(schema, table, chunk_rows=1000))
    got = f.read()
    for name, values in table.items():
        expect = values.view("i8") if values.dtype.kind == "M" else values
        np.testing.assert_array_equal(got[name], expect.astype(got[name].dtype))
        if expect.dtype.kind in "iu":
            assert got[name].dtype == np.int64  # exact, also beyond 2^53


def test_infer_takes_a_structured_array_and_names_an_index():
    table = np.zeros(10, [("seq", "<i8"), ("v", "<f8")])
    table["seq"] = np.arange(10)
    table["v"] = np.arange(10) / 4
    schema = ccftable.infer(table, index="seq")
    assert (
        schema["index"] == "seq" and schema["columns"][0]["value"]["word"] == "ordinal"
    )
    ccftable.File(
        ccftable.dumps(schema, {n: table[n] for n in table.dtype.names})
    ).verify()
    with pytest.raises(KeyError):
        ccftable.infer(table, index="nope")
    with pytest.raises(TypeError):
        ccftable.infer({"s": np.array(["a", "b"])})


def test_a_closed_file_is_released_and_refuses_reads(tmp_path):
    path = tmp_path / "t.ccf"
    ccftable.write(path, ccftable.infer({"a": np.arange(10)}), {"a": np.arange(10)})
    with ccftable.open(path) as f:
        got = f.read()
    assert list(got["a"]) == list(range(10))  # what was read outlives the file
    with pytest.raises(ValueError, match="closed"):
        f.read()
    f.close()  # twice is fine
    assert f._source.closed


def test_read_into_slices_of_larger_arrays():
    table = bars(2000)
    data = ccftable.dumps(presets.ohlcv(interval=60_000), table, chunk_rows=700)
    files = [ccftable.File(data), ccftable.File(data)]
    close, stamps = np.full(5000, -1.0), np.full(5000, -1, np.int64)
    ccftable.read_many(
        [
            ccftable.Request(
                files[0],
                start=0,
                stop=2000,
                out={"close": close[100:2100], "timestamp": stamps[100:2100]},
            ),
            ccftable.Request(
                files[1],
                start=500,
                stop=1500,
                out={"close": close[3000:4000], "timestamp": stamps[3000:4000]},
            ),
        ]
    )
    np.testing.assert_array_equal(close[100:2100], table["close"])
    np.testing.assert_array_equal(stamps[3000:4000], table["timestamp"][500:1500])
    assert (
        close[0] == -1 and close[2100] == -1 and close[4000] == -1
    )  # nothing outside the slices is touched
    with pytest.raises(ValueError, match="contiguous"):
        files[0].read(out={"close": close[::2]})


def test_a_read_reports_the_chunks_it_decoded():
    table = bars(5000)
    f = ccftable.File(
        ccftable.dumps(presets.ohlcv(interval=60_000), table, chunk_rows=1000)
    )
    assert f.chunks == 5
    assert ccftable.read_many([f]).chunks == 5
    assert (
        ccftable.read_many([ccftable.Request(f, start=1100, stop=1200)]).chunks == 1
    )  # inside one chunk
    assert (
        ccftable.read_many([ccftable.Request(f, start=990, stop=1010)]).chunks == 2
    )  # across an edge
    assert (
        ccftable.read_many([ccftable.Request(f, start=10, stop=10)]).chunks == 0
    )  # nothing wanted
    assert (
        ccftable.read_many(
            [
                ccftable.Request(f, start=0, stop=1000),
                ccftable.Request(f, start=0, stop=1000),
            ]
        ).chunks
        == 2
    )


def test_a_read_decodes_only_the_frames_of_the_columns_it_needs():
    """Damage the last frame (the last column's): reading another column still works, reading that one is refused."""
    table = {"a": np.arange(100), "b": np.arange(100) * 3, "c": np.arange(100) * 7}
    data = bytearray(ccftable.dumps(ccftable.infer(table), table))
    data[-1] ^= 0xFF
    f = ccftable.File(bytes(data))
    assert list(f.read(["a"])["a"]) == list(range(100))
    with pytest.raises(ccftable.FormatError, match="column 'c'"):
        f.read(["c"])


def test_a_uint64_array_is_refused_by_name_before_the_library_sees_it():
    with pytest.raises(TypeError, match="not uint64"):
        ccftable.dumps(
            {"columns": [{"name": "a", "value": {"word": "bits"}}]},
            {"a": np.arange(3, dtype=np.uint64)},
        )


def test_the_instruction_set_is_reported_and_can_be_forced_to_the_baseline():
    import os
    import subprocess
    import sys
    from pathlib import Path

    assert ccftable.isa() in ("baseline", "v3")
    # The child imports the same package this process does, wherever it was found.
    package_parent = str(Path(ccftable.__file__).resolve().parent.parent)
    forced = subprocess.run(
        [sys.executable, "-c", "import ccftable; print(ccftable.isa())"],
        env={**os.environ, "CCF_ISA": "baseline", "PYTHONPATH": package_parent},
        capture_output=True,
        text=True,
        check=True,
    )
    assert forced.stdout.strip() == "baseline"
