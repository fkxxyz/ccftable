// Any bytes as a file: open, describe, verify (decodes every frame of every column), read a window and select a range.
#include <cstring>
#include <vector>

#include "common.hpp"

extern "C" size_t LLVMFuzzerMutate(uint8_t *data, size_t size, size_t max_size);

// A mutated file is refused at its checksum or its length almost every time, and nothing behind them runs. Three times in
// four the mutator therefore repairs what a writer would have got right (the payload length and the CRC-32 of the header,
// section and index), so the bytes that matter reach the parser; the fourth time they are left as mutated.
extern "C" size_t LLVMFuzzerCustomMutator(uint8_t *data, size_t size, size_t max_size, unsigned int seed)
{
    size = LLVMFuzzerMutate(data, size, max_size);
    if (size < 48 || seed % 4 == 0)
        return size;
    uint32_t section, chunks, columns;
    std::memcpy(&section, data + 28, 4);
    std::memcpy(&chunks, data + 20, 4);
    std::memcpy(&columns, data + 24, 4);
    const uint64_t prefix = 48 + uint64_t{section} + uint64_t{chunks} * (16 + 12 * uint64_t{columns});
    if (prefix > size)
        return size;
    const uint64_t payload = size - prefix;
    std::memcpy(data + 32, &payload, 8);
    std::memset(data + 40, 0, 4);
    const uint32_t crc = crc32(data, static_cast<size_t>(prefix));
    std::memcpy(data + 40, &crc, 4);
    return size;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    ccf_file *file = nullptr;
    if (expect_no_internal(ccf_open(data, static_cast<int64_t>(size), &file)) < 0)
        return 0;
    ccf_info info{};
    ccf_file_info(file, &info);
    std::vector<char> text(static_cast<size_t>(ccf_file_schema(file, nullptr, 0)) + 1);
    ccf_file_schema(file, text.data(), static_cast<int64_t>(text.size()));
    for (int32_t i = 0; i < ccf_file_metadata_count(file); i++)
    {
        ccf_entry entry{};
        ccf_file_metadata(file, i, &entry);
    }
    expect_no_internal(ccf_verify(file, 2));

    // A window of at most 4096 rows into f64 arrays, one per column, wherever the window starts.
    const int64_t rows = info.rows < 4096 ? info.rows : 4096;
    const int64_t first = info.rows > rows ? static_cast<int64_t>(size) % (info.rows - rows + 1) : 0;
    std::vector<std::vector<double>> arrays(static_cast<size_t>(info.columns), std::vector<double>(static_cast<size_t>(rows)));
    std::vector<ccf_slot> slots(arrays.size());
    std::vector<ccf_sink> sinks(arrays.size());
    for (size_t c = 0; c < arrays.size(); c++)
    {
        slots[c] = ccf_slot{static_cast<int32_t>(c), CCF_F64, 0, 1};
        sinks[c] = ccf_sink{reinterpret_cast<uint8_t *>(arrays[c].data()), 8, &slots[c], 1, 0};
    }
    ccf_read_item item{file, first, rows, sinks.data(), static_cast<int32_t>(sinks.size()), 0};
    expect_no_internal(ccf_read(&item, 1, 2));

    int64_t from = 0, count = 0;
    expect_no_internal(ccf_range_rows(file, static_cast<int64_t>(size), static_cast<int64_t>(size) * 1000003, &from, &count));
    ccf_close(file);
    return 0;
}
