"""Every copy of the decode loops (`ccftable.isa()`: "v4", "v3", "baseline") gives the same bits.

The library runs the newest copy the CPU supports and `CCF_ISA=baseline|v3|v4` caps the choice. A table is written once
(the writer checks it against its input), then read by one child process for each cap, and the digests of every column,
stored and as values, must be equal. On a CPU without the newer instructions the children simply run what it has.
"""

import hashlib
import os
import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest

import ccftable
from ccftable import presets, words as w

PACKAGE_PARENT = str(Path(ccftable.__file__).resolve().parent.parent)

READER = """
import hashlib, sys, ccftable
h = hashlib.sha256()
for path in sys.argv[1:]:
    with ccftable.open(path) as f:
        f.verify()
        for stored in (True, False):
            for name, array in f.read(stored=stored).items():
                h.update(name.encode()); h.update(array.tobytes())
print(ccftable.isa(), h.hexdigest())
"""


def cpu_level() -> str:
    """The newest copy /proc/cpuinfo says this CPU can run: the features of v3, and of v4 with AVX512_VBMI2 ("baseline"
    where there is no such file or the machine is not x86-64 Linux)."""
    if sys.platform != "linux" or os.uname().machine != "x86_64":
        return "baseline"
    try:
        flags = set(
            next(
                line
                for line in Path("/proc/cpuinfo").read_text().splitlines()
                if line.startswith("flags")
            ).split()
        )
    except (OSError, StopIteration):
        return "baseline"
    v3 = {"avx2", "bmi1", "bmi2", "fma", "movbe", "f16c"}
    v4 = {"avx512f", "avx512bw", "avx512cd", "avx512dq", "avx512vl", "avx512_vbmi2"}
    return "v4" if v3 <= flags and v4 <= flags else "v3" if v3 <= flags else "baseline"


def bars(rows, rng):
    close = np.cumsum(rng.integers(-30, 31, rows)) + 2_000_000
    open_ = np.concatenate(([close[0]], close[:-1])) + rng.integers(-3, 4, rows)
    return presets.ohlcv(interval=1000), {
        "timestamp": 1_600_000_000_000 + np.arange(rows, dtype=np.int64) * 1000,
        "open": open_ / 1e4,
        "high": (np.maximum(open_, close) + rng.integers(0, 20, rows)) / 1e4,
        "low": (np.minimum(open_, close) - rng.integers(0, 20, rows)) / 1e4,
        "close": close / 1e4,
        "volume": rng.integers(0, 10_000, rows) / 10,
    }


def modelled(rows, rng):
    """Every shape of the modelled loop: none, own step, another column's step, a book keyed by a column, a direct
    symbol and a rank, with and without neighbouring columns as context."""
    same = w.feature.same(source="t")
    stamp = (
        np.cumsum(rng.integers(0, 40, rows)).astype(np.int64) + 1_700_000_000_000_000
    )
    key = rng.integers(0, 6, rows).astype(np.int64)
    price = 100_000 + np.cumsum(rng.integers(-50, 51, rows)).astype(np.int64)
    schema = w.schema(
        [
            w.column(
                "t",
                w.value.instant("us"),
                w.predict.anchor("t"),
                w.code.tans_size_class(mantissa=1, state_bits=10),
                [w.feature.class_(radix=9, divisor=3, lag=1)],
            ),
            w.column(
                "side",
                w.value.int(bytes=1, signed=False),
                code=w.code.tans_direct(group=4, state_bits=10),
                features=[same],
            ),
            w.column(
                "key",
                w.value.int(bytes=8, signed=True),
                code=w.code.tans_size_class(mantissa=2, state_bits=10),
            ),
            w.column(
                "price",
                w.value.int(bytes=8, signed=True, grid=2),
                w.predict.anchor("price"),
                w.code.tans_size_class(mantissa=3, state_bits=10, zigzag=True),
                [same, w.feature.class_(radix=5, lag=1)],
            ),
            w.column(
                "mid",
                w.value.int(bytes=8, signed=True),
                w.predict.anchor("price", lag=0, sign=-1),
                w.code.tans_size_class(mantissa=2, state_bits=11, zigzag=True),
                [same],
            ),
            w.column(
                "level",
                w.value.int(bytes=8, signed=True),
                w.predict.book("key", recent=4),
                w.code.tans_rank(mantissa=3, state_bits=11, zigzag=True),
                [same],
            ),
            w.column(
                "size",
                w.value.int(bytes=8, signed=True, grid=3),
                code=w.code.tans_rank(mantissa=3, state_bits=11),
                features=[same],
            ),
        ],
        index="t",
    )
    return schema, {
        "t": stamp,
        "side": rng.integers(0, 2, rows).astype(np.uint8),
        "key": key,
        "price": price,
        "mid": price + rng.integers(-3, 4, rows),
        "level": 1000 + key * 7 + rng.integers(-2, 3, rows).cumsum() % 50,
        "size": rng.integers(1, 40, rows).astype(np.int64) * 10,
    }


@pytest.mark.parametrize("rows", [1, 2, 17, 1000, 300_000])
@pytest.mark.parametrize("make", [bars, modelled])
def test_both_copies_read_the_same_bits_the_writer_was_given(tmp_path, make, rows):
    schema, columns = make(rows, np.random.default_rng(rows))
    path = tmp_path / "table.ccf"
    path.write_bytes(ccftable.dumps(schema, columns, chunk_rows=100_000))

    def read(**env):
        # `CCF_ISA` is the test's to set: whatever this process was started with does not leak into the default read.
        base = {k: v for k, v in os.environ.items() if k != "CCF_ISA"}
        out = subprocess.run(
            [sys.executable, "-c", READER, str(path)],
            env={**base, "PYTHONPATH": PACKAGE_PARENT, **env},
            capture_output=True,
            text=True,
            check=True,
        ).stdout.split()
        return out

    reads = {cap: read(CCF_ISA=cap) for cap in ("baseline", "v3", "v4")}
    default = read()
    # A machine that can run a copy must run it here, or this test would compare a copy with itself.
    assert default[0] == cpu_level()
    assert reads["baseline"][0] == "baseline"
    assert reads["v3"][0] == ("baseline" if cpu_level() == "baseline" else "v3")
    assert reads["v4"][0] == cpu_level()
    assert {digest for _, digest in [default, *reads.values()]} == {default[1]}
