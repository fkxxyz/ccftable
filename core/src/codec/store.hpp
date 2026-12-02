// Writing decoded stored integers into a caller's slot.

#pragma once

#include "codec/codec.hpp"

namespace ccf
{

// `n` stored integers of `column`, whose frame states `grid`, into consecutive rows of `slot` from destination row `row`.
void store_rows(const Sink &sink, const Slot &slot, const Column &column, int32_t grid, int64_t row, const int64_t *v,
                int32_t n);

} // namespace ccf
