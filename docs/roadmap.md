# Roadmap

**Status: remaining work of the design in [design.md](design.md).** Each step names what closes it. Delete a step when it
is closed and this file when none is left.

1. **The comparison beyond one crypto instrument.** `bench/` compares bars and aggregate trades against Pcodec, Parquet,
   DuckDB, zstd and others (README). Lastra, and a series on a coarser grid (a stock or a currency pair), are not in it.
   Closed by their results in `bench/results/` and a line each in the README.

## Known gaps

- The event-stream (order book) sizes of `docs/design.md`, and the decode figures by instruction set, come from scripts
  over the application's files and are recorded, with their inputs, in the application's evidence; `bench/` reproduces
  the bars and aggregate-trade comparisons, on public data.
- A file open parses its declaration and builds its tables every time. A cache keyed by declaration, which a store of
  thousands of files with a handful of declarations would want, is not written; measure on such a store before adding it.
- The writer counts symbols in dense per-context tables (up to about 1.5 GB at the largest declared contexts and
  alphabet), and the spec's limits let a hostile model ask a reader for 1 GiB of tables and a book chunk for several GiB
  of map. A sparse count and tighter limits wait for a user who declares such columns.
- The v3 and AVX-512 copies of the decode loops are measured on one CPU (Rocket Lake), not on an AMD or a server Intel
  CPU; CI runners only prove they agree bit for bit.
- Fuzzing has run locally on x86-64: about 20 million executions over `fuzz_open`, `fuzz_frames`, `fuzz_schema` and
  `fuzz_encode` (15 minutes each, on 2 to 8 workers) and 2 million more over the AVX2 and AVX-512 copies of the decode
  loops, with the sanitizers and TSan over every test in every `CCF_ISA` mode; nothing was found. The coders see hostile
  bytes only through `fuzz_frames` and `engine_test`; the codec's own negative tests port the second reader's mutations.
- `fuzz_container` has run for 100 seconds locally (about 75,000 executions in two `CCF_ISA` modes, from the corpus containers);
  the nightly workflow runs it as long as the others. The negative cases and the sweeps of `container_test` are what stand
  behind it until then.
- The container's writer has run on Linux only. On Windows a file mapped by a reader cannot be cut by `put_segment`, so a
  reader there must not hold a mapping while a writer works; no test covers it.
- Another public format with the same niche exists (Lastra); it is not measured yet.
