# Roadmap

**Status: remaining work of the design in [design.md](design.md).** Each step names what closes it. Delete a step when it
is closed and this file when none is left.

1. **The first CI run.** The hardening is written and passes locally on x86-64 Linux (sanitizers, TSan, four fuzz
   targets, the Windows branch of the build), but `.github/workflows/` has never run: the repository has no remote yet.
   Needs one decision from the maintainer: where the repository is published. Then run `ci.yml` and `fuzz.yml` and fix
   what aarch64, macOS, manylinux (cibuildwheel, configured in `pyproject.toml`) and Windows show. Closed when `ci.yml` is
   green on the tier 1 platforms and one nightly fuzz run finds nothing.
2. **The release.** TestPyPI then PyPI, and the benchmark against Pcodec, Parquet and Lastra. Closed by a clean
   environment installing the package and running the README example.

## Known gaps

- `bench/` holds only `infer_vs_planes.py`. The decode figures (against the implementation this one replaced, and by
  instruction set) come from scripts over the application's files and are recorded, with their inputs, in the
  application's evidence; the release replaces them with a recipe over public data.
- A file open parses its declaration and builds its tables every time. A cache keyed by declaration, which a store of
  thousands of files with a handful of declarations would want, is not written; measure on such a store before adding it.
- The writer counts symbols in dense per-context tables (up to about 1.5 GB at the largest declared contexts and
  alphabet), and the spec's limits let a hostile model ask a reader for 1 GiB of tables and a book chunk for several GiB
  of map. A sparse count and tighter limits wait for a user who declares such columns.
- Windows (MSVC), aarch64 and macOS builds and every workflow are unverified: the maintainer's machine has no MSVC, no
  cross compiler and no manylinux image. The v3 and AVX-512 copies of the decode loops are measured on one CPU (Rocket
  Lake), not on an AMD or a server Intel CPU.
- Fuzzing has run only locally, on x86-64: about 20 million executions over `fuzz_open`, `fuzz_frames`, `fuzz_schema` and
  `fuzz_encode` (15 minutes each, on 2 to 8 workers) and 2 million more over the AVX2 and AVX-512 copies of the decode
  loops, with the sanitizers and TSan over every test in every `CCF_ISA` mode; nothing was found. The coders see hostile
  bytes only through `fuzz_frames` and `engine_test`; the codec's own negative tests port the second reader's mutations.
- Another public format with the same niche exists (Lastra; tparquet with pcodec); the benchmark must show where this
  one stands.
