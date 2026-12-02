# Roadmap

**Status: remaining work of the design in [design.md](design.md).** Each step names what closes it. Delete a step when it
is closed and this file when none is left. Estimates are guesses.

1. **M2, the binding** (2 to 3 days). The Python package, the CLI, the presets, `py3-none-<platform>` wheels. The minimal binding that
   the core's gates run through exists (`bindings/python/src/ccftable`, cffi, `open`, `read`, `write`); M2 adds the
   packaging, the generated word helpers, the presets, the CLI and `infer`. Decide the x86-64 level: the baseline wheel
   decodes 15 to 20% slower than a `-march=native` build on byte-plane tables, so either a runtime-dispatched wider
   decode (measure it) or a documented source build for speed. Closed when the README example runs from an installed
   wheel, and `infer` is either measured better than plain `planes` on three datasets or promises only `planes`.
2. **M3, hardening** (2 days and what it finds). Sanitizers, fuzzing, aarch64 and macOS in CI, Windows assessed. Closed
   when a nightly fuzz run finds nothing new and every defect found is in the negative corpus.
3. **M4, release.** TestPyPI then PyPI, README, the benchmark against Pcodec, Parquet and Lastra. Closed by a clean
   environment running the README example.

The application's switch to this package is tracked in the application's repository.

## Known gaps

- The core's decode matches the reference codec at equal build flags (1.04 to 1.3 times its speed on 11 real files, sizes
  within 0.01%), and trails a native build by the baseline's cost; `bench/` does not exist yet, so the figures come from
  a throwaway script over the application's files and are recorded in the application's evidence.
- A file open parses its declaration and builds its tables every time; the cache keyed by declaration that a store of
  thousands of files with a handful of declarations wants is not written. Measure on the migration before adding it.
- The writer counts symbols in dense per-context tables (up to about 1.5 GB at the largest declared contexts and
  alphabet), and the spec's limits let a hostile model ask a reader for 1 GiB of tables and a book chunk for several GiB
  of map. A sparse count and tighter limits wait for a user who declares such columns.
- The quality of `infer` is unknown; M2 measures it before it is promised.
- Windows and aarch64 builds and the fuzz results are unverified.
- Another public format with the same niche exists (Lastra; tparquet with pcodec); the benchmark must show where this
  one stands.
