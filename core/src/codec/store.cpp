// Stored integers into the caller's slot, a run of rows at a time: a contiguous array of the slot's type is a loop the
// compiler vectorises and a value-at-a-time store is not.

#include "codec/internal.hpp"
#include "codec/store.hpp"

namespace ccf
{

namespace
{

template <typename T>
void store_as(uint8_t *out, int64_t stride, const int64_t *v, int32_t n)
{
    if (stride == int64_t(sizeof(T)))
    {
        for (int32_t i = 0; i < n; i++)
        {
            const T narrow = T(v[i]);
            std::memcpy(out + size_t(i) * sizeof(T), &narrow, sizeof(T));
        }
        return;
    }
    for (int32_t i = 0; i < n; i++, out += stride)
    {
        const T narrow = T(v[i]);
        std::memcpy(out, &narrow, sizeof(T));
    }
}

} // namespace

void store_rows(const Sink &sink, const Slot &slot, const Column &column, int32_t grid, int64_t row, const int64_t *v,
                int32_t n)
{
    uint8_t *out = sink.base + row * sink.stride + slot.offset;
    const int64_t stride = sink.stride;
    switch (slot.type)
    {
    case SLOT_I8:
        return store_as<int8_t>(out, stride, v, n);
    case SLOT_U8:
        return store_as<uint8_t>(out, stride, v, n);
    case SLOT_I16:
        return store_as<int16_t>(out, stride, v, n);
    case SLOT_U16:
        return store_as<uint16_t>(out, stride, v, n);
    case SLOT_I32:
        return store_as<int32_t>(out, stride, v, n);
    case SLOT_U32:
        return store_as<uint32_t>(out, stride, v, n);
    case SLOT_I64:
        if (slot.multiplier == 1)
            return store_as<int64_t>(out, stride, v, n);
        for (int32_t i = 0; i < n; i++, out += stride)
        {
            const int64_t scaled = wrap_mul(v[i], slot.multiplier);
            std::memcpy(out, &scaled, 8);
        }
        return;
    default:
        break;
    }
    // SLOT_F64
    if (column.bit_pattern != 0)
    {
        // The pattern is the double: the eight bytes go over unchanged.
        for (int32_t i = 0; i < n; i++, out += stride)
            std::memcpy(out, &v[i], 8);
    }
    else if (grid == 0)
    {
        for (int32_t i = 0; i < n; i++, out += stride)
        {
            const double d = double(v[i]);
            std::memcpy(out, &d, 8);
        }
    }
    else
    {
        const double divisor = double(power_of_ten(grid));
        for (int32_t i = 0; i < n; i++, out += stride)
        {
            const double d = double(v[i]) / divisor;
            std::memcpy(out, &d, 8);
        }
    }
}

} // namespace ccf
