// What a container does with the files in its slots: verification and the plan of a put (spec/container.md).

#pragma once

#include "container/container.hpp"

namespace ccf
{

// What a verification found: the filled slots, the segments no slot names (dead) with their bytes, and the bytes after
// the last complete segment (an unfinished append).
struct ContainerReport
{
    int64_t filled = 0;
    int64_t dead = 0;
    int64_t dead_bytes = 0;
    int64_t tail_bytes = 0;
};

// Checks the head, every slot, the walk of the segments against the slots, and every live segment as a file (`workers`
// as in `verify_file`). Throws Kind::Format naming the slot, or the class of the segment's own refusal prefixed by the slot.
ContainerReport verify_container(const uint8_t *data, size_t size, int32_t workers);

// `plan_put` for a segment that must also open as a file (the refusal of `open_file`, Kind::Format or Kind::Schema).
PutPlan plan_segment_put(const uint8_t *data, size_t size, uint32_t k, const uint8_t *segment, size_t segment_size);

// `plan_add` for a segment that must also open as a file.
PutPlan plan_segment_add(uint32_t slots, uint32_t k, uint64_t end, const uint8_t *segment, size_t segment_size);

} // namespace ccf
