// A container of spec/container.md: many CCF files, each in a numbered slot of one file.
//
// This area works on bytes only and knows no file layout beyond the 48 header bytes the walk reads: it parses the head
// (header and slot table) of untrusted bytes, reads a slot, finds the complete files from the start of the segments,
// makes a new head, and decides what a writer does to put a segment in a slot (`plan_put`, `plan_add`). The caller does the file
// work, in the order spec/container.md "Writing" gives, and reads a segment as a file with the engine.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "common.hpp"

namespace ccf
{

inline constexpr uint16_t kContainerVersion = 1;
inline constexpr size_t kContainerHeaderSize = 16;
inline constexpr size_t kSlotSize = 16;
inline constexpr uint32_t kMaxSlots = 1u << 16;
inline constexpr uint64_t kMaxSegment = 0xFFFFFFFFull;
inline constexpr uint64_t kMaxContainer = (uint64_t{1} << 63) - 1;
inline constexpr uint64_t kSegmentAlign = 8;

// The checked header: the slot table follows it, then the segments from `segments_start`.
struct ContainerHead
{
    uint32_t slot_count = 0;
    uint64_t segments_start = 0;
};

// Throws `Error` (Kind::Format) naming the field and the number for any byte that makes the container unreadable; the file
// must also reach the end of its slot table.
ContainerHead parse_container(const uint8_t *data, size_t size);

// A slot read from the table: empty, or filled with the segment it names (which may end beyond the bytes: `beyond`).
struct ContainerSlot
{
    bool filled = false;
    uint64_t offset = 0;
    uint32_t length = 0;
    bool beyond(size_t size) const { return offset > size || length > size - offset; }
};

// Throws Kind::Format naming slot `k` for a filled slot that breaks a rule (a checksum that differs twice, an offset that
// is not a multiple of 8 or lies below the segments, length 0, an end that wraps), and Kind::Argument for a slot number
// the table does not have. A checksum that differs is checked once more on a second copy of the 16 bytes, because a
// writer may be writing the slot while it is read.
ContainerSlot read_slot(const uint8_t *data, const ContainerHead &head, uint32_t k);

// The head of a new container: the header and `slots` zero slots (Kind::Argument outside 1 to 65,536).
std::vector<uint8_t> create_container(uint32_t slots);

// The 16 bytes of a filled slot.
void write_slot(uint8_t *out, uint64_t offset, uint32_t length);

// Throws Kind::Argument for a segment a container cannot hold: empty, or 2^32 bytes or more.
void require_segment_size(uint64_t size);

// A segment of a walk: where it starts and how long it is.
struct Segment
{
    uint64_t offset = 0;
    uint64_t length = 0;
};

// The complete CCF files from the start of the segments, in order, and the end of the last one (the start of the
// segments when there is none); what lies after is the tail, an unfinished append.
struct Walk
{
    std::vector<Segment> segments;
    uint64_t end = 0;
};
Walk walk_segments(const uint8_t *data, size_t size, const ContainerHead &head);

// What a writer does to put a segment of `segment_size` bytes in slot `k`: cut the file to `cut` bytes, write zeros up to
// `offset` and the segment there, make them durable, then write the 16 bytes `slot` at `slot_at`.
struct PutPlan
{
    uint64_t cut = 0;
    uint64_t offset = 0;
    uint64_t slot_at = 0;
    uint8_t slot[kSlotSize] = {};
};

// Throws Kind::Format for a container whose head is refused or in which a slot other than `k` is refused or ends beyond
// the bytes, and Kind::Argument for a slot number the table does not have, a segment `require_segment_size` refuses, or a
// container that would pass 2^63 - 1 bytes.
PutPlan plan_put(const uint8_t *data, size_t size, uint32_t k, uint64_t segment_size);

// The same plan for a container written whole, whose bytes the caller does not hold: `end` is the end of the segment before
// (0 when there is none), so the segment goes at the next multiple of 8 from there, or from the end of the slot table when
// that is later; `cut` is that start. Throws Kind::Argument for a slot count outside 1 to 65,536, a slot outside the table,
// a segment `require_segment_size` refuses, or a container that would pass 2^63 - 1 bytes.
PutPlan plan_add(uint32_t slots, uint32_t k, uint64_t end, uint64_t segment_size);

} // namespace ccf
