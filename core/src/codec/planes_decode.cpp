// The decode loops are measured faster unrolled (about 5% on modelled columns, 6% on planes).
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("unroll-loops")
#endif

#include "codec/kernels.hpp"

namespace ccf
{

namespace
{

// One block of a planes column, rows [from, to), as passes with no branch inside them: bytes to integers, zigzag, the
// anchor. `vals` receives the stored integers of the block.
template <uint32_t WIDTH>
void planes_block(const Column &column, int32_t col, const uint8_t *planes, int32_t rows, int32_t from, int32_t to,
                  int64_t base, int64_t *acc_io, const int64_t *const *values, int64_t *vals)
{
    const int32_t n = to - from;
    const size_t plane_rows = size_t(rows);
    uint64_t *raw = reinterpret_cast<uint64_t *>(vals);
    {
        const uint8_t *plane = planes + size_t(from);
        for (int32_t i = 0; i < n; i++)
            raw[i] = plane[i];
    }
    for (uint32_t b = 1; b < WIDTH; b++)
    {
        const uint8_t *plane = planes + b * plane_rows + size_t(from);
        const uint32_t shift = 8u * b;
        for (int32_t i = 0; i < n; i++)
            raw[i] |= uint64_t(plane[i]) << shift;
    }
    if (column.zigzag)
        for (int32_t i = 0; i < n; i++)
            vals[i] = int64_t(raw[i] >> 1) ^ -int64_t(raw[i] & 1);
    if (column.form != FORM_ANCHORED)
        return;
    const int64_t bias = column.anchor_bias;
    const int64_t step_scale = column.subtract_sign_scale;
    if (column.anchor == col)
    {
        int64_t acc = *acc_io;
        int32_t i = 0;
        if (from == 0 && n > 0)
        {
            acc = wrap_add(wrap_add(base, bias), wrap_mul(vals[0], step_scale));
            vals[0] = acc;
            i = 1;
        }
        for (; i < n; i++)
        {
            acc = wrap_add(wrap_add(acc, bias), wrap_mul(vals[i], step_scale));
            vals[i] = acc;
        }
        *acc_io = acc;
        return;
    }
    const int64_t lag = column.anchor_lag;
    const int64_t *a = values[column.anchor];
    // A value anchor names no other column.
    const int64_t *b = column.anchor_kind != ANCHOR_VALUE ? values[column.anchor_other] : nullptr;
    int32_t i = 0;
    for (; i < n && from + i < lag; i++)
        vals[i] = wrap_add(wrap_add(base, bias), wrap_mul(vals[i], step_scale));
    const int64_t shift = int64_t(from) - lag;
    switch (column.anchor_kind)
    {
    case ANCHOR_MAX:
        for (; i < n; i++)
            vals[i] = wrap_add(wrap_add(std::max(a[shift + i], b[shift + i]), bias), wrap_mul(vals[i], step_scale));
        break;
    case ANCHOR_MIN:
        for (; i < n; i++)
            vals[i] = wrap_add(wrap_add(std::min(a[shift + i], b[shift + i]), bias), wrap_mul(vals[i], step_scale));
        break;
    default:
        for (; i < n; i++)
            vals[i] = wrap_add(wrap_add(a[shift + i], bias), wrap_mul(vals[i], step_scale));
        break;
    }
}

} // namespace

void planes_block_any(uint32_t width, const Column &column, int32_t col, const uint8_t *planes, int32_t rows,
                      int32_t from, int32_t to, int64_t base, int64_t *acc, const int64_t *const *values, int64_t *vals)
{
#define PLANES_CASE(W)                                                                                                 \
    case W:                                                                                                            \
        planes_block<W>(column, col, planes, rows, from, to, base, acc, values, vals);                                 \
        break;
    switch (width)
    {
        PLANES_CASE(1) PLANES_CASE(2) PLANES_CASE(3) PLANES_CASE(4) PLANES_CASE(5) PLANES_CASE(6) PLANES_CASE(7)
    default:
        PLANES_CASE(8)
    }
#undef PLANES_CASE
}

} // namespace ccf
