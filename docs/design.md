# Design

**Status: approved target design (2026-12-02); no code has landed.** The format itself is `spec/`; this document is the
architecture of what implements it and how it is built, tested and shipped.

## Layers

Dependencies point one way: `spec/` ← `core/` ← `bindings/` (Python first). An application depends on a binding.

| Layer | Owns | Knows nothing of |
| --- | --- | --- |
| `spec/` | the bytes, the vocabulary's meaning, the conformance corpus | any implementation |
| `core/` (`libccf`, C++20, C ABI) | the whole format: header, section, index, read planning, encoding with its read-back check, validation of untrusted input | Python, numpy, any application concept (bar, vendor, millisecond, coverage) |
| `bindings/python` | marshalling arrays, the typed Python surface, presets, CLI | any word: it reads the vocabulary from the core |
| the application | its declarations, its metadata keys, its paths | any byte |

## The core

```
core/include/ccf.h        the only public header: a C subset that cffi can parse
core/src/container/       header, index, section, metadata, CRC, every check of untrusted input
core/src/schema/          the vocabulary table, wire and JSON forms of a schema, combination rules
core/src/codec/           value, predict (anchor, book), code (planes, tans), features, frames
core/src/engine/          read planning, parallel decode, encode (model pass, frame pass, read-back)
core/src/api.cpp          extern "C" wrappers only
core/third_party/zstd/    a pinned zstd release, BSD licensed, built into the library
```

### The vocabulary is one table

A row is the only statement of a word: slot, name, summary, typed parameters (name, type, range, default, required), the
`requires` it states about other slots, the stored and value types, the two conversions between parameters and the
runtime column (`apply`, `emit`), and the kernel. Everything else derives from it:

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

About twelve functions over fixed structures that never grow with a word:

```
ccf_abi_version  ccf_vocabulary  ccf_schema_normalize  ccf_encode
ccf_open  ccf_close  ccf_file_info  ccf_file_column  ccf_file_schema  ccf_file_metadata
ccf_range_rows  ccf_read  ccf_verify
```

`ccf_open` parses and checks without decompressing a frame and does not copy: the caller keeps the bytes alive.
`ccf_read` takes a batch of items (file, columns, index range, destinations) so one pool decodes the chunks of many
files straight into caller memory. A destination is a base pointer, a row stride and slots (column, offset, type, an
integer multiplier); a binding derives it from a numpy structured dtype. The core keeps a small bounded cache of parsed
declarations keyed by their hash, because a store opens thousands of files with a handful of declarations. Calls hold no
global state a caller can see and may run concurrently.

### Schema form

A schema crosses the ABI as JSON, the same text a person reads in `describe` and a document quotes. The core has a
small strict reader (integers, strings, arrays, objects; no floats, no duplicate keys, bounded depth). The `predict`
slot defaults to `none` and `code` to `planes`; `grid` takes an integer or `"block"`.

```json
{"index": "ts", "columns": [
  {"name": "ts",   "value": {"word": "instant", "unit": "ms"},
                    "predict": {"word": "anchor", "of": "ts"}},
  {"name": "open", "value": {"word": "int", "bytes": 8, "signed": true, "grid": "block"}},
  {"name": "high", "value": {"word": "int", "bytes": 8, "signed": true, "grid": "block"},
                    "predict": {"word": "anchor", "of": "open", "kind": "max", "other": "close", "lag": 0}}]}
```

### Limits of the first release

Numeric columns only; no nulls; a whole table is encoded in one call, because the model pass reads every row. Large
archives are many files.

## The Python package `ccftable`

```python
f = ccftable.open(path)               # mmap, lazy
f.schema, f.rows, f.index_range, f.metadata        # no row is decoded
f.read(columns=None, start=None, stop=None, out=None, workers=None, scaled=True)
ccftable.read(path, ...)   ccftable.write(path, table, schema=None, metadata=None)
ccftable.words.int(bytes=8, grid="block") ...      # generated from the vocabulary at import
ccftable.presets.ohlcv(...)  ccftable.presets.trades(...)
ccftable.infer(table)                 # a schema that always works: planes
python -m ccftable info | schema | verify | export | convert
```

