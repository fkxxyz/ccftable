// The decode loops are measured faster unrolled (about 5% on modelled columns, 6% on planes).
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("unroll-loops")
#endif

#include "codec/kernels.hpp"

#include "codec/isa.hpp"

namespace ccf
{

namespace baseline
{
#include "codec/planes_decode.inc"
} // namespace baseline

#if CCF_HAVE_V3
namespace v3
{
CCF_V3_BEGIN
#include "codec/planes_decode.inc"
CCF_V3_END
} // namespace v3
#endif

#if CCF_HAVE_V4
namespace v4
{
CCF_V4_BEGIN
#include "codec/planes_decode.inc"
CCF_V4_END
} // namespace v4
#endif

void planes_block_any(uint32_t width, const Column &column, int32_t col, const uint8_t *planes, int32_t rows,
                      int32_t from, int32_t to, int64_t base, int64_t *acc, const int64_t *const *values, int64_t *vals)
{
#if CCF_HAVE_V4
    if (use_v4())
        return v4::planes_block_any(width, column, col, planes, rows, from, to, base, acc, values, vals);
#endif
#if CCF_HAVE_V3
    if (use_v3())
        return v3::planes_block_any(width, column, col, planes, rows, from, to, base, acc, values, vals);
#endif
    baseline::planes_block_any(width, column, col, planes, rows, from, to, base, acc, values, vals);
}

} // namespace ccf
