# Design

**Status: implemented, tested by CI on every tier and released ([roadmap.md](roadmap.md) holds what remains).** The format itself is `spec/`; this document is the architecture
of what implements it and how it is built, tested and shipped.

## Layers

Dependencies point one way: `spec/` ← `core/` ← `bindings/` (Python first). An application depends on a binding.

| Layer | Owns | Knows nothing of |
| --- | --- | --- |
| `spec/` | the bytes, the vocabulary's meaning, the conformance corpus | any implementation |
| `core/` (`libccf`, C++20, C ABI) | the whole format: header, section, index, read planning, encoding with its read-back check, the head, slots and walk of a container, validation of untrusted input | Python, numpy, any application concept (bar, vendor, millisecond, coverage) |
| `bindings/python` | marshalling arrays, the typed Python surface, presets, CLI | any word: it reads the vocabulary from the core |
| the application | its declarations, its metadata keys, its paths | any byte |

## The core

```
core/include/ccf.h        the only public header: a C subset that cffi can parse
core/src/layout/          the layout of one file: header, index, section, metadata, CRC, every check of untrusted input
core/src/container/       a container of many files: head and slots, the walk of its segments, the writer's plan (bytes only)
core/src/schema/          the vocabulary table, wire and JSON forms of a schema, combination rules
core/src/codec/           value, predict (anchor, book), code (planes, tans), features, frames, the model
core/src/engine/          open (the layers' joint checks), range selection, batched parallel read, verify, encode,
                          the verification of a container and the plan of a put (a segment is read as a file)
core/src/api.cpp          extern "C" wrappers only
core/third_party/zstd/    a pinned zstd release (1.6.0), BSD licensed, built into the library
```

Each directory is an object library of its own, so a test links only the layers it needs. The codec knows no file layout and
no threads; the engine plans (which chunks, which columns a wanted column drags in) and schedules.

### The vocabulary is one table

A row (`core/src/schema/vocabulary.cpp`) is the only statement of a word: slot, name, summary, typed parameters (type,
ranges, default, required, alias such as `grid: "block"`, whether a column reference may name the column itself), its
`rules` as data (a `when` test and one `then` test, with the spec's rule number), the stored and value types, and the
two conversions between parameters and the runtime column: `apply` and `emit`. Everything else derives from it:

- the wire parse and write of a declaration, one generic routine that applies ranges, defaults and the refusal of
  unknown parameters;
- the JSON parse and write of a schema;
- the vocabulary JSON (`ccf_vocabulary`), the generated reference `spec/vocabulary.md`, the Python word helpers and
  their `.pyi`;
- the legal-combination matrix and the round-trip cases.

The runtime `Column` that the decode loops read is flat for speed and is filled by `apply` only. A parameter belongs to
the slot whose stage consumes it, so a rule between slots is a `requires` row, not code. Adding a word is one table row,
one kernel, one sentence in the spec and one generated conformance file; it edits no header and no binding.

### Public ABI

Twenty-four functions over fixed structures that never grow with a word (`core/include/ccf.h` is the contract):

```
ccf_abi_version  ccf_last_error  ccf_isa  ccf_free
ccf_vocabulary  ccf_schema_normalize  ccf_encode
ccf_open  ccf_close  ccf_file_info  ccf_file_column  ccf_file_schema  ccf_file_metadata_count  ccf_file_metadata
ccf_file_index_range  ccf_range_rows  ccf_read  ccf_verify
ccf_container_create  ccf_container_slots  ccf_container_slot  ccf_container_verify  ccf_container_plan_put
ccf_container_plan_add
```

`ccf_abi_version` is 3: it counts the functions, and a package needs the version it was written for. The six
container functions take the bytes of a whole container (a mapping the caller keeps alive) and are stateless, so a
container has no handle: `ccf_container_slot` says empty, filled or absent for one slot and gives the segment's offset and
length, which the caller opens with `ccf_open` on the bytes there, so a segment is read in place without a copy.
`ccf_container_verify` is the walk and every live segment decoded. The library never writes a file:
`ccf_container_plan_put` checks the segment and the container and says where to cut, where the segment goes and the 16
bytes of the slot, and the binding writes them in the order of the spec's "Writing" (the core keeps no POSIX call, and the
protocol is stated once, here, not in each binding). `ccf_container_plan_add` is the same plan for a container being
written whole, whose bytes the caller does not hold: given the slot count, the slot, the end of the segment before and the
segment, it checks the segment as `plan_put` does and says where the segment goes and the 16 bytes of its slot, so that
the offset and the alignment of a segment are computed in one place whichever way it is written. A slot's checksum that
differs is read once more before the slot is refused, because a writer may be writing it.
Every function returns a status (0 or a count; negative is one of the three error classes of the spec, a wrong call, or
an internal failure) and `ccf_last_error` gives the calling thread's message. `ccf_open` parses and checks without
decompressing a frame and does not copy: the caller keeps the bytes alive. A handle is immutable, so any number of
threads may use one.