- `out=` takes a numpy array, structured or not; the destination is derived from its dtype and strides.
- Errors: `CcfError` with `FormatError`, `SchemaError`, `DataError` (the classes of `spec/format.md`).
- Reads run without the GIL. `workers=None` means `min(8, cores)`.
- Optional extras `ccftable[pandas]` and `ccftable[arrow]`.
- A preset's output never changes within a major version; a new variant is a new function.
- Error messages say what the declaration states and what the format needs, never "this build does not support".

## Repository

```
README.md  AGENTS.md  LICENSE(Apache-2.0)  SECURITY.md
spec/            format.md declaration.md tans.md vocabulary.md(generated) conformance/
core/            see above, with core/tests
bindings/python/ pyproject.toml  src/ccftable/  tests/
bench/           reproducible benchmark with a recipe for its public data
tools/           corpus, stub and reference generators
docs/            design.md  guide/
```

## Build and distribution

- CMake and scikit-build-core, `wheel.py-api = "py3"`: a wheel tagged `py3-none-<platform>` per platform, the same for
  every Python, because the library is loaded with cffi and touches no Python ABI.
- C++20, hidden symbols, little-endian only (a `static_assert`). x86-64 builds target `-march=x86-64-v2`
  (SSE4.2 and POPCNT, CPUs from 2009); aarch64 uses the default. A runtime-dispatched wider decode is added only on a
  measured gain.
- Tier 1 (tested, wheels): manylinux x86_64, manylinux aarch64, macOS arm64. Tier 2 (built when CI is green): Windows
  x64, which needs `always_inline` and the unroll pragma behind macros.
- Releases by cibuildwheel; PyPI by trusted publishing from CI, TestPyPI first. Semantic versions for the package and the
  ABI; the format has its own `version`.
- Compiler-specific constructs live behind macros in one header; no application include path leaks into the core.

## Gates

1. **Conformance corpus** (`spec/conformance/`): every word and parameter edge, each file with its schema and a digest of
   every column's values. Frozen: files are appended, never regenerated. Shipped in the source distribution for other
   implementations. `tools/second_reader/` is a Python decoder written from the spec alone: it decodes the corpus, and
   its scripts mutate files and check each is refused as the spec says; it is the spec's executable twin and the seed of
   the negative corpus.
2. **Vocabulary-derived round trip**: every word, every parameter edge, every legal combination.
3. **Negative corpus**: every malformed file is refused with its error class and never crashes.
4. **AddressSanitizer and UBSan** over gates 1 to 3.
5. **libFuzzer** targets for open, read and schema parsing, run nightly, seeded from gate 1.
6. **Size and speed budget** on `bench/`: no release is larger or slower than the one before beyond declared noise.
   A pull request records the numbers; a release is blocked by them. The benchmark compares against Pcodec, Parquet and
   Lastra, and prints a ratio only beside the absolute figures it came from.
7. **Documentation**: the README example runs as a test; the generated reference is checked for freshness.

## Decisions

| Decision | Rejected | What would change it |
| --- | --- | --- |
| C++ core | A Rust rewrite: a regression risk on tuned kernels. The corpus allows a Rust reader later. | fuzzing finds more than expected |
| C ABI and cffi | pybind11 or nanobind: a wheel per Python version and one language | none |
| Schema as JSON | A struct array (each binding builds nested pointers); a Python writer of declaration bytes (a second parser) | none |
| Core owns the format | Python owning planning and framing (a second implementation of the format per binding) | none |
| Whole-table encode | Streaming append: the model needs every row | a user who needs streaming |
| Presets live in the package | An application-owned copy per user | presets need frequent change |
| Version 1 readable forever from the first release | A draft version: files from it cannot be told apart later | none |
