# CCF file format, layout 1

**Status: layout 1, frozen at the first release; a change to these bytes after it is a new `version`.** This chapter specifies the bytes of a file and what
a reader must do with them. [declaration.md](declaration.md) specifies the column declaration and the `planes` and
`step` frames; [tans.md](tans.md) specifies the modelled coder. The key words MUST, MUST NOT, SHOULD and MAY are used as
in RFC 2119.

A CCF file stores one table: named columns of equal length, split into chunks. Each column of each chunk is one
independent frame, so a reader can decode any chunk of any column without the others (an anchored column needs the
frames of the columns it is anchored on, see [declaration.md](declaration.md#anchors)). A reader MUST treat every file
as hostile: every length, offset and count is checked before it is used, and nothing a file says may make a reader
allocate more than the limits below allow.

All integers are little-endian. Sizes are in bytes.

## File layout

```
header (48) | section (section_length) | index | payload (payload_length)
```

The file is exactly these four parts and nothing follows the payload. A reader MUST refuse a file whose length differs
from `48 + section_length + index_length + payload_length`.

### Header

| Offset | Size | Field | Meaning |
| ---: | ---: | --- | --- |
| 0 | 4 | `magic` | `43 43 46 00` (`CCF` and a zero byte) |
| 4 | 2 | `version` | 1 |
| 6 | 2 | `required` | bit mask of features the reader must understand; 0 in version 1 |
| 8 | 8 | `rows` | rows in the table |
| 16 | 4 | `chunk_rows` | rows in every chunk but the last |
| 20 | 4 | `chunk_count` | chunks, `ceil(rows / chunk_rows)` |
| 24 | 4 | `column_count` | columns, 1 to 255 |
| 28 | 4 | `section_length` | bytes of the section |
| 32 | 8 | `payload_length` | bytes of the payload |
| 40 | 4 | `metadata_crc` | CRC-32 of the header, section and index, see below |
| 44 | 4 | reserved | MUST be zero |

A reader MUST refuse a file when: `magic` differs; `version` is not one it reads, naming the number; any bit of
`required` is set that it does not understand, naming the bit; the reserved field is not zero; `chunk_rows` is 0 or above
2^24; `column_count` is 0 or above 255; `chunk_count` is not `ceil(rows / chunk_rows)` (a file with no rows has no
chunk); or `section_length` is above 2^26 (64 MiB). These field checks come before the checksum check, so a file of
another version is refused by its version and not by a checksum mismatch.

`metadata_crc` is the CRC-32 (the zlib polynomial, as `zlib.crc32`) of the bytes from offset 0 to the end of the index,
with the four bytes of `metadata_crc` taken as zero. A reader MUST verify it before it trusts the section or the index.
The payload is not covered: every frame carries its own checksum.

`rows` is at most `chunk_rows × chunk_count` and above `chunk_rows × (chunk_count - 1)`. A chunk holds `chunk_rows` rows
except the last, which holds the rest. `chunk_rows` MUST be a multiple of the largest `group` the declaration states
(1 when no column states one).

### Section

Three blobs follow one another, each a 4-byte length and then that many bytes. `section_length` MUST equal 12 plus the
three blob lengths.

| Blob | Content |
| --- | --- |
| declaration | one zstd frame whose content is the declaration ([declaration.md](declaration.md#the-declaration)); it MUST declare its content size, at most 65,536 |
| model | empty when no column is coded by a `tans.*` word, else one zstd frame whose content is the model ([tans.md](tans.md)); it MUST declare its content size, at most 4 MiB |
| metadata | uncompressed, described below |

Every zstd frame in a file MUST be a single complete frame with no dictionary and a window of at most 2^23 bytes (a single-segment frame has no window descriptor; its declared content size is bounded by
the limit of its blob or the size bound of its column),
followed by no bytes within its blob or its `length`. A reader MUST refuse a frame whose declared content size is
missing, over the limit, or not what decompression yields, and MUST NOT decompress into a buffer larger than the
declared size. The declaration and model frames SHOULD carry the content checksum and a reader verifies it when present.

#### Metadata

An ordered map from key to bytes that the format never interprets. It lets an application keep facts about the table in
the file, readable without decoding a row.

```
count      u32          at most 255
entry × count:
  key_len  u8           1 to 64
  key      key_len bytes, each in [a-z0-9._-]
  value_len u32         at most 2^24
  value    value_len bytes
```

The entries MUST fill the blob exactly, with no byte after the last. Keys MUST be strictly ascending in byte order,
which makes a duplicate impossible and the blob canonical. A key SHOULD
begin with a namespace and a dot (`vendor.name`); keys without a dot are reserved for the format.

### Index

```
bounds   chunk_count × 16        first i64, last i64
frames   column_count × chunk_count × 12    offset u64, length u32
```

`index_length` is `chunk_count × (16 + 12 × column_count)`.

`bounds[k]` holds the value of the declaration's index column in the first and in the last row of chunk `k`, as stored
integers in the index column's own unit. When the declaration names no index column every bound MUST be zero, and a
reader MUST refuse a file where one is not. A reader MUST refuse an index where `first > last` in a chunk, or where a
chunk's `first` is below the previous chunk's `last`, because a range read selects chunks from these numbers alone.
When a reader decodes the index column of a chunk it MUST check that the column does not decrease and that its first
and last stored integers equal the chunk's bounds, and refuse the file otherwise.

A reader computes `offset + length` without wrapping.

`frames` is column-major: the frames of column 0 for chunks 0 to `chunk_count - 1`, then those of column 1, and so on.
`offset` counts from the start of the payload. A reader MUST refuse a frame whose `offset + length` exceeds
`payload_length`. Frames MAY appear in the payload in any order, MAY overlap, and the payload MAY hold bytes no frame
uses; a reader does not depend on any of that and a writer SHOULD write the frames in index order without gaps.

### Payload

The frames. A frame is one standard zstd frame (not a skippable one) that declares its content size and carries the
content checksum; a reader MUST verify the checksum and MUST refuse a frame without one. The decompressed body starts
with a 4-byte head:

| Byte | Meaning |
| ---: | --- |
| 0 | `grid`: decimals of the block's stored integers, 0 to 12 |
| 1 | plane width in bytes, 1 to 8 for a `planes` frame; ignored otherwise, and written 0 |
| 2 | form: 0 planes, 1 tans, 2 step |
| 3 | reserved, MUST be zero |

and continues with what the form says ([declaration.md](declaration.md#frames) and [tans.md](tans.md)). The form of a
frame MUST agree with the column's code word: a column coded by `planes` has frames of form 0 or 2, and a column coded
by a `tans.*` word has frames of form 1. A reader MUST refuse a frame whose declared content size exceeds what its
column's code word allows for the rows `n` of its chunk, before decompressing it: for `planes` the larger of 20 and
`12 + 8n` bytes, for a `tans.*` word the bound in [tans.md](tans.md). A reader MUST also refuse a frame whose decoded
stored integer does not fit the column's declared `bytes` and `signed`.

## Reading

A reader opens a file by checking everything above that needs no decompression, then the declaration. It MUST refuse a
file whose declaration has a different column count from the header's.

**Whole read.** Every row of every wanted column, in file order.

**Range read.** The wanted rows are those whose index-column value `v` satisfies `start <= v < stop`, in the index
column's unit. The reader selects the chunks whose bounds intersect the range, decodes the index column of the first
and last selected chunk to find the exact rows, and decodes only the chunks it needs. The number of rows is known before
the other columns are decoded. A range with `start >= stop` selects no row and is not an error. A range read of a file
with no index column MUST be refused.

**Columns.** A read names the columns it wants. A column that a wanted column is anchored on, or reads as a feature, is
decoded as well and not returned.

A reader checks the frames it decodes: a frame of a column that is neither wanted nor read by a wanted column is not
checked by a read, and a verification decodes every frame.

**Parallelism** is the reader's choice and never part of the file: frames are independent.

## Writing

A writer MUST produce a file this chapter and the others allow, and MUST read its own output back and compare it with
the values it was given before it publishes it. A writer MUST refuse, rather than store inexactly:

- a value the column's word cannot hold (a number no decimal grid up to 12 decimals holds exactly, an integer outside
  the column's `bytes` and `signed`, a step the anchor's `scale` does not divide);
- an index column that decreases;
- a table whose columns differ in length.

An index column with equal neighbours is allowed.

## Limits

A reader MUST refuse a file that exceeds any of these. They bound the memory a hostile file can make a reader use.

| Limit | Value |
| --- | ---: |
| columns | 255 |
| features of one column | 8 |
| contexts of one column (product of the radices of its features) | 65,536 |
| symbols of one column's alphabet | 1,024 |
| `state_bits` | 12 |
| `group` | 8 |
| `grid` | 12 |
| declaration, decompressed | 65,536 |
| model, decompressed | 4 MiB |
| `chunk_rows` | 2^24 |
| table cells of all modelled columns (declared contexts × `2^state_bits`) | 2^28 |
| metadata entries | 255 |

## Compatibility

- A word's meaning never changes. A new meaning is a new word with a new name.
- A reader refuses what it does not know, by name or number, and never guesses: an unknown word, an unknown `required`
  bit, an unknown `version`.
- `version` changes only when the bytes of the header, section, index or frame head change. Adding a word changes no
  version, so a file is readable by every reader that knows the words it uses.
- A `required` bit is for a feature of the file layout a reader must understand to read the file correctly. A feature a reader may
  ignore needs no bit and is carried in the metadata.
- A writer's output for the same input MAY differ between releases; the values a reader decodes from it MUST NOT.

## Errors

A reader reports a refusal in one of three classes. The message names the cause: the field, the number, the column.

| Class | Refusals |
| --- | --- |
| `format` | the bytes are not a readable file: magic, version, `required`, reserved fields, lengths, offsets, checksums, limits, frames that disagree with their column; and a declaration the grammar or a word's parameter table refuses: not canonical, bytes left over or missing, an unknown word, an unknown or mistyped parameter, a parameter out of range, more than 8 features, an `index_column` that is neither 255 nor below the column count; a declaration whose column count differs from the header's |
| `schema` | a well-formed declaration that breaks a [combination rule](declaration.md#combination-rules), or disagrees with the header in `chunk_rows` against `group` |
| `data` | a writer cannot store the values it was given |
