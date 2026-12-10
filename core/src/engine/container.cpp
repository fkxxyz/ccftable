#include "container.hpp"

#include <algorithm>
#include <string>

#include "file.hpp"

namespace ccf
{
namespace
{

struct Named
{
    uint32_t slot;
    ContainerSlot value;
};

} // namespace

ContainerReport verify_container(const uint8_t *data, size_t size, int32_t workers)
{
    const ContainerHead head = parse_container(data, size);
    std::vector<Named> filled;
    for (uint32_t k = 0; k < head.slot_count; k++)
        if (const ContainerSlot s = read_slot(data, head, k); s.filled)
            filled.push_back({k, s});

    const Walk walk = walk_segments(data, size, head);
    // Which slot names each walked segment, -1 for none.
    std::vector<int64_t> named(walk.segments.size(), -1);
    for (const Named &n : filled)
    {
        const std::string name = "slot " + std::to_string(n.slot) + ": ";
        if (n.value.beyond(size))
            refuse(Kind::Format, name + "its segment ends at " + std::to_string(n.value.offset + n.value.length) +
                                     ", beyond the end of the file (" + std::to_string(size) + " bytes)");
        const auto at = std::lower_bound(walk.segments.begin(), walk.segments.end(), n.value.offset,
                                         [](const Segment &s, uint64_t offset) { return s.offset < offset; });
        if (at == walk.segments.end() || at->offset != n.value.offset)
            refuse(Kind::Format, name + "offset " + std::to_string(n.value.offset) + " is " +
                                     (n.value.offset >= walk.end ? "in the unfinished tail" : "not the start of a segment"));
        if (at->length != n.value.length)
            refuse(Kind::Format, name + "length " + std::to_string(n.value.length) + " differs from the segment's " +
                                     std::to_string(at->length));
        int64_t &by = named[size_t(at - walk.segments.begin())];
        if (by >= 0)
            refuse(Kind::Format, "slots " + std::to_string(by) + " and " + std::to_string(n.slot) + " name the same segment");
        by = n.slot;
    }

    for (const Named &n : filled)
    {
        try
        {
            verify_file(*open_file(data + n.value.offset, n.value.length), workers);
        }
        catch (const Error &e)
        {
            refuse(e.kind, "slot " + std::to_string(n.slot) + ": " + e.what());
        }
    }

    ContainerReport report;
    report.filled = int64_t(filled.size());
    for (size_t i = 0; i < named.size(); i++)
        if (named[i] < 0)
        {
            report.dead++;
            report.dead_bytes += int64_t(walk.segments[i].length);
        }
    report.tail_bytes = int64_t(size - walk.end);
    return report;
}

PutPlan plan_segment_put(const uint8_t *data, size_t size, uint32_t k, const uint8_t *segment, size_t segment_size)
{
    require_segment_size(segment_size);
    open_file(segment, segment_size);
    return plan_put(data, size, k, segment_size);
}

PutPlan plan_segment_add(uint32_t slots, uint32_t k, uint64_t end, const uint8_t *segment, size_t segment_size)
{
    require_segment_size(segment_size);
    open_file(segment, segment_size);
    return plan_add(slots, k, end, segment_size);
}

} // namespace ccf
