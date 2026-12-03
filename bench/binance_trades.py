"""Public Binance spot aggregate trades as the columns of the codec comparison.

    python bench/binance_trades.py urls 2025-06-02 2025-06-06 > urls.txt     # then: aria2c -i urls.txt -d zips
    python bench/binance_trades.py columns zips/ columns/ticks-us/           # one NPZ of seven columns a day

The data is data.binance.vision's daily aggTrades archives of BTCUSDT: aggregate trade id, price, quantity, first and
last raw trade id, transaction time, buyer-is-maker and is-best-match. The last is constant and left out. Time stamps are
milliseconds up to 2024 and microseconds from 2025. Prices and quantities are parsed from the archive's decimal text to
the nearest double, so a value is exactly the decimal the vendor printed.
"""

import datetime
import io
import sys
import zipfile
from pathlib import Path

import numpy as np
import pyarrow as pa
import pyarrow.csv as pc

BASE = "https://data.binance.vision/data/spot/daily/aggTrades/BTCUSDT"
NAMES = ["agg_id", "price", "quantity", "first_id", "last_id", "time", "buyer_is_maker"]


def days(first: str, last: str):
    day, stop = datetime.date.fromisoformat(first), datetime.date.fromisoformat(last)
    while day <= stop:
        yield day.isoformat()
        day += datetime.timedelta(days=1)


def parse(data: bytes) -> dict:
    types = {"f0": pa.int64(), "f1": pa.float64(), "f2": pa.float64(), "f3": pa.int64(), "f4": pa.int64(), "f5": pa.int64(), "f6": pa.bool_()}
    table = pc.read_csv(
        io.BytesIO(data),
        read_options=pc.ReadOptions(autogenerate_column_names=True),
        convert_options=pc.ConvertOptions(column_types=types, include_columns=list(types), true_values=["True"], false_values=["False"]),
    )
    columns = {name: table.column(i).to_numpy() for i, name in enumerate(NAMES)}
    columns["buyer_is_maker"] = columns["buyer_is_maker"].astype(np.uint8)
    return columns


def main(argv):
    if argv[0] == "urls":
        for day in days(argv[1], argv[2]):
            print(f"{BASE}/BTCUSDT-aggTrades-{day}.zip")
    elif argv[0] == "columns":
        source, out = Path(argv[1]), Path(argv[2])
        out.mkdir(parents=True, exist_ok=True)
        for path in sorted(source.glob("*.zip")):
            with zipfile.ZipFile(path) as z:
                table = parse(z.read(z.namelist()[0]))
            day = path.stem.removeprefix("BTCUSDT-aggTrades-")
            np.savez(out / f"{day}.npz", **table)
            print(day, table["time"].size)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
