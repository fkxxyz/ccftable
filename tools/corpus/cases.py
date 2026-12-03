"""The conformance corpus cases: a schema (as the JSON text of docs/design.md), the values, and the file's options.

Every value is generated from a fixed seed, so a case is reproducible. `make.py` writes each case with libccf and the
digests of what a reader must decode; the frozen files in `spec/conformance/` are the output of that script.
"""

from __future__ import annotations

import numpy as np

START = 1_600_000_000_000
BLOCK = "block"


# --- the schema text ----------------------------------------------------------------------------------------------


FLAGS = ("signed", "zigzag")


def word(name: str, **params) -> dict:
    """A word of the schema text; the flags are JSON booleans."""
    return {"word": name, **{k: bool(v) if k in FLAGS else v for k, v in params.items()}}


def column(name, value=None, predict=None, code=None, features=()):
    out = {"name": name, "value": value or word("int", bytes=8, signed=1)}
    if predict:
        out["predict"] = predict
    if code:
        out["code"] = code
    if features:
        out["features"] = list(features)
    return out


def instant(unit="ms"):
    return word("instant", unit=unit)


def integer(bytes=8, signed=1, grid=0):
    return word("int", bytes=bytes, signed=signed, grid=grid)


def anchor(of, kind="value", other=None, lag=1, sign=1, bias=0, scale=1):
    params = dict(of=of, kind=kind, lag=lag, sign=sign, bias=bias, scale=scale)
    if other is not None:
        params["other"] = other
    return word("anchor", **params)


def planes(zigzag=0):
    return word("planes", zigzag=zigzag)


def schema(columns, index="t"):
    out = {"columns": columns}
    if index is not None:
        out["index"] = index
    return out


# --- values -------------------------------------------------------------------------------------------------------


def walk(seed, rows, low=-5, high=6):
    return np.cumsum(np.random.default_rng(seed).integers(low, high, rows))


def times(rows, step=1000):
    return START + step * np.arange(rows, dtype=np.int64)


def bars(rows, gaps=False, seed=5):
    rng = np.random.default_rng(seed)
    close = np.round(100 + np.cumsum(rng.normal(0, 0.3, rows)), 2)
    open_ = np.round(np.concatenate([[close[0]], close[:-1]]) + np.round(rng.normal(0, 0.05, rows), 2), 2)
    high = np.round(np.maximum(open_, close) + rng.random(rows) * 0.2, 2)
    low = np.round(np.minimum(open_, close) - rng.random(rows) * 0.2, 2)
    volume = np.round(rng.random(rows) * 50, 3)
    t = START + 60_000 * np.arange(rows, dtype=np.int64)
    if gaps:
        t = t + 60_000 * np.cumsum(rng.integers(0, 3, rows))
    return {"timestamp": t, "close": close, "open": open_, "high": high, "low": low, "volume": volume}


def bar_schema():
    block = integer(8, 1, BLOCK)
    zz = planes(1)
    return schema([
        column("timestamp", instant(), anchor("timestamp", bias=60000, scale=60000), zz),
        column("close", block, anchor("close"), zz),
        column("open", block, anchor("close"), zz),
        column("high", block, anchor("open", "max", "close", lag=0), zz),
        column("low", block, anchor("open", "min", "close", lag=0, sign=-1), zz),
        column("volume", block, None, planes()),
    ], index="timestamp")


def plain_schema(tested, index_word=None):
    return schema([column("t", index_word or instant(), None, planes(1)), *tested])


# --- the cases ----------------------------------------------------------------------------------------------------

CASES: list[dict] = []


def case(name, note, schema_, columns, chunk_rows=0, metadata=None):
    """`chunk_rows` 0 means one chunk of every row."""
    CASES.append(dict(name=name, note=note, schema=schema_, columns=columns, chunk_rows=chunk_rows, metadata=metadata or {}))


def pack_pairs(*pairs):
    return b"".join(int(a).to_bytes(8, "little", signed=True) + int(b).to_bytes(8, "little", signed=True) for a, b in pairs)


case("bars-contiguous", "six columns, one chunk, contiguous minutes: the index column is a step frame",
     bar_schema(), bars(300), metadata={"test.coverage": pack_pairs((START, START + 300 * 60_000))})
