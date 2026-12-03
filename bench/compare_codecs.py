"""Size and decode speed of ccftable against other lossless codecs, on OHLCV bars.

    python bench/binance_klines.py columns zips/ columns/1m/          # the data (see that script)
    REPS=5 taskset -c 5 python bench/compare_codecs.py columns/1m/ results/1m.jsonl --only "1 thread"
    python bench/compare_codecs.py columns/1m/ results/1m.jsonl --only "8 workers"

A directory holds one NPZ a month with the columns timestamp (int64), open, high, low, close and volume (float64):
48 bytes a bar raw. Every codec encodes the six columns; `ccftable` writes one file a month, as an archive would hold
them, and the others one blob a column over all months, which favours them. A decode returns the six columns as numpy
arrays and is compared bit for bit with the input. Prints and appends one JSON line a codec.

Needs: numpy, ccftable, zstandard, lz4, pyarrow, pcodec, blosc2, duckdb, and gcc for the Gorilla reference (gorilla.c).
Scratch files go to $CODEC_WORK (default /tmp/ccf-compare).
"""

import ctypes
import glob
import json
import lzma
import os
import platform
import subprocess
import sys
import time
from importlib.metadata import version
from pathlib import Path

import numpy as np

import ccftable

HERE = Path(__file__).resolve().parent
WORK = Path(os.environ.get("CODEC_WORK", "/tmp/ccf-compare"))
SOURCE, OUT = Path(sys.argv[1]), sys.argv[2]
ONLY = sys.argv[sys.argv.index("--only") + 1].split(",") if "--only" in sys.argv else None
REPS = int(os.environ.get("REPS", "5"))
ORDER = ["timestamp", "open", "high", "low", "close", "volume"]
FLOATS = ORDER[1:]
NAME = SOURCE.resolve().name

months = sorted(glob.glob(f"{SOURCE}/*.npz"))
loaded = [np.load(m) for m in months]
cols = {n: np.concatenate([d[n] for d in loaded]) for n in ORDER}
del loaded
N = cols["timestamp"].size
RAW = 48 * N


def dtype(n):
    return np.int64 if n == "timestamp" else np.float64


def same(d):
    for n in ORDER:
        a, b = cols[n], np.asarray(d[n])
        if a.shape != b.shape or a.dtype != b.dtype:
            return False
        if a.dtype == np.float64:
            if not np.array_equal(a.view(np.uint64), b.view(np.uint64)):
                return False
        elif not np.array_equal(a, b):
            return False
    return True


def timed(fn, reps):
    best, last = float("inf"), None
    for _ in range(reps):
        t = time.perf_counter()
        last = fn()
        best = min(best, time.perf_counter() - t)
    return best, last


C = []


def add(name, enc, dec):
    C.append((name, enc, dec))


def per_column(encode, decode):
    """A codec of one array, applied to each column: (enc, dec) over a list of blobs."""

    def enc():
        blobs = [encode(cols[n]) for n in ORDER]
        return blobs, sum(map(len, blobs))

    def dec(blobs):
        return {n: decode(b, dtype(n)) for n, b in zip(ORDER, blobs)}

    return enc, dec


# ---- the floor, and the general-purpose codecs ----
add("raw columns (memcpy floor)", *per_column(lambda a: a.tobytes(), lambda b, dt: np.array(np.frombuffer(b, dt))))

import zstandard as zstd

for level in (3, 19):
    add(
        f"zstd -{level} per column",
        *per_column(
            lambda a, level=level: zstd.ZstdCompressor(level=level).compress(a.tobytes()),
            lambda b, dt: np.frombuffer(zstd.ZstdDecompressor().decompress(b), dt),
        ),
    )

import lz4.block as lb

add(
    "lz4 per column",
    *per_column(lambda a: lb.compress(a.tobytes(), store_size=True), lambda b, dt: np.frombuffer(lb.decompress(b), dt)),
)
add(
    "lz4hc -9 per column",
    *per_column(
        lambda a: lb.compress(a.tobytes(), store_size=True, mode="high_compression", compression=9),
        lambda b, dt: np.frombuffer(lb.decompress(b), dt),
    ),
)
add(
    "xz (LZMA2) -6 per column",
    *per_column(
        lambda a: lzma.compress(a.tobytes(), format=lzma.FORMAT_XZ, preset=6),
        lambda b, dt: np.frombuffer(lzma.decompress(b), dt),
    ),
)

