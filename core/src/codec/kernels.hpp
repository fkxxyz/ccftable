// The row loops of a decode: one modelled column of one chunk, and one block of a planes column. Compiled apart from the
// orchestration so each file keeps only what its loops use.

#pragma once

#include "codec/internal.hpp"

namespace ccf
{

enum TansStatus : int32_t
{
    TANS_OK = 0,
    TANS_LANE = 1,   // rule F4
    TANS_UNUSED = 2, // rule F6
};

struct TansInput
{
    const Column *column;
    const ColumnModel *model;
    const uint8_t *bits;       // the lane streams
    uint64_t lane_offset[LANES];
    int64_t lane_limit[LANES]; // absolute bit position a lane may reach: 8 * (offset + length) - 64
    int64_t lane_base[LANES];
    int32_t rows, steps, lane_size;
    const uint16_t *external;
    const int64_t *const *values;
    int64_t *out;
    BookMap::View book;
    const int64_t *book_key;
};

// Decodes the lanes of one frame into `in.out`. Never throws: the status says which rule a lane broke.
int32_t run_tans(const Column &column, int32_t col, const TansInput &in);

// Rows [from, to) of a planes column of `rows` rows: bytes to integers, zigzag and the anchor, into `vals`.
void planes_block_any(uint32_t width, const Column &column, int32_t col, const uint8_t *planes, int32_t rows,
                      int32_t from, int32_t to, int64_t base, int64_t *acc, const int64_t *const *values, int64_t *vals);

} // namespace ccf
