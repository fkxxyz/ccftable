# CCF vocabulary

**Generated from the library's own table by `tools/gen_vocabulary.py`; do not edit.** The meaning of every word is in [declaration.md](declaration.md) and [tans.md](tans.md); this page lists what a declaration may say. Layout 1.

## `value`: What the stored integers are

### `int`

A stored integer of `bytes` bytes on the decimal grid 10^-grid; grid 255 decides the grid per chunk.

- `bytes` (int): 1, 2, 4, 8; required
- `signed` (flag): `true` or `false`; default `false`
- `grid` (int): 0 to 12, 255; `block` for 255; default `0`

Rules:

- an int of 8 bytes is signed
- rule 7: grid 255 requires code planes: a modelled column's grid is the whole file's

### `bits`

A 64-bit pattern: the IEEE 754 binary64 those eight bytes spell, so any double is stored exactly.

Rules:

- rule 6: bits requires code planes
- rule 6: a bits column's anchor has scale 1

### `instant`

A count of `unit` since 1970-01-01T00:00:00Z, as a signed 64-bit integer.

- `unit` (text): `s` or `ms` or `us` or `ns`; required

### `ordinal`

A signed 64-bit count that orders rows and is not a time.

## `predict`: What a row is a step from

### `none` (the default)

The decoded step is the stored integer.

### `anchor`

The stored integer is a step from an anchor: a column, or the larger or smaller of two, one row back or this row.

- `of` (column): a column, possibly this one; required
- `kind` (text): `value` or `max` or `min`; default `value`
- `other` (column): a column; optional
- `lag` (int): 0 to 1; default `1`
- `sign` (int): -1, 1; default `1`
- `bias` (int): int; default `0`
- `scale` (int): 1 to 9223372036854775807; default `1`

Rules:

- rule 2: an anchor of the column itself has kind value
- rule 2: an anchor of the column itself has lag 1
- anchor kind value takes no other
- anchor kind max or min requires other
- rule 4: lag 0 requires bias 0
- rule 4: lag 0 requires scale 1

### `book`

A step from the value this column last held at a row with the same key.

- `of` (column): a column; required
- `recent` (int): 1, 2, 4, 8; default `1`
- `bias` (int): int; default `0`

Rules:

- rule 9: book requires code tans.size-class or tans.rank

## `code`: How the steps become bytes

### `planes` (the default)

Byte planes of the steps, one zstd frame a chunk.

- `zigzag` (flag): `true` or `false`; default `false`

Rules:

- rule 8: planes has no features

### `tans.size-class`

Modelled coding: a symbol is a size class, and the bits under its leading bit follow it.

- `mantissa` (int): 0 to 8; required
- `state_bits` (int): 1 to 12; default `10`
- `zigzag` (flag): `true` or `false`; default `false`

Rules:

- rule D2: a mantissa above 3 gives an alphabet over 1,024 symbols

### `tans.rank`

Modelled coding with a dictionary of the frequent steps; any other step is a size class.

- `mantissa` (int): 0 to 8; required
- `state_bits` (int): 1 to 12; default `10`
- `zigzag` (flag): `true` or `false`; default `false`

Rules:

- rule D2: a mantissa above 3 gives an alphabet over 1,024 symbols

### `tans.direct`

Modelled coding of one-bit values packed `group` rows to a symbol.

- `group` (int): 1 to 8; required
- `state_bits` (int): 1 to 12; default `10`

Rules:

- rule 10: tans.direct requires predict none

## `feature`: What a modelled coder conditions on

### `value`

The neighbouring value, clamped to radix - 1.

- `radix` (int): 2 to 4096; required

Rules:

- rule D4: a feature of the column itself has lag 1 or 2
- rule D5: a value feature of another column has radix at most 256

### `same`

Whether the neighbouring value equals the one before it; two values, so it counts as radix 2.

Rules:

- rule 3: same is not read from the column itself

### `class`

The bit length of the neighbouring value divided by `divisor`, capped at radix - 1.

- `radix` (int): 2 to 4096; required
- `divisor` (int): 1 to 64; default `1`

Rules:

- rule D4: a feature of the column itself has lag 1 or 2

### Fields of every feature

Beside its word's parameters, a feature states:

- `source` (column): a column that is this one or an earlier one; default the column itself
- `offset` (int): 0 to 8; default `0`
- `lag` (int): -2 to 2; default `0`