# ---- Parquet ----
import pyarrow as pa
import pyarrow.parquet as pq

pa.set_cpu_count(1)
pa.set_io_thread_count(1)


def pq_enc(**kw):
    def enc():
        sink = pa.BufferOutputStream()
        pq.write_table(pa.table({n: cols[n] for n in ORDER}), sink, **kw)
        b = sink.getvalue()
        return b, b.size

    return enc


def pq_dec(b):
    t = pq.read_table(pa.BufferReader(b), use_threads=False)
    return {n: t.column(n).to_numpy() for n in ORDER}


add("Parquet, pyarrow defaults (zstd)", pq_enc(compression="zstd"), pq_dec)
add(
    "Parquet tuned (delta ts, byte-stream-split floats, zstd)",
    pq_enc(
        compression="zstd",
        use_dictionary=False,
        column_encoding={"timestamp": "DELTA_BINARY_PACKED", **{n: "BYTE_STREAM_SPLIT" for n in FLOATS}},
    ),
    pq_dec,
)

# ---- Pcodec ----
import pcodec
import pcodec.standalone as pcs

add(
    "Pcodec (per column)",
    *per_column(
        lambda a: pcs.simple_compress(a, pcodec.ChunkConfig()), lambda b, dt: np.asarray(pcs.simple_decompress(b))
    ),
)

# ---- Blosc2 ----
import blosc2

for codec, clevel, label in (
    (blosc2.Codec.ZSTD, 5, "Blosc2 shuffle + zstd -5"),
    (blosc2.Codec.LZ4, 9, "Blosc2 shuffle + lz4 -9"),
):
    add(
        label,
        *per_column(
            lambda a, codec=codec, clevel=clevel: blosc2.compress2(
                a, typesize=8, codec=codec, clevel=clevel, filter=blosc2.Filter.SHUFFLE, nthreads=1
            ),
            lambda b, dt: np.frombuffer(blosc2.decompress2(b, nthreads=1), dt),
        ),
    )

# ---- DuckDB (ALP for doubles) ----
import duckdb

DUCK = WORK / "duck"
DUCK.mkdir(parents=True, exist_ok=True)


def duck_enc():
    path = DUCK / f"{NAME}.duckdb"
    for p in (path, Path(f"{path}.wal")):
        p.unlink(missing_ok=True)
    con = duckdb.connect(str(path))
    con.execute("PRAGMA threads=1")
    con.register("src", pa.table({n: cols[n] for n in ORDER}))
    con.execute("CREATE TABLE bars AS SELECT * FROM src")
    con.execute("CHECKPOINT")
    con.close()
    return str(path), path.stat().st_size


def duck_dec(path):
    con = duckdb.connect(path, read_only=True)
    con.execute("PRAGMA threads=1")
    r = con.execute("SELECT * FROM bars").fetchnumpy()
    con.close()
    return {n: np.asarray(r[n]) for n in ORDER}


add("DuckDB file (ALP for doubles)", duck_enc, duck_dec)


# ---- Gorilla (C reference) ----
def gorilla_lib():
    WORK.mkdir(parents=True, exist_ok=True)
    so = WORK / "libgorilla.so"
    if not so.exists() or so.stat().st_mtime < (HERE / "gorilla.c").stat().st_mtime:
        subprocess.run(["gcc", "-O2", "-shared", "-fPIC", "-o", str(so), str(HERE / "gorilla.c")], check=True)
    lib = ctypes.CDLL(str(so))
    P, S = ctypes.c_void_p, ctypes.c_size_t
    lib.enc_xor.argtypes = lib.enc_ts.argtypes = [P, S, P]
    lib.enc_xor.restype = lib.enc_ts.restype = S
    lib.dec_xor.argtypes = lib.dec_ts.argtypes = [P, S, P]
    return lib


LIB = gorilla_lib()