case("bars-chunks", "the same declaration over eight chunks of 128 rows: anchors cross chunk edges through base",
     bar_schema(), bars(1000), chunk_rows=128)
case("bars-gaps", "gaps: the index column is planes, not a step frame",
     bar_schema(), bars(700, gaps=True), chunk_rows=256)

_widths, _data = [], {"t": times(400)}
_rng = np.random.default_rng(3)
for _bytes, _signed in ((1, 1), (1, 0), (2, 1), (2, 0), (4, 1), (4, 0), (8, 1)):
    _name = f"{'i' if _signed else 'u'}{_bytes}"
    _low = -(1 << (8 * _bytes - 1)) if _signed else 0
    _high = (1 << (8 * _bytes - 1)) - 1 if _signed else (1 << (8 * _bytes)) - 1
    _values = (_rng.integers(_low, _high, 400, endpoint=True, dtype=np.int64) if _bytes < 8
               else _rng.integers(-(1 << 40), 1 << 40, 400))
    _values[0], _values[1] = _low, _high
    _widths.append(column(_name, integer(_bytes, _signed), None, planes(_signed)))
    _data[_name] = _values
_widths.append(column("ramp", integer(8, 1), None, planes()))
_data["ramp"] = 7 * np.arange(400, dtype=np.int64) + 1000
case("int-widths", "every integer width and signedness with extreme values, and an arithmetic progression",
     plain_schema(_widths), _data, chunk_rows=200)

_grids, _columns = {"t": times(500)}, []
for _g in (0, 2, 8, 12):
    _stored = np.random.default_rng(_g).integers(-10**9, 10**9, 500)
    _grids[f"g{_g}"] = _stored / float(10**_g)
    _columns.append(column(f"g{_g}", integer(8, 1, _g), anchor(f"g{_g}"), planes(1)))
_grids["block_a"] = np.round(np.cumsum(np.random.default_rng(7).normal(0, 1, 500)), 3)
_grids["block_b"] = np.random.default_rng(8).integers(0, 1000, 500).astype(float)
_columns.append(column("block_a", integer(8, 1, BLOCK), anchor("block_a"), planes(1)))
_columns.append(column("block_b", integer(8, 1, BLOCK), None, planes()))
case("int-grids", "fixed grids 0, 2, 8, 12 and per-chunk grids that differ between chunks",
     plain_schema(_columns), _grids, chunk_rows=250)

_big = np.random.default_rng(10).integers(-(1 << 50), 1 << 50, 300)
_swing = np.where(np.arange(300) % 2 == 0, np.int64(np.iinfo(np.int64).min), np.int64(np.iinfo(np.int64).max))
case("int-extremes", "stored integers near 2^50 on grid 9 and large ones on grid 12, and a column alternating between the extremes of i64 so "
     "that every anchored step wraps",
     plain_schema([column("g9", integer(8, 1, 9), anchor("g9"), planes(1)),
                   column("g12", integer(8, 1, 12), None, planes(1)),
                   column("swing", integer(8, 1, 0), anchor("swing"), planes(1)),
                   column("swing_sub", integer(8, 1, 0), anchor("swing_sub", sign=-1, scale=1), planes(1))]),
     {"t": times(300), "g9": _big / 1e9, "g12": (_big >> 9) / 1e12, "swing": _swing, "swing_sub": _swing},
     chunk_rows=150)

_doubles = np.concatenate([[0.0, -0.0, 1.5, -2.25, np.inf, -np.inf, np.nan, 5e-324, 1.7976931348623157e308],
                           np.random.default_rng(2).normal(0, 1, 391)])
case("bits", "zeros of both signs, infinities, NaN, a subnormal and the largest double",
     plain_schema([column("x", word("bits"), None, planes()), column("y", word("bits"), anchor("y"), planes(1))]),
     {"t": times(400), "x": _doubles, "y": np.cumsum(np.random.default_rng(4).normal(0, 1, 400))}, chunk_rows=200)

