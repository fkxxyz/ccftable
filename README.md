# ccftable

A compact, exact, columnar file format for numeric tables, with a fast codec that reads straight into your arrays.

Each column is stored as integers on a decimal grid, as a step from a neighbouring value, entropy-coded in independent
chunks. A range read decodes only the chunks it touches, a decode splits across cores, and every value comes back
bit-exact. It is built for prices, quantities, time stamps and other short-decimal series; any other number is stored
exactly but gains less. The market data measured takes 8 to 33% of its raw size.

Scope: numeric columns only, no nulls, a whole table encoded in one call. Large archives are many files, or a few containers of them. A float
column on a decimal grid must hold exactly those decimals (`np.round(x, 2)`, not `x + 0.05`); a write that would alter a
value is refused, never stored approximately.

## Size and speed

It is the smallest of the lossless codecs measured, on price bars and on trade-by-trade data, and it decodes 1.7 to 3.2 times
faster than zstd, Parquet and DuckDB. Against Pcodec, the next smallest, it is 15 to 23% smaller and decodes as fast on
bars and 1.4 times slower on trades. The data is BTCUSDT from the exchange's public archive, decoded back to numpy arrays
and checked bit for bit.

**Bars** (a time stamp, open, high, low, close, volume: 48 bytes a row raw): 3.87 M one-minute and 31.5 M one-second bars.

| Codec | 1 min: bytes a bar | vs raw | decode ns a bar | 1 s: bytes a bar | vs raw | decode ns a bar |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| **ccftable, bars preset, 1 thread** | **8.13** | **5.9x** | 20.6 | **3.77** | **12.7x** | 17.4 |
| **ccftable, bars preset, 8 workers** | 8.13 | 5.9x | **7.9** | 3.77 | 12.7x | **7.3** |
| ccftable, schema from `infer`, 1 thread | 9.90 | 4.9x | 23.1 | 4.72 | 10.2x | 20.0 |
| Pcodec 1.1 (per column) | 9.58 | 5.0x | 20.8 | 4.71 | 10.2x | 22.6 |
| DuckDB 2.0 file (ALP for doubles) | 13.07 | 3.7x | 43.3 | 11.23 | 4.3x | 35.8 |
| zstd -3 (per column) | 21.16 | 2.3x | 45.7 | 11.76 | 4.1x | 43.3 |
| Parquet, pyarrow defaults (zstd) | 24.19 | 2.0x | 57.0 | 13.61 | 3.5x | 55.6 |
| Blosc2, shuffle and lz4 | 30.91 | 1.6x | 10.5 | 22.06 | 2.2x | 18.0 |
| raw columns | 48.00 | 1.0x | 5.5 | 48.00 | 1.0x | 21.2 |

**Trades** (the seven fields of an aggregate trade: ids, price, quantity, time, side; 49 bytes a row raw): five days of
June 2025 (4.38 M trades, microsecond stamps) and five days of June 2024 (4.58 M trades, millisecond stamps).

| Codec | 2025: bytes a trade | vs raw | decode ns a trade | 2024: bytes a trade | vs raw | decode ns a trade |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| **ccftable, trades schema, 1 thread** | **2.99** | **16.4x** | 24.0 | **2.37** | **20.7x** | 24.0 |
| **ccftable, trades schema, 8 workers** | 2.99 | 16.4x | **11.3** | 2.37 | 20.7x | **10.6** |
| ccftable, schema from `infer`, 1 thread | 4.00 | 12.3x | 21.1 | 3.00 | 16.3x | 17.4 |
| Pcodec 1.1 (per column) | 3.86 | 12.7x | 16.9 | 2.94 | 16.7x | 16.7 |
| xz -6 (per column) | 5.08 | 9.6x | 263.4 | 3.96 | 12.4x | 245.1 |
| zstd -3 (per column) | 8.58 | 5.7x | 40.2 | 7.53 | 6.5x | 42.5 |
| DuckDB 2.0 file (ALP for doubles) | 9.28 | 5.3x | 41.9 | 7.44 | 6.6x | 40.1 |
| Parquet, pyarrow defaults (zstd) | 9.72 | 5.0x | 52.9 | 8.59 | 5.7x | 55.3 |
| Blosc2, shuffle and lz4 | 14.29 | 3.4x | 11.3 | 11.71 | 4.2x | 11.2 |
| raw columns | 49.00 | 1.0x | 6.1 | 49.00 | 1.0x | 6.4 |

