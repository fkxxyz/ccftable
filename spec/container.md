# CCF container, version 1

**Status: version 1, implemented; frozen at the first release that carries it.** A container holds many CCF files,
each one table, in one file, so that an archive of many small tables is a few large files. It adds no layout to a table:
[format.md](format.md) is untouched, and every segment of a container is a complete CCF file of layout 1 byte for byte. The
key words MUST, MUST NOT, SHOULD and MAY are used as in RFC 2119.

A reader MUST treat every file as hostile: every offset, length and count is checked before it is used. All integers are
little-endian. Sizes are in bytes. CRC-32 is the zlib polynomial, as in [format.md](format.md#header).

## File layout

```
header (16) | slot table (slot_count × 16) | segments
```

The segments start at `16 + 16 × slot_count`, a multiple of 16. A segment is a CCF file and starts at a multiple of 8;
the bytes between a segment and the next are zero.

### Header

| Offset | Size | Field | Meaning |
| ---: | ---: | --- | --- |
| 0 | 4 | `magic` | `43 43 46 43` (`CCFC`) |
| 4 | 2 | `version` | 1 |
| 6 | 2 | `required` | bit mask of features the reader must understand; 0 in version 1 |
| 8 | 4 | `slot_count` | slots, 1 to 65,536 |
| 12 | 4 | `header_crc` | CRC-32 of bytes 0 to 11 |

A reader MUST refuse a file when: `magic` differs; `version` is not one it reads, naming the number; any bit of
`required` is set that it does not understand, naming the bit; `slot_count` is 0 or above 65,536; `header_crc` differs; or
the file is shorter than the end of the slot table. The field checks come before the checksum check, so a container of
another version is refused by its version.

### Slot

| Offset | Size | Field | Meaning |
| ---: | ---: | --- | --- |
| 0 | 8 | `offset` | where the segment starts, from the start of the file |
| 8 | 4 | `length` | bytes of the segment |
| 12 | 4 | `slot_crc` | CRC-32 of bytes 0 to 11 of the slot |

A slot of sixteen zero bytes is **empty**: it names no segment and has no checksum. Any other slot is **filled**, and a
reader MUST refuse it, naming its number, and no other slot, when: `slot_crc` differs; `offset` is not a multiple of 8 or
is below the start of the segments; `length` is 0; or `offset + length` wraps. Refusing a slot is not refusing the file:
the other slots stay readable.

A slot is a number. What it stands for (an hour, a day, a symbol) belongs to the application, and the container never
reads it. A slot number at or above `slot_count` is a wrong call by the reader's caller and not a refusal of the file.

### Segment

The `length` bytes at `offset` are one CCF file ([format.md](format.md)), and a reader hands exactly those bytes to its CCF
reader, which refuses a file whose length differs from the one its own header states. Segments MAY have different
declarations and different layout versions that the reader knows: each is read by what it says itself. Two filled slots
MUST NOT name overlapping bytes.

## Reading

A reader opens a container by reading the length of the file, once, and everything it does is against that length.

- A filled slot whose segment ends beyond that length is **absent for this reader**, not refused: a writer appended the
  segment after the reader looked at the file (see Writing), and the reader sees the container as it was. A reader that
  wants what was written since opens the container again.
- A slot is written in place while a reader may be reading it, so a reader whose 16 bytes of a slot fail `slot_crc`
  reads them once more before it refuses the slot.
- A read of slot `k` opens the segment as a CCF file and reads it as one. No other segment is touched, so a container of a
  month costs one open and one slot read for an hour.
- A reader MAY map the file once and open any number of segments from the mapping.

**Verification** goes further and checks what a read does not. It checks every slot as above, then walks the segments
from the start of the segment region. A position **holds a complete CCF file** when at least 48 bytes remain, they start
with the CCF magic (`43 43 46 00`), and the total length `48 + section_length + chunk_count × (16 + 12 × column_count) +
payload_length`, computed from the header's fields as stored and without wrapping, does not pass the end of the file; the
walk does not look at any other field of the header. The next position is the end of that file rounded up to a multiple
of 8, and the bytes between must be zero. The walk ends at the end of the file, or at the first position that does not
hold a complete CCF file or whose bytes before it are not zero: what lies from the end of the last walked segment is the
**tail**, an unfinished append, and is not an error. Verification MUST refuse a filled slot that is beyond the length of
the file, whose offset the walk did not reach, or whose length differs from the walked segment's (a slot in the tail is
one of these), and two filled slots that name the same segment. Segments the walk reaches that no slot names are **dead**:
a replaced segment, and not an error. Every live segment is verified as a CCF file.

