// Any bytes as a container: the head, every slot, each segment opened as a file and verified, the verification of the whole
// container, and the writer's plans (a put, and an add to a container written whole) for a segment taken from the container itself.
#include <cstring>
#include <vector>

#include "common.hpp"

extern "C" size_t LLVMFuzzerMutate(uint8_t *data, size_t size, size_t max_size);

// A mutated container is refused at its header or its slots almost every time, and nothing behind them runs. Three times
// in four the mutator therefore repairs what a writer would have got right (the CRC-32 of the header and of every slot
// that is not empty), so the bytes that matter reach the walk and the segments; the fourth time they are left as mutated.
extern "C" size_t LLVMFuzzerCustomMutator(uint8_t *data, size_t size, size_t max_size, unsigned int seed)
{
    size = LLVMFuzzerMutate(data, size, max_size);
    if (size < 16 || seed % 4 == 0)
        return size;
    uint32_t slots;
    std::memcpy(&slots, data + 8, 4);
    const uint32_t crc = crc32(data, 12);
    std::memcpy(data + 12, &crc, 4);
    for (uint64_t k = 0; k < slots && 32 + 16 * k <= size; k++)
    {
        uint8_t *slot = data + 16 + 16 * k;
        static const uint8_t zero[16] = {};
        if (std::memcmp(slot, zero, 16) == 0)
            continue;
        const uint32_t slot_crc = crc32(slot, 12);
        std::memcpy(slot + 12, &slot_crc, 4);
    }
    return size;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const int64_t bytes = static_cast<int64_t>(size);
    const int32_t slots = expect_no_internal(ccf_container_slots(data, bytes));
    if (slots < 0)
        return 0;
    const uint8_t *segment = nullptr;
    uint32_t segment_size = 0;
    // The first slots and the last: opening every one of 65,536 would spend the run on a table of garbage.
    for (int32_t i = 0; i < (slots < 70 ? slots : 70); i++)
    {
        const int32_t k = i < 64 ? i : slots - (i - 63);
        uint64_t offset = 0;
        uint32_t length = 0;
        if (expect_no_internal(ccf_container_slot(data, bytes, k, &offset, &length)) != CCF_SLOT_FILLED)
            continue;
        ccf_file *file = nullptr;
        if (expect_no_internal(ccf_open(data + offset, length, &file)) < 0)
            continue;
        expect_no_internal(ccf_verify(file, 1));
        ccf_close(file);
        if (segment == nullptr)
        {
            segment = data + offset;
            segment_size = length;
        }
    }
    ccf_container_report report{};
    expect_no_internal(ccf_container_verify(data, bytes, 1, &report));
    ccf_container_put put{};
    if (segment != nullptr)
        expect_no_internal(ccf_container_plan_put(data, bytes, static_cast<int32_t>(size % static_cast<size_t>(slots)), segment,
                                                  segment_size, &put));
    if (segment != nullptr) // the same plan for a container written whole, from an end the input chooses
        expect_no_internal(ccf_container_plan_add(slots, static_cast<int32_t>(size % static_cast<size_t>(slots)),
                                                  static_cast<uint64_t>(size) * 0x100000001ull, segment, segment_size, &put));
    return 0;
}