`ccf_read` takes a batch of items (file, row range, sinks), so one pool decodes the chunks of many files straight into
caller memory. A sink is a base pointer, a row stride and slots (column, offset, type, an integer multiplier): one sink
of a numpy structured array with a slot a field, or one sink an array for plain columns. An integer slot type receives the
stored integer (refused when it does not fit), `F64` the value the word states. A write takes the same two readings:
integer arrays are stored integers, `F64` arrays are values. A range of the index column is resolved to rows by
`ccf_range_rows`, in the index column's own unit. `workers` 0 means the number of cores, at most 8.

### Schema form

A schema crosses the ABI as JSON, the same text a person reads in `describe` and a document quotes. The core has a
small strict reader (integers, strings, arrays, objects, booleans; no floats, no duplicate keys, bounded depth). The
`predict` slot defaults to `none` and `code` to `planes`, flags are `true`/`false`, `grid` takes an integer or `"block"`,
a default parameter is omitted on output, and a feature of the column itself omits `source`. `ccf_schema_normalize` turns
any accepted text into the canonical one.

```json
{"index": "ts", "columns": [
  {"name": "ts",   "value": {"word": "instant", "unit": "ms"},
                    "predict": {"word": "anchor", "of": "ts"},
                    "code": {"word": "planes", "zigzag": true}},
  {"name": "open", "value": {"word": "int", "bytes": 8, "signed": true, "grid": "block"}},
  {"name": "high", "value": {"word": "int", "bytes": 8, "signed": true, "grid": "block"},
                    "predict": {"word": "anchor", "of": "open", "kind": "max", "other": "close", "lag": 0}}]}
```

### Limits of the first release

Numeric columns only; no nulls; a whole table is encoded in one call, because the model pass reads every row. Large
archives are many files.

## The Python package `ccftable`

```python
f = ccftable.open(path)                    # mmap, lazy: schema, rows, chunks, index_name, metadata, columns, nbytes
f.read(columns=None, start=0, stop=None, *, stored=False, out=None, workers=None)   # a dict of arrays
f.range_rows(lo, hi)                       # (start, stop) of the rows whose index value is in [lo, hi)
f.index_range                              # (first, last) value of the index column, or None; nothing is decoded
f.verify()
f.close()                                  # or `with ccftable.open(path) as f:`; releases the mapping at once
ccftable.read_many([Request(f, columns, start, stop, stored, out), ...])     # one pool for many files; the result's
                                           # `.chunks` is the number of chunks decoded
ccftable.write(path, schema, table, chunk_rows=0, metadata=None)  # atomic; dumps(...) returns the bytes
ccftable.create_container(path, slots)     # atomic; the slots are empty
c = ccftable.open_container(path)          # mmap: slots, nbytes, state(k), segment(k), open(k), filled(), verify(), close()
c.open(k)                                  # a File over the segment's bytes in the mapping, or None when the slot is empty
ccftable.put_segment(path, k, data)        # cut an unfinished append, append, fsync, write the slot, fsync; one writer
ccftable.write_container(path, slots, segments)   # `segments` yields (slot, bytes); one fsync; replaces a container at path
ccftable.words.value.int(bytes=8, grid="block") ...        # generated from the vocabulary at import
ccftable.presets.ohlcv(interval=...)   ccftable.presets.trades(price_grid=...)
ccftable.infer(table, index=None)          # a schema that stores the table exactly, byte planes only
ccftable.isa()                             # the instruction set the decode loops run on, see Build
python -m ccftable info | verify | export | pack     # info and verify also take a container
```

- `out=` takes a structured numpy array, each wanted column going to the field of its name whatever the field's offset,
  integer or float64 type and the array's stride, or a dict of contiguous arrays by column name (slices of one big array,
  say). Without `out` a column is a contiguous array of its own.
- An `int` word reads as `float64` (stored over 10^grid) and `stored=True` reads the stored integers; `ordinal` and
  `instant` read as `int64`. A table written from integer arrays holds stored integers, from `float64` arrays values.
- A container is read as it was when it was opened: a segment put since is `absent` (`segment` and `open` give None)
  until it is opened again, and `verify` of a container opened by path looks once more at the file when it refuses and the
  length changed. `put_segment` refuses a segment that is not a file and a container damaged outside the slot it writes.
