# Conformance corpus

**Status: frozen at layout 1.** The files were written by `tools/corpus/make.py` from the cases in `tools/corpus/cases.py`
with libccf, and an independent reader written from the spec alone (`tools/second_reader/`) decodes every one and refuses
every mutation of its tests. A file is appended when the format gains a case and is never rewritten: an implementation
that decodes these files to these digests reads the format.

Each case is `NAME.ccf` and `NAME.json`. The sidecar states what a correct reader must find:

| Field | Meaning |
| --- | --- |
| `rows`, `chunk_rows`, `chunks` | the header's numbers |
| `index_column` | the index column's name, or `null` |
| `coders` | the code words the file uses |
| `columns[].stored_sha256` | SHA-256 of the column's stored integers as little-endian `i64` |
| `columns[].value_type`, `value_sha256` | `f8` or `i8`, and the SHA-256 of the values as little-endian `float64` or `i64` (`int`: stored divided by `10^grid`; `bits`: the pattern as a double; `instant` and `ordinal`: the stored integers) |
| `columns[].first`, `last` | the first and last four stored integers, for diagnosis |

| Case | Code words | What it covers |
| --- | --- | --- |
| `bars-contiguous` | `planes` | six columns, one chunk, contiguous minutes: the index column is a step frame |
| `bars-chunks` | `planes` | the same declaration over eight chunks of 128 rows: anchors cross chunk edges through `base` |
| `bars-gaps` | `planes` | gaps: the index column is planes, not a step frame |
| `int-widths` | `planes` | every integer width and signedness with extreme values, and an arithmetic progression |
| `int-grids` | `planes` | fixed grids 0, 2, 8, 12 and per-chunk grids that differ between chunks |
| `int-extremes` | `planes` | stored integers near 2^50 on grids 9 and 12, and a column alternating between the extremes of `i64` so that every anchored step wraps |
| `bits` | `planes` | zeros of both signs, infinities, NaN, a subnormal and the largest double |
| `anchors` | `planes` | every anchor shape over five chunks of 256 rows |
| `ordinal-index` | `planes` | an ordinal index column with repeated values |
| `empty` | `planes` | no rows: no chunk, no index entry, no payload |
| `metadata` | `planes` | metadata entries: a coverage range, vendor facts and an interval |
| `index-second` | `planes` | the index column is not the first, and a column is anchored on the first |
| `no-index` | `planes` | no index column: every bound is zero and a range read is refused |
| `tans-size-class` | `planes`, `tans.size-class` | a carried class feature and an external value feature |
| `tans-rank` | `planes`, `tans.rank` | repeated steps and a dictionary |
| `tans-direct` | `planes`, `tans.direct` | eight flag rows to a symbol |
| `tans-book` | `planes`, `tans.size-class` | a book column keyed by another column, two values a key |
| `tans-anchored` | `planes`, `tans.size-class` | modelled coding of anchored steps |

The `tans` cases are decoded with [tans.md](../tans.md); their `planes` columns are decodable without it.

## Containers

`container/NAME.ccfc` with `NAME.json` are containers ([container.md](../container.md)), written by
`tools/corpus/make_containers.py` and checked by `tools/second_reader/check_containers.py`. Every segment is one of the
files above copied unchanged, so a reader checks a segment by comparing bytes with that file. The sidecar lists the slots
that are not empty (`state` `filled` with its `file`, or `absent`), and whether verification must pass with the report it
must give (`filled`, `dead`, `dead_bytes`, `tail_bytes`).

| Case | What it covers |
| --- | --- |
| `basic` | six slots, four filled, two empty; a segment whose length is not a multiple of 8 is followed by zero padding |
| `dead` | a slot put twice: the replaced segment stays, dead, and is not read |
| `unfinished` | an append that did not finish after the last segment: it is a tail, not an error |
| `absent` | the file ends inside the last segment: its slot is absent for the reader, and verification refuses |
| `wide` | 300 slots: the segments start after a longer table |

The malformed containers are not files: their list, with what each must give, is `CASES` in
`tools/second_reader/mutations_container.py`, which the second reader and the library both run.

