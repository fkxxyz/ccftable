# CCF modelled coder: the `tans` frame

**Status: draft for M0.** The container is [format.md](format.md); the declaration, the words' parameters, anchors and
the `planes` and `step` frames are [declaration.md](declaration.md). This chapter specifies everything that makes a
column coded by `tans.size-class`, `tans.rank` or `tans.direct` decodable: the symbol tokens, the contexts, the model,
the frame of form 1, and the `book` predict word, which is valid only with these coders. MUST, MUST NOT, SHOULD and MAY
are used as in RFC 2119.

## 1. Overview and notation

A column coded by a `tans.*` word has one frame of form 1 per chunk. A frame is decoded in three layers:

1. **Symbols.** The frame's rows are cut into *steps* (one row, or `group` rows for `tans.direct`), and the steps into
   three *lanes*. Each lane is an independent bit stream of table-based asymmetric numeral system (tANS) states. Each
   step reads one **symbol** and its **extra bits** (section 6) using the frequency table of the step's **context**
   (sections 4 and 5).
2. **Integer.** The symbol and extra bits give a 64-bit unsigned **coded integer** `m` (section 3).
3. **Value.** `m` becomes the stored integer of the row: through `zigzag` and the anchor (section 2), or the book
   (section 7).

Everything a frame needs besides the column's declaration and the file's model travels in the frame. A chunk decodes on
its own: nothing carries from one chunk to the next, and the only other columns read are earlier columns *of the same
chunk*.

