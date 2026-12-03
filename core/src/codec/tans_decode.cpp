// The decode loops are measured faster unrolled (about 5% on modelled columns, 6% on planes).
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("unroll-loops")
#endif

#include <type_traits>

#include "codec/kernels.hpp"

#include "codec/isa.hpp"

namespace ccf
{

namespace baseline
{
#include "codec/tans_decode.inc"
} // namespace baseline

#if CCF_HAVE_V3
namespace v3
{
CCF_V3_BEGIN
#include "codec/tans_decode.inc"
CCF_V3_END
} // namespace v3
#endif

int32_t run_tans(const Column &column, int32_t col, const TansInput &in)
{
#if CCF_HAVE_V3
    if (use_v3())
        return v3::run_tans(column, col, in);
#endif
    return baseline::run_tans(column, col, in);
}

} // namespace ccf