_low, _high = walk(3, 1200), walk(4, 1200) + 20
_shapes = [
    ("p_none", None, planes(), np.random.default_rng(7).integers(0, 80, 1200)),
    ("p_none_zz", None, planes(1), np.random.default_rng(7).integers(-40, 41, 1200)),
    ("p_self", anchor("p_self"), planes(1), walk(11, 1200)),
    ("p_self_sub", anchor("p_self_sub", sign=-1), planes(1), walk(12, 1200)),
    ("p_other_before", anchor("low"), planes(1), walk(13, 1200)),
    ("p_other_same", anchor("low", lag=0), planes(1), walk(14, 1200)),
    ("p_max", anchor("low", "max", "high", lag=0), planes(1), walk(15, 1200)),
    ("p_min_sub", anchor("low", "min", "high", lag=0, sign=-1), planes(1), walk(16, 1200)),
    ("p_bias_scale", anchor("p_bias_scale", bias=7, scale=7), planes(1),
     7 * np.arange(1, 1201, dtype=np.int64) + 7 * np.cumsum(np.random.default_rng(17).integers(-3, 4, 1200))),
]
case("anchors", "every anchor shape over five chunks of 256 rows",
     plain_schema([column("low", None, None, planes(1)), column("high", None, None, planes(1)),
                   *[column(n, None, p, c) for n, p, c, _ in _shapes]]),
     {"t": times(1200), "low": _low, "high": _high, **{n: v for n, _, _, v in _shapes}}, chunk_rows=256)

case("ordinal-index", "an ordinal index column with repeated values",
     schema([column("k", word("ordinal"), None, planes(1)), column("v", None, None, planes(1))], index="k"),
     {"k": np.sort(np.random.default_rng(6).integers(0, 90, 300)), "v": walk(21, 300)}, chunk_rows=100)

case("empty", "no rows: no chunk, no index entry, no payload",
     plain_schema([column("x", None, None, planes(1))]), {"t": np.array([], np.int64), "x": np.array([], np.int64)})

case("metadata", "metadata entries: a coverage range, a blob of facts and an interval",
     plain_schema([column("x", None, None, planes(1))]), {"t": times(50), "x": walk(31, 50)},
     metadata={"test.coverage": pack_pairs((START, START + 50_000), (START + 80_000, START + 99_000)),
               "test.facts": b"vendor:example\x00\x01", "test.interval": (1000).to_bytes(8, "little")})

case("index-second", "the index column is the second of three, and the third is anchored on the first",
     schema([column("v", None, None, planes(1)), column("t", instant(), None, planes(1)),
             column("w", None, anchor("v"), planes(1))], index="t"),
     {"v": walk(51, 300), "t": times(300), "w": walk(52, 300)}, chunk_rows=100)

case("no-index", "a table with no index column: every bound is zero and a range read is refused",
     schema([column("t", instant(), None, planes(1)), column("x", None, None, planes(1))], index=None),
     {"t": times(300), "x": walk(53, 300)}, chunk_rows=100)

# --- modelled columns ---------------------------------------------------------------------------------------------

_tested = {"t": times(1200), "low": _low, "high": _high}
_small = np.random.default_rng(5).integers(-40, 41, 1200)


def _tans(word_name, **params):
    return word(word_name, **params)


def _feature(name, source="", offset=0, lag=0, **params):
    return word(name, source=source, offset=offset, lag=lag, **params)


for _name, _note, _column, _values in [
    ("tans-size-class", "tans.size-class with a carried class feature and an external value feature",
     column("x", None, None, _tans("tans.size-class", mantissa=2, zigzag=1),
            [_feature("class", "x", lag=1, radix=4), _feature("value", "low", radix=2)]), _small),
    ("tans-rank", "tans.rank over repeated steps",
     column("x", None, None, _tans("tans.rank", mantissa=3, zigzag=1)),
     np.random.default_rng(8).integers(-3, 4, 1200) * 5),
    ("tans-direct", "tans.direct packing eight flag rows to a symbol",
     column("x", None, None, _tans("tans.direct", group=8)), np.random.default_rng(9).integers(0, 2, 1200)),
    ("tans-book", "a book column keyed by another column, two values a key",
     column("x", None, word("book", of="low", recent=2), _tans("tans.size-class", mantissa=2, zigzag=1)), _small),
    ("tans-anchored", "tans.size-class over anchored steps",
     column("x", None, anchor("low"), _tans("tans.size-class", mantissa=2, zigzag=1),
            [_feature("same", "low", lag=1)]), walk(41, 1200)),
]:
    case(_name, _note,
         plain_schema([column("low", None, None, planes(1)), column("high", None, None, planes(1)), _column]),
         _tested | {"x": _values}, chunk_rows=512)