- Errors: `CcfError` (a `ValueError`) with `FormatError`, `SchemaError`, `DataError` (the classes of `spec/format.md`) and `ArgumentError`.
- Reads release the GIL. `workers=None` means the number of cores, at most 8.
- A preset's output never changes within a major version; a new variant is a new function. `trades` is 8% smaller than
  plain byte planes on a day of real ticks.
- `infer` stores a float column on the smallest decimal grid that holds every value exactly (at most 12 places) and
  otherwise as its bit pattern, an integer column as `ordinal`, and a column as steps from the previous row when that is
  cheaper. It is 0.39 to 0.67 of the size of the naive schema (every column plain, floats as bit patterns) on four real
  tables, and it is not modelled: use a preset or write the schema when the shape is known.
- Error messages say what the declaration states and what the format needs, never "this build does not support".
- The pandas and Arrow conversions are one line each (`pd.DataFrame(f.read())`) and are not part of the package.

## Repository

```
README.md  AGENTS.md  LICENSE(Apache-2.0)
spec/            format.md declaration.md tans.md container.md vocabulary.md(generated) conformance/ (container/)
core/            see above, with core/tests
pyproject.toml   the package (scikit-build-core builds `core/` into it)
bindings/python/ src/ccftable/  tests/
bench/           the comparison with other codecs on public bars and trades (`compare_codecs.py`, `binance_klines.py`,
                 `binance_trades.py`, `table.py`, `results/`)
                 and `infer_vs_planes.py`
tools/           the corpus generators, the second reader (files and containers), the vocabulary reference and the fuzz seeds
docs/            design.md  roadmap.md
```

## Build and distribution

- `pyproject.toml` at the repository root; CMake and scikit-build-core, `wheel.py-api = "py3"`: a wheel tagged `py3-none-<platform>` per platform, the same for
  every Python, because the library is loaded with cffi and touches no Python ABI.
- C++20, hidden symbols, little-endian only (a `static_assert`), `-O3 -funroll-loops -ffp-contract=off` (a stored value
  must not depend on a fused multiply-add). x86-64 builds default to `-march=x86-64-v2` (SSE4.2 and POPCNT, CPUs from
  2009; `CCF_MARCH` overrides it); aarch64 uses the default. `CCF_SYSTEM_ZSTD=ON` links the distribution's libzstd instead
  of the vendored copy.
- **Copies of the hot loops, chosen at load.** Two source files carry almost all decode time, the modelled-column loop
  (`tans_decode.cpp`) and the byte-plane pass (`planes_decode.cpp`). Each is compiled again for newer x86-64 CPUs
  (`core/src/codec/isa.hpp`): a copy for x86-64-v3 (AVX2, BMI, BMI2, FMA, MOVBE: CPUs from 2013) runs where the CPU has
  all of those, and a copy of the byte-plane pass for x86-64-v4 (AVX-512) runs where the CPU also has AVX512_VBMI2, which
  leaves out the Skylake-SP and Cascade Lake servers whose clocks drop under AVX-512 load. One wheel is therefore fast
  everywhere. `ccf_isa()` says which copy runs and `CCF_ISA=baseline|v3|v4` caps the choice. Every copy is one source
  and gives the same bits, and every test, the sanitizers and the fuzz targets run in every mode (gates 4 and 5). A build
  that already targets v3 or newer (`CCF_MARCH=native`) has fewer copies. The measured gain is 6 to 10% on real files
  against the baseline, with its inputs recorded in the application's evidence ([roadmap.md](roadmap.md)).
- The library is linked statically against libstdc++ and exports only the twenty-four `ccf_` functions (a version script),
  so the wheel depends on libc alone and cannot clash with the application's zstd.
- Tier 1 (tested, wheels): manylinux x86_64, manylinux aarch64, macOS arm64. Tier 2 (built and tested, not blocking): Windows
  x64 with MSVC, whose constructs (`always_inline`, the export attribute, GCC pragmas) sit behind macros in
  `core/src/common.hpp` and `api.cpp`, and whose flags have their own branch in `core/CMakeLists.txt`. No code of the
  core uses POSIX calls; the Python package maps files with `mmap`, which exists on Windows.
- Wheels by cibuildwheel on a `vX.Y.Z` tag (`release.yml`), attached to a GitHub release with the source archive; PyPI
  (trusted publishing, TestPyPI first) would be one more job when wanted. Semantic versions for the package and the
  ABI; the format has its own `version`.
- Compiler-specific constructs live behind macros in one header; no application include path leaks into the core.

## Gates

1. **Conformance corpus** (`spec/conformance/`): every word and parameter edge, each file with its schema and a digest of
   every column's values. Frozen: files are appended, never regenerated. Shipped in the source distribution for other
   implementations. `tools/second_reader/` is a Python decoder written from the spec alone: it decodes the corpus, and
   its scripts mutate files and check each is refused as the spec says; it is the spec's executable twin and the seed of
   the negative corpus. The containers of the corpus (`spec/conformance/container/`) hold corpus files unchanged, so a
   segment is checked by comparing bytes.
