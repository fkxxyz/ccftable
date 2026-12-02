// Shared by the fuzz targets: a call may refuse (any status but CCF_INTERNAL), it may not crash, and it may not report an
// internal failure, which is the library finding a state it believes impossible.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "ccf.h"

inline int32_t expect_no_internal(int64_t status)
{
    if (status == CCF_INTERNAL)
        __builtin_trap();
    return static_cast<int32_t>(status);
}

// CRC-32 with the zlib polynomial, which is what a file's metadata checksum is.
inline uint32_t crc32(const uint8_t *data, size_t size)
{
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; i++)
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}
