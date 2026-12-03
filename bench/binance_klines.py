"""Public Binance spot klines as the columns of the codec comparison.

    python bench/binance_klines.py urls 1m 2017-08 2024-12 > urls.txt     # then: aria2c -i urls.txt -d zips
    python bench/binance_klines.py columns zips/ columns/1m/              # one NPZ of six columns a month

The data is data.binance.vision's monthly kline archives of BTCUSDT. Time stamps are milliseconds up to 2024 (the
archives switch to microseconds in 2025, so ask for no later month than 2024-12). Prices and volumes are parsed from the
archive's decimal text to the nearest double, so a value is exactly the decimal the vendor printed.
"""

import io
import sys
import zipfile
from pathlib import Path

import numpy as np
import pyarrow as pa
import pyarrow.csv as pc

BASE = "https://data.binance.vision/data/spot/monthly/klines/BTCUSDT"
NAMES = ["timestamp", "open", "high", "low", "close", "volume"]


def months(first: str, last: str):
    y, m = map(int, first.split("-"))
    stop = tuple(map(int, last.split("-")))
    while (y, m) <= stop:
        yield f"{y}-{m:02d}"
        y, m = (y + 1, 1) if m == 12 else (y, m + 1)


def parse(data: bytes) -> dict:
    types = {f"f{i}": pa.float64() for i in range(1, 6)}
    table = pc.read_csv(
        io.BytesIO(data),
        read_options=pc.ReadOptions(autogenerate_column_names=True),
        convert_options=pc.ConvertOptions(
            column_types={"f0": pa.int64(), **types}, include_columns=[f"f{i}" for i in range(6)]
        ),
    )
    return {name: table.column(i).to_numpy() for i, name in enumerate(NAMES)}


def main(argv):
    if argv[0] == "urls":
        interval, first, last = argv[1:4]
        for month in months(first, last):
            print(f"{BASE}/{interval}/BTCUSDT-{interval}-{month}.zip")
    elif argv[0] == "columns":
        source, out = Path(argv[1]), Path(argv[2])
        out.mkdir(parents=True, exist_ok=True)
        for path in sorted(source.glob("*.zip")):
            with zipfile.ZipFile(path) as z:
                table = parse(z.read(z.namelist()[0]))
            month = path.stem.rsplit("-", 2)[-2] + "-" + path.stem.rsplit("-", 1)[-1]
            np.savez(out / f"{month}.npz", **table)
            print(month, table["timestamp"].size)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