- **Size.** On bars 15% (minutes) and 20% (seconds) smaller than Pcodec; on trades 23% (2025) and 19% (2024) smaller, and 1.7
  times smaller than xz. 1.6 to 3.6 times smaller than DuckDB, zstd and Parquet on bars and 2.9 to 3.6 times on trades. The
  declared schemas say what the table is (a bar's open steps from the previous close and its high and low from open and
  close; a trade's side, count and price are read together); each is a few lines of `ccftable.words`, and `bench/` holds
  them. A schema from `ccftable.infer(table)` needs no declaration and is about Pcodec's size: equal on one-second bars, 2
  to 4% larger on the others.
- **Speed.** Single-thread decode is 17 to 24 ns a row. On bars it is Pcodec's speed or up to 1.3 times faster. On trades the
  declared schema is 1.4 times slower than Pcodec, because its context model is what buys the 20% (the `infer` schema takes 0.9 to 1.3 times Pcodec's time and is
  2 to 4% larger). Only Blosc2 with lz4 decodes faster than ccftable: twice as fast on minute bars and on trades and equally
  fast on second bars, at 3.8 to 5.9 times the size. A call that reads many files shares one thread pool:
  8 workers decode 7 to 8 ns a bar and 11 ns a trade.
- **Why.** Prices and quantities are short decimals, so each column is stored as integers on its decimal grid and coded as a
  step from the value the table predicts. A codec that finds the grid (this one, Pcodec, ALP) wins; XOR schemes such as
  Gorilla do not, on binary doubles.
- **Where it does not hold.** One instrument; data without a decimal grid (random floats, measured signals) stores exactly
  but gains less. The other codecs ran per column over the whole series and ccftable per file (a month of bars, a day of
  trades), as an archive holds them, which favours them. Lastra, Chimp, Elf and kdb+ were not measured. Gorilla is a plain C
  reference, not a tuned one. Decode times are the best of 5 runs (3 on the seconds) from memory, the single-thread rows
  pinned to one core of an i7-11700F (`ccftable.isa()` is `v4` there); differences under about 30% are ties, and the raw
  floor on seconds is slow because it allocates 1.5 GB. `infer` stores a flag column as 64-bit integers and reads it back as
  `int64`; the others return the type they were given. Two bar months (2017-12 and 2018-02) have stamps off the interval
  grid after an exchange restart and use the bars preset with a unit step.

Every row of every table, with xz, zstd -19, lz4hc and Gorilla, is in [bench/results/](bench/results/). Reproduce it on the
public archive (the seconds are `urls 1s 2023-01 2023-12` and `REPS=3`; the trades are `bench/binance_trades.py`, which
takes days, for example `urls 2025-06-02 2025-06-06`, and `columns zips/ columns/ticks-us`):

```
python bench/binance_klines.py urls 1m 2017-08 2024-12 > urls.txt && aria2c -i urls.txt -d zips/1m
python bench/binance_klines.py columns zips/1m columns/1m
REPS=5 taskset -c 5 python bench/compare_codecs.py columns/1m 1m.jsonl --only "1 thread"
python bench/compare_codecs.py columns/1m 1m.jsonl --only "8 workers"
python bench/table.py "1 min=1m.jsonl" "1 s=1s.jsonl"
```

The versions measured: pcodec 1.1.0, blosc2 4.16.1, duckdb 2.0.1, zstandard 0.25.0, lz4 4.4.5, pyarrow 23.0.1, numpy 2.4.6,
ccftable 0.1.0; each result record carries the codec's name, ccftable's version and the instruction set it ran.

```
pip install ccftable --find-links https://github.com/fkxxyz/ccftable/releases/expanded_assets/v0.2.0
# Python 3.9+, numpy. Wheels: Linux (x86-64, aarch64), macOS (arm64), Windows. Elsewhere pip builds the source archive
# (a C++20 compiler and CMake). Replace v0.2.0 with the release you want; the package is not on PyPI.
```

```python
import numpy as np
import ccftable
from ccftable import presets

rows = 100_000
t = 1_700_000_000_000 + 60_000 * np.arange(rows, dtype=np.int64)
close = np.round(100 + np.cumsum(np.random.default_rng(0).normal(0, 0.05, rows)), 2)
table = {"timestamp": t, "open": close, "high": np.round(close + 0.05, 2), "low": np.round(close - 0.05, 2), "close": close,
         "volume": np.round(np.random.default_rng(1).exponential(10, rows), 1)}

# Write: a preset states the schema of bars (or write your own, or let ccftable.infer(table) choose one).
ccftable.write("bars.ccf", presets.ohlcv(interval=60_000), table)

# Read: lazily opened, only what you ask for is decoded.
f = ccftable.open("bars.ccf")
print(f.rows, f.index_name, f.nbytes)
first, stop = f.range_rows(t[1000], t[2000])            # rows whose index value is in [t[1000], t[2000])
part = f.read(["timestamp", "close"], first, stop)      # a dict of numpy arrays
assert np.array_equal(part["close"], close[1000:2000])
```

Many files at once share one thread pool: `ccftable.read_many([ccftable.Request(f, ["close"], 0, 500) for f in files])`.
`read(..., out=a_structured_array)` fills a numpy structured array in place, whatever its field order and padding.

An archive of many small tables is read at a disk's seek rate, so a container keeps many files in one, each in a numbered
slot (an hour, a day, a symbol: the application says what a number stands for). A file is stored in it unchanged, opened
in place from the mapping, and a writer that dies leaves the container readable. One writer at a time; the format has no lock.

```python
import numpy as np
import ccftable
hour = {"timestamp": 1_700_000_000_000 + 1000 * np.arange(3600, dtype=np.int64), "close": np.round(np.linspace(100, 101, 3600), 2)}
ccftable.create_container("day.ccfc", 24)                       # 24 empty slots
ccftable.put_segment("day.ccfc", 7, ccftable.dumps(ccftable.infer(hour), hour))   # the file, put in slot 7
with ccftable.open_container("day.ccfc") as day:
    assert day.filled() == [7] and day.open(8) is None          # a slot is a file, or empty
    assert np.array_equal(day.open(7).read()["close"], hour["close"])
    print(day.verify())                                         # every slot, the segments and their files
```

`put_segment` makes the file durable twice per segment. A writer that holds every segment (a migration, a rewrite that drops
dead bytes) uses `ccftable.write_container("day.ccfc", 24, ((slot, data) for slot, data in segments))` instead: the segments are
taken one at a time from any iterable, one flush covers them all, and the container replaces the one at the path whole or not at all.

Speed: the decode loops run on the newest instructions the CPU has, chosen when the library loads: AVX2 and BMI2 (CPUs from
2013), and AVX-512 for the byte-plane pass on CPUs that have AVX512_VBMI2. One wheel is therefore fast everywhere, and
`ccftable.isa()` says which one runs (`"baseline"`, `"v3"` or `"v4"`). Every one gives the same bits; `CCF_ISA=baseline|v3|v4`
in the environment caps the choice. On a CPU with them, decoding is 6 to 10% faster than the baseline build and within a
few percent of a build for that machine (`CCF_MARCH=native pip install git+https://github.com/fkxxyz/ccftable`), which is no longer
needed for speed.

Command line: `python -m ccftable info FILE`, `verify FILE...` (a container too), `export FILE -o out.csv`, `pack in.csv out.ccf`.

Documents: [spec/](spec/) is the format (any implementation can read it; [spec/conformance/](spec/conformance/) is the
test corpus), [docs/design.md](docs/design.md) explains the design, [docs/roadmap.md](docs/roadmap.md) what remains.
The library behind the package is C++20 with a C interface (`core/include/ccf.h`) and one pinned zstd, built in.

License: Apache-2.0.