2. **Vocabulary-derived round trip**: every word, every parameter edge, every legal combination.
3. **Negative corpus**: every malformed file is refused with its error class and never crashes. For containers the list
   is `CASES` of `tools/second_reader/mutations_container.py` (malformed heads, slots, walks and writes, each with what
   a reader or a writer must do): the second reader and the library (`test_container.py`) run the same list, and
   `container_test` adds the sweeps no list holds, under the sanitizers: every bit of the head and the slots flipped,
   every length the file could be cut to, every damaged byte of the segments.
4. **Sanitizers**: AddressSanitizer with UBSan (gcc) and ThreadSanitizer (clang) over every C++ test (`-DCCF_SANITIZE=`),
   each with `CCF_ISA` at `baseline`, `v3` and `v4`.
   `engine_test` reads every corpus file at several worker counts, in a batch, in windows and from eight threads at
   once, and writes each back at 1, 2 and 8 workers: the bytes must not depend on the thread count and must equal the
   corpus file.
5. **libFuzzer** (clang, `-DCCF_FUZZ=ON`): `fuzz_open` (any bytes as a file: open, verify, read a window, select a
   range; its mutator repairs the checksum and the lengths three times in four, or nothing behind them would run),
   `fuzz_frames` (any bytes as the body of one frame, wrapped in a valid zstd frame and put in place of a chunk of a corpus
   file, so every coder meets hostile input), `fuzz_schema` (any text: refused, or normalises to a fixed point), `fuzz_encode` (a schema and a table: refused,
   or written, read back and opened), `fuzz_container` (any bytes as a container: every slot read, each segment opened and
   verified, the container verified, a put and an add planned; its mutator repairs the header and slot checksums three times in four). A call may refuse; it may not crash, run out of memory, or return the internal
   status. Each target runs in every `CCF_ISA` mode. Seeds come from gate 1 (`tools/fuzz_seeds.py`), nightly runs are in `.github/workflows/fuzz.yml`, and every
   input that ever broke a target is kept in `core/fuzz/regressions/` and replayed by every CI run.
6. **Size and speed budget** on `bench/`: no release is larger or slower than the one before beyond declared noise.
   A pull request records the numbers; a release is blocked by them. A release reruns the bars and trades comparisons of `bench/`
   (Pcodec, Parquet, DuckDB, zstd and others; Lastra is still to add) and prints a ratio only beside the absolute
   figures it came from.
7. **Documentation**: the README example runs as a test; the generated reference is checked for freshness.
8. **Decode copies agree**: a Python test reads two tables (bars, and one holding every shape of the modelled loop) at 1
   to 300,000 rows under each `CCF_ISA` cap and requires identical digests of every column.

## Decisions

| Decision | Rejected | What would change it |
| --- | --- | --- |
| C++ core | A Rust rewrite: a regression risk on tuned kernels. The corpus allows a Rust reader later. | fuzzing finds more than expected |
| C ABI and cffi | pybind11 or nanobind: a wheel per Python version and one language | none |
| Schema as JSON | A struct array (each binding builds nested pointers); a Python writer of declaration bytes (a second parser) | none |
| Core owns the format | Python owning planning and framing (a second implementation of the format per binding) | none |
| Whole-table encode | Streaming append: the model needs every row | a user who needs streaming |
| A container's writer is a plan the binding carries out | The core writing the file (POSIX calls in a core that has none, and the protocol re-stated in each binding) | a second binding with its own file I/O that would restate the order |
| A container written whole is one function over an iterable of `(slot, bytes)`, each placed by `ccf_container_plan_add` and written as it comes, so a month of 40 MB segments is never in memory | A builder object with `add` and `commit` (a state that can be left half used); the binding computing offsets itself (the layout restated outside the core); a bulk call that takes every segment at once (all of them in memory) | a caller that must interleave other work between segments |
| `container` means many files in one; one file's layout is `layout` | Two meanings of one word in the spec and the code | none |
| Presets live in the package | An application-owned copy per user | presets need frequent change |
| Version 1 readable forever from the first release | A draft version: files from it cannot be told apart later | none |
| Two hot loops compiled again for newer CPUs and chosen at load | A wheel per CPU level; a source build for speed; copies of every decode function (no measurable gain beyond the two loops) | a function that profiles as hot |
| No scheduling for a specific core (`-mtune`), no AVX-512 copy of the modelled loop | `-mtune` as a function target stops the compiler inlining the helpers that were not tuned with it (45% slower); the AVX-512 copy of the modelled loop is slower than v3 | a measurement on another CPU |
