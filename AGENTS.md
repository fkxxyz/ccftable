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

The target design is `docs/design.md`. Until M0 moves it here, its authority is the `clever-clover` repository's
`docs/proposals/ccf-extraction.md` (branch `ccf-extraction`); do not copy it into a second document.

## Rules

- All documentation and code comments are English. Documents state the current design, never the history of the change.
- Reading a file from a stranger is the normal case: every length, offset and count is checked in the core before it is
  used.
- A measurement of size or decode time compares equivalent work on the same data and states its inputs; the benchmark
  budget (no release larger or slower than the one before, beyond declared noise) blocks a release.
- Commit messages are English Conventional Commits.
