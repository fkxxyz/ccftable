"""Schemas for common tables. A preset's output never changes within a major version; a better variant is a new function."""

from __future__ import annotations

from . import words as w


def ohlcv(
    interval: int = 0,
    step: int | None = None,
    unit: str = "ms",
    price_grid: int | str = "block",
    volume_grid: int | str = "block",
    names: tuple[str, str, str, str, str, str] = (
        "timestamp",
        "open",
        "high",
        "low",
        "close",
        "volume",
    ),
) -> dict:
    """Bars: a time stamp, open, high, low, close and volume, indexed by the time stamp.

    The stamp is a step from the previous bar's plus `interval` (in `unit`), counted in `step` (default the interval, or
    1 when the interval is 0), so a run of contiguous bars costs nothing. Open steps from the previous close; high from
    the larger of open and close, low from the smaller. A grid is a number of decimal places or "block" (each chunk finds
    its own). The columns are declared with `close` before `open`; the order of `names` is the order of the arguments.
    """
    stamp, open_, high, low, close, volume = names
    step = (interval or 1) if step is None else step
    price = w.value.int(bytes=8, signed=True, grid=price_grid)
    planes = w.code.planes(zigzag=True)
    anchor = {"bias": interval, "scale": step}
    return w.schema(
        [
            w.column(
                stamp, w.value.instant(unit), w.predict.anchor(stamp, **anchor), planes
            ),
            w.column(close, price, w.predict.anchor(close), planes),
            w.column(open_, price, w.predict.anchor(close), planes),
            w.column(
                high,
                price,
                w.predict.anchor(open_, kind="max", other=close, lag=0),
                planes,
            ),
            w.column(
                low,
                price,
                w.predict.anchor(open_, kind="min", other=close, lag=0, sign=-1),
                planes,
            ),
            w.column(volume, w.value.int(bytes=8, signed=True, grid=volume_grid)),
        ],
        index=stamp,
    )


def trades(
    price_grid: int,
    size_grid: int = 0,
    unit: str = "us",
    names: tuple[str, str, str] = ("t", "price", "size"),
) -> dict:
    """Trades: a time stamp, a price and a size, one row a trade, indexed by the time stamp.

    The grids are explicit (the entropy coder needs the same grid in every chunk). The stamp and the price are coded as
    steps from the previous row; the price and the size are conditioned on whether the stamp repeated.
    """
    stamp, price, size = names
    same = w.feature.same(source=stamp)
    return w.schema(
        [
            w.column(
                stamp,
                w.value.instant(unit),
                w.predict.anchor(stamp),
                w.code.tans_size_class(mantissa=1, zigzag=True),
                [
                    w.feature.class_(radix=9, divisor=3, lag=1),
                    w.feature.class_(radix=9, divisor=3, lag=2),
                ],
            ),
            w.column(
                price,
                w.value.int(bytes=8, signed=True, grid=price_grid),
                w.predict.anchor(price),
                w.code.tans_size_class(mantissa=3, zigzag=True),
                [same, w.feature.class_(radix=5, divisor=2, lag=1)],
            ),
            w.column(
                size,
                w.value.int(bytes=8, signed=True, grid=size_grid),
                None,
                w.code.tans_rank(mantissa=3, state_bits=11, zigzag=True),
                [same],
            ),
        ],
        index=stamp,
    )
