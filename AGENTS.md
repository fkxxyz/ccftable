# ccftable Agent Guide

## What This Project Does

`ccftable` is the CCF file format for numeric tables: a self-describing, chunked, columnar file whose columns are declared
with a small vocabulary of words (what a stored integer is, what it is a step from, how it becomes bytes), compressed by
a context-modelled entropy coder and decoded straight into the caller's memory. It ships as a C++ core with a C ABI
(`libccf`), a Python package, and a format specification with a frozen conformance corpus.

## Layers and boundaries

Dependencies point one way: `spec/` ← `core/` ← `bindings/` (Python first).

- The core knows no Python, no numpy and no application concept (bar, vendor, millisecond, coverage). It owns the whole
  format: header, section, index, read planning, encoding with its read-back check, and the validation of untrusted
  input.
- A binding knows no word. It reads the vocabulary from the core at import and marshals arrays.
- A word's meaning is stated once, as a row of the core's vocabulary table. Parsing, writing, validation, the vocabulary
  JSON, the generated reference and the round-trip cases derive from it. A change that needs a binding, a header or a
  second place to learn about a new word has leaked past this boundary.
- A word's meaning never changes; a new meaning is a new word. A reader refuses an unknown word, feature bit or version
  by name or number and never guesses.

## Design

| Task | Read |
| --- | --- |
| Change the architecture, the core, a binding, the build or the gates | [docs/design.md](docs/design.md) |
| Change or implement the bytes of a file | [spec/format.md](spec/format.md): the file layout; [spec/declaration.md](spec/declaration.md): declaration, vocabulary, `planes` and `step` frames; [spec/tans.md](spec/tans.md): the modelled coder; [spec/container.md](spec/container.md): many files in one |
| Check a change to the spec | `python tools/second_reader/check_corpus.py`, `range_reads.py`, `check_containers.py`, `mutations_file.py`, `mutations_container.py`, `mutations_tans.py`: the second reader, written from the spec alone, must pass the corpus and refuse the mutations as the spec says |
| Verify a change to the core or the package | `cmake -S core -B build -G Ninja && cmake --build build && ctest --test-dir build`, then `CCF_LIBRARY=build/libccf.so python -m pytest bindings/python/tests`. A change to threads or memory also builds with `-DCCF_SANITIZE=address,undefined` and, with clang, `thread`; a change to a decode loop runs every test with `CCF_ISA=baseline`, `v3` and `v4`; a change to a decoder or a parser (a container's too) runs the fuzz targets (`-DCCF_FUZZ=ON`, seeds from `python tools/fuzz_seeds.py DIR`). A change to the vocabulary regenerates `spec/vocabulary.md` with `python tools/gen_vocabulary.py` |
| Add a word | the vocabulary table in `core/`, then the spec chapter that owns its slot; a word's meaning never changes |

## Rules

- All documentation and code comments are English. Documents state the current design, never the history of the change.
- Reading a file from a stranger is the normal case: every length, offset and count is checked in the core before it is
  used.
- A measurement of size or decode time compares equivalent work on the same data and states its inputs; the benchmark
  budget (no release larger or slower than the one before, beyond declared noise) blocks a release.
- Commit messages are English Conventional Commits.
