// The head and the slots of a container, the walk of its segments, and the writer's plan (spec/container.md).

#include "container.hpp"

#include <algorithm>
#include <cstring>
#include <string>

#include "layout/wire.hpp"

namespace ccf
{
namespace
{

constexpr uint8_t kMagic[4] = {'C', 'C', 'F', 'C'};
constexpr size_t kCovered = 12; // the checksum of the header and of a slot covers their first 12 bytes and sits after them

bool mul(uint64_t a, uint64_t b, uint64_t &out)
{
    if (a != 0 && b > UINT64_MAX / a)
        return false;
    out = a * b;
    return true;
}

bool add(uint64_t a, uint64_t b, uint64_t &out)
{
    if (b > UINT64_MAX - a)
        return false;
    out = a + b;
    return true;
}

uint64_t round_up(uint64_t n)
{
    return (n + kSegmentAlign - 1) & ~(kSegmentAlign - 1);
}

// Where a segment goes once the file is cut at `cut`: the next multiple of 8, and the 16 bytes of its slot. The one place
// that computes it, so a put and a whole write give the same bytes.
PutPlan place_segment(uint32_t k, uint64_t cut, uint64_t segment_size)
{
    if (cut > kMaxContainer)
        refuse(Kind::Argument, "the container would pass 2^63 - 1 bytes");
    PutPlan plan;
    plan.cut = cut;
    plan.offset = round_up(cut);
    if (plan.offset > kMaxContainer - segment_size)
        refuse(Kind::Argument, "the container would pass 2^63 - 1 bytes");
    plan.slot_at = kContainerHeaderSize + uint64_t{k} * kSlotSize;
    write_slot(plan.slot, plan.offset, uint32_t(segment_size));
    return plan;
}

} // namespace

ContainerHead parse_container(const uint8_t *data, size_t size)
{
    if (size < kContainerHeaderSize)
        refuse(Kind::Format, "container of " + std::to_string(size) + " bytes is shorter than its 16-byte header");
    if (std::memcmp(data, kMagic, sizeof kMagic) != 0)
        refuse(Kind::Format, "not a CCF container: the first four bytes are not 'CCFC'");
    const uint16_t version = load<uint16_t>(data + 4);
    if (version != kContainerVersion)
        refuse(Kind::Format, "container version " + std::to_string(version) + " is not readable (this reader reads version 1)");
    if (const uint16_t required = load<uint16_t>(data + 6); required != 0)
    {
        int bit = 0;
        while (!((required >> bit) & 1))
            bit++;
        refuse(Kind::Format, "required feature bit " + std::to_string(bit) + " of the container is set and not understood");
    }
    ContainerHead head;
    head.slot_count = load<uint32_t>(data + 8);
    if (head.slot_count == 0 || head.slot_count > kMaxSlots)
        refuse(Kind::Format, "slot_count " + std::to_string(head.slot_count) + " is outside 1 to 65536");
    if (crc32(data, kCovered) != load<uint32_t>(data + kCovered))
        refuse(Kind::Format, "header_crc does not match the container header");
    head.segments_start = kContainerHeaderSize + uint64_t{head.slot_count} * kSlotSize;
    if (size < head.segments_start)
        refuse(Kind::Format, "container of " + std::to_string(size) + " bytes ends inside its " +
                                 std::to_string(head.slot_count) + " slots");
    return head;
}

ContainerSlot read_slot(const uint8_t *data, const ContainerHead &head, uint32_t k)
{
    if (k >= head.slot_count)
        refuse(Kind::Argument, "slot " + std::to_string(k) + " is outside 0 to " + std::to_string(head.slot_count - 1));
    const uint8_t *at = data + kContainerHeaderSize + size_t{k} * kSlotSize;
    uint8_t raw[kSlotSize];
    bool sound = false;
    for (int attempt = 0; attempt < 2 && !sound; attempt++)
    {
        std::memcpy(raw, at, kSlotSize);
        static const uint8_t zero[kSlotSize] = {};
        if (std::memcmp(raw, zero, kSlotSize) == 0)
            return {};
        sound = crc32(raw, kCovered) == load<uint32_t>(raw + kCovered);
    }
    const std::string name = "slot " + std::to_string(k) + ": ";
    if (!sound)
        refuse(Kind::Format, name + "slot_crc does not match");
    ContainerSlot s;
    s.filled = true;
    s.offset = load<uint64_t>(raw);
    s.length = load<uint32_t>(raw + 8);
    if (s.offset % kSegmentAlign != 0)
        refuse(Kind::Format, name + "offset " + std::to_string(s.offset) + " is not a multiple of 8");
    if (s.offset < head.segments_start)
        refuse(Kind::Format, name + "offset " + std::to_string(s.offset) + " is below the start of the segments, " +
                                 std::to_string(head.segments_start));
    if (s.length == 0)
        refuse(Kind::Format, name + "length is 0");
    if (s.length > UINT64_MAX - s.offset)
        refuse(Kind::Format, name + "offset + length wraps");
    return s;
}

std::vector<uint8_t> create_container(uint32_t slots)
{
    if (slots == 0 || slots > kMaxSlots)
        refuse(Kind::Argument, std::to_string(slots) + " slots is outside 1 to 65536");
    std::vector<uint8_t> out(kContainerHeaderSize + size_t{slots} * kSlotSize);
    std::memcpy(out.data(), kMagic, sizeof kMagic);
    store<uint16_t>(out.data() + 4, kContainerVersion);
    store<uint16_t>(out.data() + 6, 0);
    store<uint32_t>(out.data() + 8, slots);
    store<uint32_t>(out.data() + kCovered, crc32(out.data(), kCovered));
    return out;
}

void write_slot(uint8_t *out, uint64_t offset, uint32_t length)
{
    store<uint64_t>(out, offset);
    store<uint32_t>(out + 8, length);
    store<uint32_t>(out + kCovered, crc32(out, kCovered));
}

void require_segment_size(uint64_t size)
{
    if (size == 0 || size > kMaxSegment)
        refuse(Kind::Argument, "a segment of " + std::to_string(size) + " bytes is empty or has 2^32 bytes or more");
}

Walk walk_segments(const uint8_t *data, size_t size, const ContainerHead &head)
{
    static const uint8_t magic[4] = {'C', 'C', 'F', 0};
    Walk walk;
    walk.end = head.segments_start;
    uint64_t pos = head.segments_start;
    while (size - pos >= kHeaderSize && std::memcmp(data + pos, magic, sizeof magic) == 0)
    {
        // The length the header's fields state, as stored and without wrapping; the other fields are not looked at.
        const uint8_t *h = data + pos;
        const uint64_t per_chunk = kBoundsSize + kFrameEntrySize * uint64_t{load<uint32_t>(h + 24)};
        uint64_t index = 0, total = 0;
        if (!mul(load<uint32_t>(h + 20), per_chunk, index) || !add(kHeaderSize, load<uint32_t>(h + 28), total) ||
            !add(total, index, total) || !add(total, load<uint64_t>(h + 32), total) || total > size - pos)
            break;
        walk.segments.push_back({pos, total});
        walk.end = pos + total;
        const uint64_t next = round_up(walk.end);
        const uint64_t padding_end = std::min<uint64_t>(next, size);
        if (std::any_of(data + walk.end, data + padding_end, [](uint8_t b) { return b != 0; }) || next > size)
            break;
        pos = next;
    }
    return walk;
}

PutPlan plan_put(const uint8_t *data, size_t size, uint32_t k, uint64_t segment_size)
{
    const ContainerHead head = parse_container(data, size);
    if (k >= head.slot_count)
        refuse(Kind::Argument, "slot " + std::to_string(k) + " is outside 0 to " + std::to_string(head.slot_count - 1));
    require_segment_size(segment_size);
    // The end of the last live segment. ContainerSlot `k` is about to be written, so it counts only while it is sound; any other
    // slot that is not leaves the end unknown.
    uint64_t cut = head.segments_start;
    for (uint32_t j = 0; j < head.slot_count; j++)
    {
        ContainerSlot s;
        try
        {
            s = read_slot(data, head, j);
        }
        catch (const Error &e)
        {
            if (j == k)
                continue;
            refuse(Kind::Format, std::string("the container is damaged: ") + e.what());
        }
        if (!s.filled)
            continue;
        if (s.beyond(size))
        {
            if (j == k)
                continue;
            refuse(Kind::Format, "the container is damaged: slot " + std::to_string(j) + " ends beyond the end of the file");
        }
        cut = std::max(cut, s.offset + s.length);
    }
    return place_segment(k, cut, segment_size);
}

PutPlan plan_add(uint32_t slots, uint32_t k, uint64_t end, uint64_t segment_size)
{
    if (slots == 0 || slots > kMaxSlots)
        refuse(Kind::Argument, std::to_string(slots) + " slots is outside 1 to 65536");
    if (k >= slots)
        refuse(Kind::Argument, "slot " + std::to_string(k) + " is outside 0 to " + std::to_string(slots - 1));
    require_segment_size(segment_size);
    return place_segment(k, std::max(end, kContainerHeaderSize + uint64_t{slots} * kSlotSize), segment_size);
}

} // namespace ccf
