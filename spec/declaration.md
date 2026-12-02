# CCF declaration, vocabulary and the `planes` and `step` frames

**Status: draft for M0.** The container is [format.md](format.md); the modelled coder is [tans.md](tans.md).

A file states what its columns are in its own declaration. A column has three **slots**, each holding one **word** with
named parameters, and optionally **features**:

| Slot | Question it answers |
| --- | --- |
| `value` | what is a stored integer, and what value does it stand for? |
| `predict` | what is the stored integer a step from? |
| `code` | how do the steps become bytes? |

A **word** is a name and its parameters. A word's meaning never changes; a new meaning is a new word. A reader refuses a
word it does not know, naming it, before it decodes anything.

## The declaration

The decompressed content of the section's declaration blob. `text` is a length byte and that many bytes of UTF-8.

```
column_count   u8       1 to 255, equal to the header's
index_column   u8       the index of the index column, or 255 for none
column × column_count:
  name         text     1 to 255 bytes, unique in the table
  value        word
  predict      word
  code         word
  feature_count u8      0 to 8
  feature × feature_count

word     := name text, param_count u8, param × param_count
param    := name text, type u8, then
              type 0: integer, i64
              type 1: text, a length byte (1 to 255) and the bytes
feature  := name text, source text, offset u8, lag i8, param_count u8, param × param_count
```

A feature's `source` names the column it reads, or is empty for the column itself.

**Canonical form.** Parameters are in ascending byte order of their names, and a parameter whose value is its default is
omitted. A reader MUST refuse a declaration that is not canonical, and one that has bytes left over or ends early. This
gives one byte string to every schema.

## The vocabulary

Parameter types are `int` (type 0) and `text` (type 1). A required parameter has no default.

### `value`

| Word | Parameters | Meaning |
| --- | --- | --- |
| `int` | `bytes` int, required: 1, 2, 4 or 8; `signed` int 0 or 1, default 0; `grid` int, default 0: 0 to 12, or 255 | A stored integer of `bytes` bytes on the decimal grid 10^-g. Eight bytes MUST be signed. `grid` 255 means the grid is decided per chunk and stated in each frame. |
| `bits` | none | A 64-bit pattern: the value is the IEEE 754 binary64 those eight bytes spell, so any double (NaN payloads included) is stored exactly. |
| `instant` | `unit` text, required: `s`, `ms`, `us` or `ns` | A count of that unit since 1970-01-01T00:00:00Z, as a signed 64-bit integer. |
| `ordinal` | none | A signed 64-bit count that orders rows and is not a time. |

The **value** of a stored integer `V` (an `i64`) is: for `int`, `V / 10^g` where `g` is the declared grid or, for 255,
the `grid` byte of the frame head; for `bits`, the double whose bit pattern is `V`; for `instant` and `ordinal`, `V`.
A reader that returns `float64` for `int` converts `V` to `float64` (round to nearest, ties to even, which is exact up
to 2^53) and divides by `float64(10^g)`, `10^g` being exact for `g` up to 12. The frame head's `grid` byte MUST equal the declared grid when the declaration states one, and MUST be 0 for `bits`,
`instant` and `ordinal`.

A writer chooses `g` so that dividing the stored integer by `10^g` gives back each value it was given, bit for bit, and
refuses a block no grid up to 12 decimals holds. The stored integer of a column with `bytes` below 8 MUST fit that type.

### `predict`