def gor_enc():
    blobs = []
    for n in ORDER:
        a = cols[n]
        out = np.zeros(a.size * 10 + 64, np.uint8)
        if n == "timestamp":
            size = LIB.enc_ts(a.ctypes.data, a.size, out.ctypes.data)
        else:
            size = LIB.enc_xor(a.view(np.uint64).ctypes.data, a.size, out.ctypes.data)
        blobs.append((out[: size + 16].copy(), size))  # 16 zero bytes of read padding
    return blobs, sum(size for _, size in blobs)


def gor_dec(blobs):
    res = {}
    for n, (buf, _) in zip(ORDER, blobs):
        if n == "timestamp":
            out = np.empty(N, np.int64)
            LIB.dec_ts(buf.ctypes.data, N, out.ctypes.data)
        else:
            out = np.empty(N, np.uint64)
            LIB.dec_xor(buf.ctypes.data, N, out.ctypes.data)
            out = out.view(np.float64)
        res[n] = out
    return res


add("Gorilla (C reference: XOR, delta-of-delta)", gor_enc, gor_dec)

# ---- ccftable: one file a month ----
from ccftable import presets

CCF = WORK / "ccf" / NAME
SIZES = [np.load(m)["timestamp"].size for m in months]
STEP = int(np.median(np.diff(np.load(months[len(months) // 2])["timestamp"])))  # the bar interval, in time stamp units


def ccf_enc(label, schema_of):
    def enc():
        directory = CCF / label
        directory.mkdir(parents=True, exist_ok=True)
        paths = []
        for m in months:
            d = np.load(m)
            table = {n: d[n] for n in ORDER}
            path = directory / (Path(m).stem + ".ccf")
            ccftable.write(path, schema_of(table), table)
            paths.append(str(path))
        return paths, sum(os.path.getsize(p) for p in paths)

    return enc


def ccf_dec(workers):
    def dec(paths):
        out = {n: np.empty(N, dtype(n)) for n in ORDER}
        requests, offset = [], 0
        for path, rows in zip(paths, SIZES):
            slices = {n: out[n][offset : offset + rows] for n in ORDER}
            requests.append(ccftable.Request(ccftable.open(path), ORDER, 0, rows, False, slices))
            offset += rows
        ccftable.read_many(requests, workers=workers)
        return out

    return dec


def bars_preset(table):
    """The bars preset. A month whose time stamps are not all multiples of the interval (an exchange restarted off the
    grid) counts its steps in the unit instead: stored exactly, but the stamp column saves less on that month."""
    aligned = not (table["timestamp"] % STEP).any()
    return presets.ohlcv(interval=STEP, step=None if aligned else 1)


for label, schema_of in (("bars preset", bars_preset), ("inferred schema", ccftable.infer)):
    add(f"ccftable, {label}, 1 thread", ccf_enc(label, schema_of), ccf_dec(1))
    add(f"ccftable, {label}, 8 workers", ccf_enc(label, schema_of), ccf_dec(8))

# ---- run ----
def cpu_model():
    try:
        return next(l.split(":", 1)[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name"))
    except (OSError, StopIteration):
        return platform.processor()


VERSIONS = {
    "ccftable": version("ccftable"),
    "isa": ccftable.isa(),
    "python": platform.python_version(),
    "cpu": cpu_model(),
}
with open(OUT, "a") as fh:
    for name, enc, dec in C:
        if ONLY and not any(k in name for k in ONLY):
            continue
        if name.startswith(("zstd -19", "xz")) and N > 10_000_000:
            continue  # minutes to encode, and the point is made on the smaller set
        t_enc, (payload, nbytes) = timed(enc, 1)
        t_dec, out = timed(lambda: dec(payload), REPS)
        rec = dict(
            dataset=NAME,
            bars=N,
            codec=name,
            bytes=int(nbytes),
            bytes_per_bar=round(nbytes / N, 4),
            ratio=round(RAW / nbytes, 3),
            enc_s=round(t_enc, 3),
            dec_s=round(t_dec, 4),
            dec_ns_per_bar=round(t_dec / N * 1e9, 2),
            bit_exact=same(out),
            **VERSIONS,
        )
        print(json.dumps(rec), flush=True)
        fh.write(json.dumps(rec) + "\n")
        del out
