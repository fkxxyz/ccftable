# Roadmap

**Status: remaining work of the design in [design.md](design.md).** Each step names what closes it. Delete a step when it
is closed and this file when none is left. Estimates are guesses.

1. **M3, the first CI run.** The hardening is written and passes locally on x86-64 Linux (sanitizers, TSan, four fuzz
   targets, the Windows branch of the build), but `.github/workflows/` has never run: the repository has no remote yet.
   Needs one decision from the maintainer: where the repository is published. Then run `ci.yml` and `fuzz.yml` and fix
   what aarch64, macOS, manylinux (cibuildwheel, configured in `pyproject.toml`) and Windows show. Closed when `ci.yml` is
   green on the tier 1 platforms and one nightly fuzz run finds nothing.
2. **M4, release.** TestPyPI then PyPI, README, the benchmark against Pcodec, Parquet and Lastra. Closed by a clean
   environment running the README example.

The application's switch to this package is tracked in the application's repository.

## Known gaps

- The core's decode matches the reference codec at equal build flags (1.04 to 1.3 times its speed on 11 real files, sizes
  within 0.01%), and trails a native build by the baseline's cost; `bench/` holds only `infer_vs_planes.py`, so the
  decode figures come from a throwaway script over the application's files and are recorded in the application's
  evidence; M4 replaces both with a recipe over public data.
- A file open parses its declaration and builds its tables every time; the cache keyed by declaration that a store of
  thousands of files with a handful of declarations wants is not written. Measure on the migration before adding it.
- The writer counts symbols in dense per-context tables (up to about 1.5 GB at the largest declared contexts and
  alphabet), and the spec's limits let a hostile model ask a reader for 1 GiB of tables and a book chunk for several GiB
  of map. A sparse count and tighter limits wait for a user who declares such columns.
- Windows (MSVC), aarch64 and macOS builds and every workflow are unverified: the machine has no MSVC, no cross compiler
  (its system disk has too little room to install one) and no manylinux image.
- Fuzzing so far is local, on x86-64: about 20 million executions over `fuzz_open`, `fuzz_frames`, `fuzz_schema` and
  `fuzz_encode` (15 minutes each, on 2 to 8 workers) found nothing. The coders see hostile bytes only through
  `fuzz_frames` and `engine_test`; the codec's own negative tests port the second reader's mutations. The copies
  of the decode loops (x86-64-v3, and AVX-512 for the byte-plane pass) were then run on their own: sanitizers and TSan on
  every test, and a minute on each target in every mode (2 million executions), found nothing.
- Another public format with the same niche exists (Lastra; tparquet with pcodec); the benchmark must show where this
  one stands.
