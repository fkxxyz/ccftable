"""A schema that stores a given table exactly, chosen from the table's own values."""

from __future__ import annotations

from typing import Mapping

import numpy as np

from . import words as w

_SAMPLE = 1 << 16
_MAX_GRID = 12
_EXACT = float(1 << 53)
_UNITS = {"s": "s", "ms": "ms", "us": "us", "ns": "ns"}


def _cost(steps: np.ndarray) -> int:
    """Bits the byte planes would spend on these steps, up to a constant: the sum of the bit lengths of what is stored,
    which is twice the magnitude when a sign has to be stored (zigzag)."""
    if not len(steps):
        return 0
    magnitude = np.abs(steps.astype(np.float64)) * (2.0 if np.any(steps < 0) else 1.0)
    return int(np.sum(np.ceil(np.log2(magnitude + 1.0))))


def _grid(values: np.ndarray) -> int | None:
    """The fewest decimal places on which every value is a whole number of units, or None (NaN, infinity, too fine)."""
    if not len(values):
        return 0
    if not np.all(np.isfinite(values)):
        return None
    for grid in range(_MAX_GRID + 1):
        scale = 10.0**grid
        scaled = np.rint(values * scale)
        if np.all(np.abs(scaled) < _EXACT) and np.all(scaled / scale == values):
            return grid
    return None


def _stored(values: np.ndarray, grid: int) -> np.ndarray:
    return np.rint(values * 10.0**grid).astype(np.int64)


def _column(name: str, array: np.ndarray) -> dict:
    kind = array.dtype.kind
    if kind == "M":
        unit = np.datetime_data(array.dtype)[0]
        if unit not in _UNITS:
            raise TypeError(
                f"column {name!r}: datetime64 units other than s, ms, us and ns are not stored"
            )
        word, ints = w.value.instant(unit), array.view("i8")
    elif kind == "f":
        if array.dtype != np.float64:
            array = array.astype(np.float64)
        grid = _grid(array)
        if grid is None:
            return w.column(name, w.value.bits())
        word, ints = w.value.int(bytes=8, signed=True, grid=grid), _stored(array, grid)
    elif kind in "iu":
        # `ordinal` reads back as int64, exactly; the `int` word reads as float64, which loses integers beyond 2^53.
        word, ints = w.value.ordinal(), array.astype(np.int64, copy=False)
    else:
        raise TypeError(
            f"column {name!r}: {array.dtype} is not an integer, float or datetime64 array"
        )
    # The steps between rows are what the byte planes would store (a chunk's first row is a step of zero).
    steps = np.diff(ints)
    if _cost(steps[:_SAMPLE]) < _cost(ints[:_SAMPLE]):
        return w.column(
            name,
            word,
            w.predict.anchor(name),
            w.code.planes(zigzag=bool(np.any(steps < 0))),
        )
    return w.column(name, word, None, w.code.planes(zigzag=bool(np.any(ints < 0))))


def infer(
    table: Mapping[str, np.ndarray] | np.ndarray, index: str | None = None
) -> dict:
    """A schema that stores `table` exactly: a dict of equally long arrays, or a structured array.

    Every column is coded with byte planes, which suit any series. A float64 column whose values all sit on a decimal grid
    of at most 12 places (prices, quantities) is stored as integers on the smallest such grid, any other as its exact bit
    pattern; an integer column is stored as 64-bit integers (and read back as int64, whatever its width), and an integer or
    time column as steps from the previous row when that is cheaper (judged on its first
    65,536 rows) and as itself otherwise. A datetime64 column that never decreases becomes the index, as does the column
    `index` names (datetime64, or a 64-bit integer). The schema fits the values it saw: a later table may need another
    (a negative step in a column that had none is refused when it is written). It does not use the modelled coders; for
    a table with a known shape use a preset or write the schema by hand."""
    if isinstance(table, np.ndarray):
        table = {name: table[name] for name in table.dtype.names}
    arrays = {name: np.asarray(a) for name, a in table.items()}
    if index is None:
        index = next(
            (
                n
                for n, a in arrays.items()
                if a.dtype.kind == "M" and np.all(np.diff(a.view("i8")) >= 0)
            ),
            None,
        )
    elif index not in arrays:
        raise KeyError(f"no column {index!r}")
    columns = [_column(name, a) for name, a in arrays.items()]
    return w.schema(columns, index=index)