A verification that refuses reads the length of the file again and, when it has changed, verifies once more on the new
length, so a writer's commit between its two looks is not reported.

## Writing

One writer at a time: the format has no lock, and the application provides one. A writer MUST do these in order, and a
reader that finds the file at any point between two of them sees a container this chapter allows. A writer MUST refuse
a segment that is not a CCF file it would open ([format.md](format.md#reading)), or that is empty or has 2^32 bytes or
more, before it changes anything; and it MUST refuse a container in which a filled slot other than the one it writes is
refused or ends beyond the end of the file, because the end of the last live segment, which step 2 depends on, cannot be
known: that container is repaired by putting segments in its damaged slots.

1. **Create**: write the header and a slot table of zero bytes to a temporary name in the directory, make it durable, and
   rename it into place. A container never exists half made.
2. **Put a segment in slot `k`**: cut the file at the end of the last live segment (the greatest `offset + length` of
   the filled slots, slot `k` among them while it is filled and sound; the segment region's start when there is none),
   which removes an unfinished append and every dead segment after the last live one, and nothing a slot names; append
   zero bytes up to a multiple of 8 and then the segment; make the file durable.
3. **Commit**: write the sixteen bytes of slot `k` in place and make them durable. Until it is written the segment is
   unnamed, and a crash leaves it to be cut by the next writer.

A writer that holds every segment before it starts MAY write the container **whole** instead of putting them one by one,
because a put makes the file durable twice per segment and a month of hourly segments is then a thousand flushes. It
creates a temporary name in the directory, writes the zero head as in step 1, then each segment in the order it chooses, each at
the next multiple of 8 after the one before with zero bytes between, then writes the head again with every slot filled,
makes the file durable once, and renames it into place. It refuses what a put refuses (a segment that is not a CCF file it
would open, one that is empty or has 2^32 bytes or more, a slot outside the table, a container past 2^63 − 1 bytes) before
the rename, and it names no slot twice. The container appears complete or not at all, and it has no dead segment
and no tail, so the walk finds exactly the segments the slots name. A container already at the path is replaced; a reader
that has it open keeps the old file, and reads the new one when it opens the path again (where the platform will not
replace a file that is open, as Windows will not, the writer fails and the old file is untouched).

A slot written over a filled slot **replaces** its segment: the old bytes stay, dead, until the application rewrites the
container, and a reader that looked before the commit reads the old segment until it opens the container again. A slot is
written at one place in one 16-byte write, which the format takes not to tear on a disk that writes a sector at once; a
torn write fails its `slot_crc` and is refused as above, and the application, which knows what each segment holds, puts
a segment in the slot again.

## Limits

A reader MUST refuse what exceeds any of these.

| Limit | Value |
| --- | ---: |
| slots | 65,536 |
| a segment | 2^32 − 1 bytes |
| a container | 2^63 − 1 bytes |

## Compatibility

- `version` changes only when the bytes of the header, the slot or the walk change. A segment's own `version` is its own:
  a container of version 1 holds files of any layout its reader knows.
- A `required` bit is for a container feature a reader must understand; a feature it may ignore needs no bit.
- A writer's output for the same segments MAY differ between releases only in which bytes are dead; the segments a reader
  decodes MUST NOT.

## Design notes

- **A slot table, not a directory.** A directory that a commit appends grows with the segments, so for a small stream a
  month's directories would outweigh its data; one that a commit rewrites in place moves the whole index. A table of fixed
  slots is written once and costs sixteen bytes a commit.
- **Segments are the files, unchanged.** An existing archive of CCF files becomes containers by copying bytes, and the copy
  is checked by comparing bytes, with no table decoded. A segment costs what its file cost, and a segment cut out of a
  container is a CCF file.
- **Two ways to write, one layout.** A put is for a store that grows by one segment at a time while readers read; a whole
  write is for an application that holds all the segments (a migration, a rewrite that drops dead bytes) and wants one flush
  rather than two a segment. Both place a segment by the same plan, so the same segments in the same order give the same
  bytes.
- **No rows appended to a table.** The model of a table needs every row ([design.md](../docs/design.md#limits-of-the-first-release)),
  so growth is a new segment, never a longer one.
- **What a backup sees.** A container whose writer is done never changes. One still written changes in a slot, near the
  front, and grows at the end, so a tool that copies only appended bytes is wrong for it and one that re-reads a changed file
  is right; the cost is that file's size, read in order.