| Word | Parameters | Meaning |
| --- | --- | --- |
| `none` | none | The decoded step is the stored integer. |
| `anchor` | `of` text, required; `kind` text, `value` (default), `max` or `min`; `other` text, required for `max` and `min` and forbidden for `value`; `lag` int 0 or 1, default 1; `sign` int -1 or 1, default 1; `bias` int, default 0; `scale` int at least 1, default 1 | The stored integer is a step from an anchor, see [Anchors](#anchors). |
| `book` | `of` text, required; `recent` int 1, 2, 4 or 8, default 1; `bias` int, default 0 | A step from the value this column last held at a row with the same key. Specified in [tans.md](tans.md). |

### `code`

| Word | Parameters | Meaning |
| --- | --- | --- |
| `planes` | `zigzag` int 0 or 1, default 0 | Byte planes of the steps, [below](#frames). |
| `tans.size-class` | `mantissa` int 0 to 8, required; `state_bits` int 1 to 12, default 10; `zigzag` int 0 or 1, default 0 | Modelled coding, [tans.md](tans.md). |
| `tans.rank` | `mantissa`, `state_bits`, `zigzag` as above | Modelled coding with a dictionary of frequent steps. |
| `tans.direct` | `group` int 1 to 8, required; `state_bits` int 1 to 12, default 10 | Modelled coding of one-bit values packed `group` rows to a symbol. |

`zigzag` maps a signed step `s` to the unsigned magnitude `(s << 1) XOR (s >> 63)` (arithmetic shift) before it is coded;
its inverse is `(m >> 1) XOR -(m AND 1)`.

### `feature`

A feature is a reading of a neighbouring value that conditions a modelled coder; it is specified in
[tans.md](tans.md). Its words are `value(radix)`, `same()` and `class(radix, divisor)` with `radix` 2 to 4096 (required
for `value` and `class`) and `divisor` 1 to 64 (default 1). `offset` is 0 to 8; `lag` is -2 to 2. A `same` reading has two values, so it counts as radix 2 in the product of rule 11.
The rules on features, alphabets, the model and the `tans` frame are in [tans.md](tans.md#8-limits-and-refusals).

## Combination rules

A reader MUST refuse a declaration that breaks any of these, with the `schema` class and a message naming the column.

1. A column's `name` is unique. `of`, `other`, a feature's `source` and a book's `of` name columns of the table.
2. `of` and `other` of `anchor`, and `of` of `book`, name a column declared **before** this one, except that an anchor's
   `of` MAY name the column itself when `kind` is `value` and `lag` is 1.
3. A feature's `source` names this column or an earlier one. The `same` reading is not used on the column itself.
4. `lag` 0 requires `bias` 0 and `scale` 1.
5. The index column, when there is one, is declared with `instant` or `ordinal`.
6. `bits` requires `planes`, and its `anchor`, if any, has `scale` 1.
7. `int` with `grid` 255 requires `planes`: a modelled column's grid is the whole file's.
8. `planes` has no features.
9. `book` requires `tans.size-class` or `tans.rank`.
10. `tans.direct` requires `none` as its predict word.
11. The radices of one column's features multiply to at most 65,536.

## Anchors

Let column `C` have `anchor(of=A, kind, other=B, lag, sign, bias, scale)`. Take one chunk of `n` rows, and let `X[r]` be
the stored integer of column `X` in row `r` of that chunk. The **anchor** of row `j` is

- `A[j - lag]` when `kind` is `value`;
- `max(A[j - lag], B[j - lag])` when `kind` is `max`, and `min(...)` when `kind` is `min`, compared as signed 64-bit
  integers

when `j - lag >= 0`, and the frame's `base` field otherwise (only row 0 with lag 1). All arithmetic below wraps modulo
2^64. If `S[j]` is the decoded step, then

```
C[j] = anchor(j) + bias + sign * scale * S[j]
```

A writer sets `base` of a column with lag 1 to the anchor of the chunk's first row: the value of `A` (or the larger or
smaller of `A` and `B`) in the last row of the previous chunk, and for the first chunk of the file the value in its row
0, so that row's step is 0 when `bias` is 0. A reader ignores `base` for `lag` 0 and for `none`; a writer SHOULD write 0 there. The
frame of an anchored column can only be decoded after the frames of `A` and `B` for the same chunk (and, when `A` is `C`
itself, after the previous row of `C`), so a reader decodes a chunk's columns in declaration order. A `tans` frame carries one such base for each of its three
lanes ([tans.md](tans.md#2-the-step)).

The step a writer states is `(C[j] - anchor(j) - bias) / scale` negated when `sign` is -1, with truncating signed
division; a writer MUST refuse a column where that division is not exact.

## Frames

The decompressed body of a frame is the 4-byte head ([format.md](format.md#payload)) and then the bytes of its form. Let
`n` be the rows of the frame's chunk.

### Form 0, planes

```
base   i64                 offset 4, see Anchors
planes width planes of n bytes each, from offset 12
```

`width` is the head's byte 1, 1 to 8. The body is exactly `12 + width × n` bytes. Plane `b` holds byte `b` of every row's
magnitude, least significant plane first:

```
M[j] = sum over b of planes[b * n + j] << (8 * b)         (unsigned)
S[j] = zigzag ? unzigzag(M[j]) : (i64) M[j]
```

If the column's predict word is `none`, `C[j] = S[j]`; if it is `anchor`, `C[j]` follows [Anchors](#anchors). A writer
chooses the smallest `width` that holds the largest magnitude of the chunk, and 1 when every magnitude is 0.

### Form 2, step

```
start  i64                 offset 4
step   i64                 offset 12
```

The body is exactly 20 bytes and `C[j] = start + step × j` for row `j` of the chunk, whatever the predict word is: a step
frame states the column's stored integers, not its steps. A reader MUST accept a step frame only in a column coded by
`planes`. A writer uses it for a chunk of at least two rows whose stored integers are an exact
arithmetic progression with a positive difference.

### Form 1, tans

Specified in [tans.md](tans.md).

## What a reader returns

For each wanted column, a sequence of `rows` values. Every binding offers the stored integers (what the file holds, as
the smallest integer type the word names) and the values they stand for. The stored type of `int(bytes, signed)` is the
integer type of that width; of `instant`, `ordinal` and `bits`, `i64`. The value type of `int` is a decimal (hosts
return `float64`), of `bits`, `float64`, of `instant` and `ordinal`, `i64`.
