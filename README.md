# ccftable

A compact, exact, columnar file format for numeric tables, with a fast codec that reads straight into your arrays.

Each column is stored as integers on a decimal grid, as a step from a neighbouring value, entropy-coded in independent
chunks. A range read decodes only the chunks it touches, a decode splits across cores, and every value comes back
bit-exact. It is built for prices, quantities, time stamps and other short-decimal series; any other number is stored
exactly but gains less. The market data measured takes 8 to 33% of its raw size.

Scope: numeric columns only, no nulls, a whole table encoded in one call. Large archives are many files. A float
column on a decimal grid must hold exactly those decimals (`np.round(x, 2)`, not `x + 0.05`); a write that would alter a
value is refused, never stored approximately.

```
pip install git+https://github.com/fkxxyz/ccftable   # Python 3.9+, numpy; builds the C++ core (a C++20 compiler and CMake)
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

Speed: the decode loops run on the newest instructions the CPU has, chosen when the library loads: AVX2 and BMI2 (CPUs from
2013), and AVX-512 for the byte-plane pass on CPUs that have AVX512_VBMI2. One wheel is therefore fast everywhere, and
`ccftable.isa()` says which one runs (`"baseline"`, `"v3"` or `"v4"`). Every one gives the same bits; `CCF_ISA=baseline|v3|v4`
in the environment caps the choice. On a CPU with them, decoding is 6 to 10% faster than the baseline build and within a
few percent of a build for that machine (`CCF_MARCH=native pip install git+https://github.com/fkxxyz/ccftable`), which is no longer
needed for speed.

Command line: `python -m ccftable info FILE`, `verify FILE...`, `export FILE -o out.csv`, `pack in.csv out.ccf`.

Documents: [spec/](spec/) is the format (any implementation can read it; [spec/conformance/](spec/conformance/) is the
test corpus), [docs/design.md](docs/design.md) explains the design, [docs/roadmap.md](docs/roadmap.md) what remains.
The library behind the package is C++20 with a C interface (`core/include/ccf.h`) and one pinned zstd, built in.

License: Apache-2.0.