**Inputs of a decode.** The column's parameters (named below as in the declaration), the model (section 5), the frame
body (the decompressed content of the frame, [format.md](format.md#payload)), the chunk's row count `n`, and `V[c][r]`,
the stored integer (an `i64`) of column `c` at row `r` of this chunk, for every earlier column a feature, an anchor or
the book key of this column names. A reader decodes a chunk's columns in declaration order, so these exist.

**Notation.**

- All multi-byte integers are little-endian. `u8`, `u16`, `u32`, `u64` are unsigned, `i64` is two's complement.
- `+`, `-` and `*` on `i64` wrap modulo 2^64, as does every cast between `u64` and `i64`. This is not optional: a
  column of 64-bit patterns and a step between far-apart values wrap, and the decoder adds back what the writer
  subtracted. Shifts and masks act on the `u64` value.
- `zigzag(s) = ((u64)s << 1) XOR (u64)(s >> 63)` (arithmetic shift) and `unzigzag(m) = (i64)(m >> 1) XOR -(i64)(m AND 1)`.
- `bit_length(0) = 0`, otherwise the position of the highest set bit plus one, so `bit_length(1) = 1`.
- `/` appears only in the informative writer text and is signed division truncating toward zero. Every division in a
  decoder is of non-negative integers.
- **Bit order.** A bit stream is read least significant bit first: bit `i` of a stream is bit `i mod 8` of byte
  `i div 8`. A field of `w` bits is the integer whose least significant bit is the first bit read, so
  `read_bits(w)` takes the next `w` bits and returns `sum of bit_k << k`. `read_bits(0)` is 0.
- **Varint** is little-endian base 128: 7 bits per byte, least significant group first, the high bit of a byte set
  when another byte follows. A varint is at most 10 bytes, its value is below 2^64, and it is canonical: its last byte is non-zero unless it is the
  only byte.
- Rows are numbered from 0 within a chunk; `n` is the chunk's rows. `R` is the column's `state_bits` and
  `slots = 2^R`.

**Constants.**

| Name | Value |
| --- | ---: |
| `LANES` | 3 |
| `HEAD` (frame head and lane table) | 40 |
| contexts of one column | at most 65,536 |
| alphabet of one column | at most 1,024 |
| `state_bits` | 1 to 12 |
| features of one column | at most 8 |
| `group` | 1 to 8 |
| `mantissa` | 0 to 8 |
| carried lags | 1 and 2 |
| rank dictionary entries | 1 to 1,024 |
| `book` `recent` | 1, 2, 4, 8 |

**Per-column parameters used here.** `zigzag` (a parameter of `planes`, `tans.size-class` and `tans.rank`; 0 for
`tans.direct`), `mantissa`, `state_bits`, `group` (1 unless `tans.direct`), the token (`size-class`, `rank`, `direct`),
the predict word `none`, `anchor(of, kind, other, lag, sign, bias, scale)` or `book(of, recent, bias)`, and the
features `(reading, source, offset, lag, radix, divisor)`. A feature whose source is empty or names the column itself is **carried**;
any other is **external**.

**Steps and lanes.** `group` is 1 except for `tans.direct`. The frame has `steps = ceil(n / group)` steps; step `j`
covers rows `j*group` to `j*group + group - 1`, and rows at or above `n` do not exist (only the last step can be
partial). The lanes partition the steps into three consecutive runs:

```
lane_size = book ? steps : ceil(steps / LANES)
lane l holds steps [ l*lane_size , min((l+1)*lane_size, steps) )      l = 0, 1, 2   (a lane may be empty)
```

A `book` column therefore has all its steps in lane 0 (section 7). Lanes are independent of each other: a decoder MAY
decode them in any order or interleaved.

## 2. The step

A decoder turns each step's coded integer `m` into the row's stored integer. Let `s = zigzag ? unzigzag(m) : (i64)m`
(the **signed step**).

```
predict none                  V = s
predict anchor                V = base + bias + s * (sign < 0 ? -scale : scale)       (wrapping)
predict book                  section 7 (the book applies zigzag itself)
tans.direct                   the step is a group of bits, no integer step: section 3.3
```

Here `base` is the anchor of the row:

- **Own anchor** (`of` is the column itself; declaration.md rule 2 allows only `kind = value` and `lag = 1`): `base` is
  the stored integer of the previous row *of the same lane*, and for the first step of lane `l` it is `lane_base[l]`
  from the frame (section 6). The lanes therefore need no value from each other.
- **Other column** (`of` is an earlier column): for step `j` (one row, `group` is 1) let `r = j - lag`.
  If `r >= 0`, `base = A(r)`, with `A(r) = V[of][r]` for `kind = value`, `max(V[of][r], V[other][r])` for `max` and
  `min(...)` for `min`, compared as signed 64-bit integers. If `r < 0` (only row 0, with `lag` 1), `base = lane_base[0]`.
  `lane_base[1]` and `lane_base[2]` are never read for this shape.
- **Absolute and book columns** use no `lane_base`.

`bias` is added to the anchor on every row, not once. `scale` is at least 1.

**What a writer puts in `lane_base`** (informative; a reader needs only the rule above). For an anchored column that is
not a book, and a lane with at least one step whose first row is `low`: the anchor `A(low - lag)` if that index is not
negative; otherwise (only `low = 0`, `lag = 1`) the same expression at the last row of the previous chunk, or at row 0
of this chunk when this is the first chunk of the file. For an own anchor `A` is the column itself, so `lane_base[l]` is
the stored integer just before the lane. It is 0 for an empty lane, an absolute column, a book and an anchor of `lag` 0 (which reads no `lane_base`). It does not include
`bias`.

**Writer side** (informative). For an anchored non-book column, with `anchor` the base as above plus `bias`:
`difference = sign < 0 ? anchor - raw : raw - anchor` (wrapping), `step = difference / scale` (signed, truncating; the
writer MUST refuse the column when `scale` does not divide it exactly), `m = zigzag ? zigzag(step) : (u64)step`. For an
absolute column `step` is the stored integer itself. A writer that leaves a signed step unzigzagged produces
magnitudes near 2^64, which rule M4 of section 8 refuses: such a column is coded by `planes`.

## 3. Tokens

A **token set** `T(m)` for a mantissa `m` states how a 64-bit magnitude splits into a symbol and extra bits. It has
`alpha_T = 2^(m+3) + (61 - m) * 2^m` symbols:

| `m` | 0 | 1 | 2 | 3 | 4 or more |
| --- | ---: | ---: | ---: | ---: | --- |
| `alpha_T` | 69 | 136 | 268 | 528 | 1,040 or more: over the alphabet limit, the column is refused |

```
L = 1 << (m+3)
for s in 0 .. alpha_T-1:
    if s < L:  base[s] = s;  extra[s] = 0
    else:
        q = (s - L) >> m;  r = (s - L) & (2^m - 1)
        bits = q + m + 4;  e = bits - 1 - m                      # e = q + 3
        base[s] = 2^(bits-1) | (r << e);  extra[s] = e
```

A value `x` below `L` is its own symbol; otherwise `bits = bit_length(x)`, `e = bits - 1 - m`, and
`symbol_of(x) = L + (bits - (m+4)) * 2^m + ((x >> e) AND (2^m - 1))`, with the low `e` bits of `x` as extra bits. A
symbol's integer is `base[s] | extra_bits`. `base` and `extra` are the decoder's tables; `symbol_of` is informative.

### 3.1 `tans.size-class`

Alphabet `alpha_T(mantissa)`. A step with symbol `s` reads `extra[s]` extra bits `x`; the coded integer is
`m = base[s] | x`. Then section 2 applies (`zigzag` as declared).

### 3.2 `tans.rank`

The model holds a dictionary `D` of `n_D` entries (1 to 1,024; section 5), each an `i64` read as a `u64`. Let `P` be the
smallest power of two at least `n_D` (1 when `n_D` is 1) and `D'` be `D` followed by zeros up to `P` entries. Let `T`
be `T(mantissa)` and `R_sym = symbol_of_T(n_D - 1) + 1` (the number of rank symbols: 1, 2, 16, 96 for `n_D` = 1, 2, 16,
1024 and `mantissa` 3). The alphabet is `R_sym + alpha_T`, which MUST NOT exceed 1,024.

```
if s < R_sym:   rank = T.base[s] | read_bits(T.extra[s]);   m = D'[rank]
else:           t = s - R_sym;  m = T.base[t] | read_bits(T.extra[t])         # an escape: a size-class integer
```

`rank < P` always holds, because a rank symbol's range is aligned to a power of two. A rank at or above `n_D` reads a
padded zero; a reader accepts it. Then section 2 applies, so a column
that zigzags stores the zigzagged magnitudes in `D`. (Informative: a writer looks a magnitude up in `D` and uses the
lowest rank that holds it; the dictionary is the file's most frequent magnitudes, section 5.2.)

### 3.3 `tans.direct`

The alphabet is `2^group` symbols and a symbol has no extra bits. The symbol is a bit set: bit `i` (value `2^i`) is the
stored integer, 0 or 1, of row `j*group + i`. Rows at or above `n` do not exist: their bits are written 0 and a reader
ignores them.
`tans.direct` has no `zigzag`, no anchor and no book (declaration.md rules 9 and 10).

### 3.4 Alphabets

| Token | Alphabet | Extra bits of symbol `s` |
| --- | --- | --- |
| `size-class` | `alpha_T` | `extra[s]` |
| `rank` | `R_sym + alpha_T`, at most 1,024 | rank symbols `T.extra[s]`; escapes `T.extra[s - R_sym]` |
| `direct` | `2^group`, at most 256 | 0 |

`nt(s)` below is the number of bits a step reads after the state bits: `extra`'s value for the symbol above.

## 4. Contexts

A column's `F` features (declaration order, at most 8) give each step a **context** number in `0 .. contexts-1`, where
`contexts = product of radix_f` (a `same` reading has radix 2). Feature `f` contributes a **digit** `d_f` in
`0 .. radix_f - 1`:

```
shift_f = product of radix_g for g > f            (the last feature has shift 1; the first is most significant)
ctx = sum over f of d_f * shift_f
```

The model holds one frequency table per context (section 5). `ctx` is computed in `u16` arithmetic without overflow
because `contexts <= 65,536`.

**Readings.** For an integer `v` (an `i64`, or a `u64` for carried features), with `radix` and `divisor` from the feature:

| Reading | Digit |
| --- | --- |
| `value` | `0` if `v < 0`, else `min(v, radix - 1)` |
| `class` | `min(bit_length(\|v\|) div divisor, radix - 1)`, where `\|v\|` is the magnitude as a `u64` (`-v` computed modulo 2^64, so `i64` minimum has magnitude 2^63) |
| `same` | 1 when `v` equals the value one row before it, else 0 |

**External features** (source is an earlier column `X`). Step `j` reads row `r = j*group + offset - lag` of `X`
(`offset` 0 to 8, `lag` -2 to 2, so a negative `lag` reads ahead). Rows outside the chunk are virtual rows with the
stored integer 0:

```
val(r) = V[X][r]   if 0 <= r < n,   else 0
digit  = reading applied to val(r)           for value, class
digit  = (val(r) == val(r-1)) ? 1 : 0        for same
```

For a carried feature `v` is the symbol's integer `ig(S)` below, an unsigned number: `value` gives `min(v, radix - 1)` and
`class` gives `min(bit_length(v) div divisor, radix - 1)`; nothing is negated.

So an external `same` reading of row 0 compares it with 0, and of row `n` compares 0 with the last row. A `value` feature on an
external source MUST have `radix` at most 256 (a digit of an external source is one byte). `V[X]` is the stored integer after `X` was fully decoded (its own anchor or book
applied), whatever `X`'s coder is; for a `tans.direct` column it is 0 or 1 per row.

**Carried features** (source is the column itself; `lag` MUST be 1 or 2, `same` is refused, `offset` is ignored). Each
lane keeps the two most recent *symbols* it decoded, `S1` (the last) and `S2` (the one before), both 0 at the start of
every lane of every frame. A carried feature of `lag` 1 reads `S1`, of `lag` 2 reads `S2`. The reading is applied to the
**symbol's integer** `ig(S)`, which depends on the symbol alone, not on its extra bits, on `zigzag` or on the anchor:

```
direct:      ig(S) = (S >> (group-1)) AND 1                 # the last row of the group
size-class:  ig(S) = T.base[S]
rank:        ig(S) = S < R_sym ? T.base[S] : T.base[S - R_sym]
```

Symbol 0 has `ig = 0`, so the initial history gives digit 0 to `value` and `class` readings alike. A book column has one
lane, so its history runs through the whole chunk.

## 5. The model

The model is the decompressed content of the section's model blob ([format.md](format.md#section), at most 4 MiB). It is
empty when no column is modelled. Otherwise it holds, for all columns together, in this order and without padding:

```
model      := dictionary* table*
dictionary := n_D u32, then n_D varints                  one per column with `tans.rank`, in column order
table      := context*                                    one per column with any `tans.*` word, in column order
context    := P varint, then P pairs (gap varint, fm1 varint)       one per context, 0 .. contexts-1
```

The model MUST be consumed exactly. For a dictionary, `n_D` MUST be 1 to 1,024 and each varint is the zigzag of the
difference to the previous entry (the first entry's previous is 0):

```
prev = 0;  for r in 0..n_D-1:  prev = prev + unzigzag(varint);  D[r] = prev          # wrapping
```

Entries are ordered by rank, not by value, so differences may be negative, and entries MAY repeat: a writer may store
its dictionary already padded to a power of two with zeros. For a context, `P` is the number of symbols
with a nonzero frequency (`0 <= P <= alpha`), and the pairs are in ascending symbol order:

```
s = -1;  for each pair:  s = s + gap + 1;  f[s] = fm1 + 1          # 0 <= s < alpha, else refuse
```

All other symbols have `f = 0`. For every context with `P > 0`, `sum(f)` MUST be exactly `slots` (a context
with `P = 0` is *unused* and a step MUST NOT reach it). The decoder needs only `f`; the encoder's cumulative frequencies
are derived from it.

### 5.1 Decoding table

For every used context build `cell[0 .. slots-1]` (normative; the decoder's whole use of the model):

```
step = ((slots >> 1) + (slots >> 3) + 3) | 1;  mask = slots - 1        # always odd, so pos visits every slot
pos = 0
for s in 0 .. alpha-1:                                                    # spread symbols over the slots
    repeat f[s] times:  spread[pos] = s;  pos = (pos + step) AND mask
next[s] = f[s] for all s
for i in 0 .. slots-1:
    s = spread[i];  k = next[s];  next[s] = k + 1                         # k runs f[s] .. 2*f[s]-1
    nb   = R - (bit_length(k) - 1)                                        # state bits to read
    base = (k << nb) - slots                                              # 0 <= base < slots
    cell[i] = (symbol = s, nb, nt = nb + extra(s), base)
```

`extra(s)` is the extra-bit count of section 3.4 (0 for `direct`). A cell with `nt = nb + extra(s) > 57` MUST make the
model refused when `f[s] > 0` (section 8 rule M4). The decoder
indexes `cell` with a state in `0 .. slots-1` and the step's context; a context is a separate array of `slots` cells.
(In the usual tANS formulation the state is `X = slots + index`; the table is that formulation's decode table, and
`nb` is the renormalisation width, so there is no renormalisation loop.)

### 5.2 Writer side (informative)

*Counting.* The model counts, over **all chunks and all lanes of the whole table**, how often each (context, symbol)
occurs when the column is cut into steps and contexts exactly as a decoder will see them (carried history restarting at
each lane of each chunk). The dictionary is the up to 1,024 most frequent coded integers `m` of the column (the value
that the rank token's tokens stand for: after `zigzag` and, for a book, after the rank-or-escape mapping), ordered by
count descending then by value ascending as `i64`.

*Normalising.* Each context's counts become frequencies summing to `slots` with every present symbol at least 1. A
writer SHOULD do this (a context with total 0 is left empty):

```
total = sum(counts);  target = slots
f[s] = max(1, (counts[s] * target + total div 2) div total) for counts[s] > 0       # u64 arithmetic
largest = lowest s with the greatest f;  sum = sum(f)
while sum > target:
    if f[largest] > (sum - target) + 1:  f[largest] -= sum - target; sum = target; break
    other = lowest s among f > 1 with the greatest f;  f[other] -= 1;  sum -= 1
f[largest] += target - sum
```

A context with more than `slots` present symbols cannot be normalised and a writer MUST refuse the column.

## 6. The tans frame

The frame body is:

| Offset | Size | Field |
| ---: | ---: | --- |
| 0 | 1 | `grid` ([format.md](format.md#payload)) |
| 1 | 1 | plane width: written 0, ignored |
| 2 | 1 | form: 1 |
| 3 | 1 | reserved: MUST be 0 |
| 4 | 12 | `lane_len[0..2]`, `u32` each |
| 16 | 24 | `lane_base[0..2]`, `i64` each |
| 40 | `sum(lane_len)` | the lane streams, back to back |

Lane `l`'s stream starts at `40 + lane_len[0] + ... + lane_len[l-1]` and is `lane_len[l]` bytes. The lengths are summed
without wrapping and the body MUST be exactly `40 + sum(lane_len)` bytes. A lane with no step MUST have `lane_len = 0` and
`lane_base = 0`, and a reader reads nothing from it.

**Lane stream.** For a lane with at least one step:

```
x = read_bits(R)                                    # initial state, 0 <= x < slots
for each step j of the lane, in order:
    ctx  = context(j)                               # section 4; carried history is of this lane
    (s, nb, nt, base) = table[ctx].cell[x]          # the context MUST be used
    x    = base + read_bits(nb)                     # next state, again 0 <= x < slots
    xb   = read_bits(nt - nb)                       # the symbol's extra bits
    m    = integer of symbol s with extra bits xb   # section 3
    value / row bits of the step                    # sections 2, 7, 3.3
```

Per step the stream holds `nb` state bits and then `nt - nb` extra bits, so a step takes `nt` bits. There is no padding
between fields or steps. After the last step the writer pads the lane with whole zero bytes to a byte boundary and then
appends 8 zero bytes; `lane_len` counts them:

```
lane_len = ceil((R + sum of nt over its steps) / 8) + 8
```

The state after the last step of a lane is always 0, and the bits it has consumed are at most `8 * lane_len - 64`. A
reader MUST refuse a lane that breaks either (rule F4).

A reader MUST NOT read any byte outside the lane: bytes of a read window that lie beyond `lane_len[l]` read as zero, and
a lane that consumes more bits than rule F4 allows is refused. `nt` may be up to 57
(section 8); the fields are read bit-exactly whatever their position within a byte.

**Writer side** (informative). A lane is encoded back to front: the encoder starts from state `slots` (index 0), takes
the steps from the last to the first, and for step `j` with frequency `f` of its symbol in its context writes
`nb = R - (bit_length(f) - 1)` low bits of the current state, minus one bit when `(state >> nb) < f`, and moves to the
slot that has the symbol's next sub-state `(state >> nb) - f`. It emits the final state as the initial `R` bits, then
each step's `nb` state bits and extra bits in forward order.

## 7. The `book` predict word

`book(of, recent, bias)` states a row as a rank among the values this column last held at rows whose key column `of`
had the same value, or as a step from the newest of them. `recent` (`N`) is 1, 2, 4 or 8. The column is coded by
`tans.size-class` or `tans.rank` and has `group` 1. Its `zigzag` (a parameter of the code word) applies to the step of
an escape only.

**The map.** The map is empty at the start of every frame and is keyed by the key column's stored integer in the same
row: `key = V[of][j]`. Each key holds a list `held`, newest first, of at most `N` distinct stored integers of this column.

**Row rule.** For step `j` (row `j`) with coded integer `m`:

```
held   = map[V[of][j]]  (empty if the key is new)
newest = held[0] if held is not empty else 0
if m < N and m < len(held):                 # a rank: the row continues held[m]
    hit = true;   value = held[m] + bias
else:                                       # an escape: a step from the newest
    hit = false;  e = m - N + 1             # modulo 2^64
    step  = zigzag ? unzigzag(e) : (i64)e
    value = newest + step + bias            # wrapping
V[c][j] = value
```

then the map is updated:

```
if value is in held, at index i (the lowest):  remove held[i], insert value at the front
elif hit:                                      remove held[m], insert value at the front     # replaces the continued value (value was not already held)
elif len(held) < N:                            insert value at the front
else:                                          remove held[N-1], insert value at the front
```

A key therefore holds distinct values, and the value of a row is what the key holds afterwards at index 0. `bias` is
added to the *named* value as well as to the newest: `bias = 0` continues a repeating value, `bias = 1` a counter that
advances by one. With `N = 1`, `m = 0` is a step of 0, every other `m` is the step `m`, and the map keeps one value.
Codes `m` in `len(held) .. N-1` (for a non-full key) read as an escape with a wrapped `e`; a reader does not refuse them.

**Writer side** (informative). `rank` is the lowest index of `raw - bias` in `held`, or none; `base = newest + bias`;
`step = raw - base`; `magnitude = zigzag ? zigzag(step) : (u64)step`; `m = rank` if there is one, else
`magnitude + (N - 1)` (modulo 2^64). A step of 0 from the newest is always a rank 0 when the key is not new, so an
escape never states a step that a rank states.

**Why one run.** Row `j`'s value depends on the map after every earlier row of the chunk, in row order, so the rows
cannot be split into lanes that decode independently. A book column has `lane_size = steps`: lane 0 holds every step, and
lanes 1 and 2 are empty (`lane_len = 0`, `lane_base = 0`). The key column MUST be decoded for the whole chunk first.
The map's internal layout is the reader's choice and cannot change a value.

## 8. Limits and refusals

A reader MUST treat every input byte as hostile. It MUST refuse the file for each rule below (class `format` for D1 and for every rule on bytes, `schema` for D2 to D8), before it uses the number the rule bounds. The rules of
[declaration.md](declaration.md) apply as well.

**Declaration (this chapter's words)**

| # | Rule |
| --- | --- |
| D1 | `group` 1 to 8, `mantissa` 0 to 8, `state_bits` 1 to 12; `group` is 1 unless `tans.direct`; at most 8 features; `radix` 2 to 4,096; `divisor` 1 to 64; `offset` 0 to 8; `lag` -2 to 2 |
| D2 | the alphabet is at most 1,024 symbols (`tans.size-class`: `mantissa` at most 3; `tans.rank`: `R_sym + alpha_T`) |
| D3 | contexts at most 65,536, checked after each feature so the product never overflows |
| D4 | a feature on the column itself has `lag` 1 or 2 and is not `same` |
| D5 | `value` reading with an external source has `radix` at most 256 |
| D6 | `book`: `recent` in 1, 2, 4, 8; `of` an earlier column; `group` 1; `tans.size-class` or `tans.rank` |
| D7 | `tans.direct` has no `zigzag`, predict word `none` |
| D8 | `of` of an `anchor` or `book` and every feature source are earlier columns (an own anchor only with `kind = value`, `lag` 1) |
| D9 | the frame of every column a feature, an anchor, an `other` or a book key names is available for this chunk, else refuse; never dereference a missing column |

**Model**

| # | Rule |
| --- | --- |
| M1 | dictionary `n_D` is 1 to 1,024 |
| M2 | `P <= alpha`; every symbol index `s < alpha`; `s` never wraps |
| M3 | a varint is complete (ends before the model ends), canonical, at most 10 bytes, below 2^64; `fm1 + 1` and every other field fits its use; no read past the end of the model |
| M4 | no symbol with `f[s] > 0` has `nt = nb + extra(s) > 57` |
| M5 | each context has `P = 0` or `sum(f) = slots`; every `f <= slots` |
| M6 | the model is consumed exactly |
| M7 | the memory a model needs is bounded before any table is allocated: `sum over columns of declared contexts * slots <= 2^28` cells (4 bytes each; format.md limits) and each context takes at least one model byte, so a reader MUST check `contexts <=` the model bytes left before it allocates the column's tables |

**Frame** (`n` is the chunk's rows, `steps = ceil(n/group)`)

| # | Rule |
| --- | --- |
| F1 | the body has at least 40 bytes and byte 2 is 1; the column is coded by a `tans.*` word |
| F2 | the declared content size is at most `72 + 8 * steps` bytes (a lane of `s` steps takes at most `ceil((12 + 63 s) / 8) + 8` bytes), checked before decompressing |
| F3 | `lane_len[0] + lane_len[1] + lane_len[2]`, summed in 64 bits, is at most the body size minus 40 |
| F4 | per lane, the end state is 0 and the bits consumed are at most `8 * lane_len[l] - 64`; bytes of a read window outside the lane read as zero |
| F5 | the book key column, and every feature source, anchor and `other` column of this chunk, was decoded before this column |
| F6 | a used context's cell is reached only when its `P > 0` (a step landing in an unused context refuses the frame) |

Checks apply in this order: the container's, then the frame's form against the column's code word, then rules F1 to F6.
Allocations are bounded by `chunk_rows` (at most 2^24, format.md) and by M7; a book's map is bounded by the key
column's span or by twice the rows and cannot exceed either.

## 9. Worked example

One column, value word `ordinal`, predict `none`, code `tans.size-class(mantissa=1, state_bits=2)`, no features, and the
stored integers `[0, 1, 1, 1]` in one chunk (`n = 4`, `steps = 4`, `lane_size = 2`: lane 0 holds steps 0 and 1, lane 1
holds steps 2 and 3, lane 2 is empty). `T(1)` has `L = 16`, so values 0 and 1 are symbols 0 and 1 with no extra bits.

*Model* (5 bytes, `02 00 00 00 02`): `P = 2`; pair `(gap 0, fm1 0)` is symbol 0 with `f = 1`; pair `(gap 0, fm1 2)` is symbol
1 with `f = 3`. Sum 4 = `slots`. Table: `step = 2 + 0 + 3 = 5`, and `5 AND 3 = 1`, so positions run 0, 1, 2, 3: symbol 0 takes
slot 0, symbol 1 takes slots 1, 2, 3 with `k = 3, 4, 5`.

| slot `i` | symbol | `k` | `nb = 2 - (bit_length(k) - 1)` | `base = (k << nb) - 4` |
| ---: | ---: | ---: | ---: | ---: |
| 0 | 0 | 1 | 2 | 0 |
| 1 | 1 | 3 | 1 | 2 |
| 2 | 1 | 4 | 0 | 0 |
| 3 | 1 | 5 | 0 | 1 |

*Frame body* (58 bytes):

```
00 00 01 00                           grid 0, width 0, form 1, reserved
09 00 00 00  09 00 00 00  00 00 00 00 lane_len = 9, 9, 0
00 .. 00 (24 bytes)                   lane_base = 0, 0, 0
08 00 00 00 00 00 00 00 00            lane 0: one data byte, 8 zero bytes
01 00 00 00 00 00 00 00 00            lane 1
```

*Lane 0*, byte `0x08` = bits (first read first) `0 0 0 1 0 0 0 0`: `x = read_bits(2) = 0`. Step 0: `cell[0]` is
symbol 0, `nb = 2`: `read_bits(2)` = bits `0 1` = 2, so `x = 0 + 2 = 2`; value 0. Step 1: `cell[2]` is symbol 1, `nb = 0`:
`x = 0 + 0 = 0`; value 1. Four bits were used and the end state is 0.
*Lane 1*, byte `0x01`: `x = read_bits(2) = 1`. Step 2: `cell[1]` is symbol 1, `nb = 1`: `read_bits(1) = 0`, `x = 2`; value 1.
Step 3: `cell[2]`: symbol 1, `x = 0`; value 1. Result `[0, 1, 1, 1]`. Lane lengths: lane 0 uses `2 + 2 + 0 = 4` bits,
`ceil(4 / 8) + 8 = 9`; lane 1 uses `2 + 1 + 0 = 3` bits, `ceil(3 / 8) + 8 = 9`.

*A book.* `book(of=k, recent=2, bias=0)` with `zigzag = 1`, keys `k = [7,7,7,9,7,7]`, stored integers
`[10,10,12,3,10,11]`. The coded integers are `m = [21, 0, 5, 7, 1, 3]`:

| row | key | `m` | `held` before | rule | value | `held` after |
| ---: | ---: | ---: | --- | --- | ---: | --- |
| 0 | 7 | 21 | `[]` | escape `e = 20`, `unzigzag = 10`, `0 + 10` | 10 | `[10]` |
| 1 | 7 | 0 | `[10]` | rank 0 | 10 | `[10]` |
| 2 | 7 | 5 | `[10]` | `m >= len(held)`: escape `e = 4`, step 2, `10 + 2` | 12 | `[12, 10]` |
| 3 | 9 | 7 | `[]` | escape `e = 6`, step 3 | 3 | `[3]` |
| 4 | 7 | 1 | `[12, 10]` | rank 1 | 10 | `[10, 12]` |
| 5 | 7 | 3 | `[10, 12]` | escape `e = 2`, step 1, `10 + 1`; map full | 11 | `[11, 10]` |
