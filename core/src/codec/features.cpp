// The features that read an earlier column, folded into one integer a step.
//
// A feature is a value's context digit and the contexts of one step are their sum. Reading them from the column's int64
// values costs a pass a feature, so each distinct (column, reading, radix, divisor) is computed once a chunk into a byte
// plane and a step adds the planes it needs.

#include "codec/internal.hpp"

namespace ccf
{

namespace
{

// The digit of `bit_length / divisor` capped at `radix - 1`: a feature's whole digit space, computed once instead of a
// division a row.
struct ClassTable
{
    uint8_t digit[65];
    ClassTable(int32_t radix, int32_t divisor)
    {
        for (int32_t n = 0; n < 65; n++)
        {
            const int32_t bucket = n / divisor;
            digit[n] = uint8_t(bucket < radix ? bucket : radix - 1);
        }
    }
    int32_t of(int64_t value) const
    {
        const uint64_t magnitude = value < 0 ? 0 - uint64_t(value) : uint64_t(value);
        return digit[bit_length(magnitude)];
    }
};

} // namespace

const uint8_t *Planes::of(const Feature &feature, const int64_t *source, int32_t rows)
{
    for (int32_t i = 0; i < used; i++)
    {
        const Entry &held = entries[size_t(i)];
        if (held.source == feature.source && held.transform == feature.transform && held.radix == feature.radix &&
            held.divisor == feature.divisor)
            return held.rows();
    }
    if (size_t(used) == entries.size())
        entries.emplace_back();
    Entry &entry = entries[size_t(used++)];
    entry.source = feature.source;
    entry.transform = feature.transform;
    entry.radix = feature.radix;
    entry.divisor = feature.divisor;
    entry.bytes.resize(size_t(BEFORE) + size_t(rows) + size_t(AFTER));
    uint8_t *CCF_RESTRICT out = entry.bytes.data() + BEFORE;
    const int64_t *CCF_RESTRICT src = source;
    // The rows outside the chunk are virtual rows of stored integer 0: a zero beside a zero is the same, and a zero's
    // digit is zero for every other reading.
    const uint8_t outside = feature.transform == TRANSFORM_SAME ? 1 : 0;
    std::memset(entry.bytes.data(), outside, BEFORE);
    std::memset(out + rows, outside, AFTER);
    if (feature.transform == TRANSFORM_SAME)
    {
        if (rows > 0)
        {
            out[0] = src[0] == 0;
            for (int32_t r = 1; r < rows; r++)
                out[r] = src[r] == src[r - 1];
            out[rows] = src[rows - 1] == 0;
        }
    }
    else if (feature.transform == TRANSFORM_CLASS)
    {
        const ClassTable classes(feature.radix, feature.divisor);
        for (int32_t r = 0; r < rows; r++)
            out[r] = uint8_t(classes.of(src[r]));
    }
    else
    {
        const int64_t top = feature.radix - 1;
        for (int32_t r = 0; r < rows; r++)
            out[r] = uint8_t(src[r] < 0 ? 0 : (src[r] < top ? src[r] : top));
    }
    return out;
}

void external_contexts(const Column &column, int32_t col, const int64_t *const *values, int32_t rows, uint16_t *out, Planes &planes)
{
    const int32_t group = column.group;
    const int32_t total = (rows + group - 1) / group;
    // Each feature adds its own digit, so the buffer starts empty.
    std::fill(out, out + total, uint16_t(0));
    for (size_t f = 0; f < column.features.size(); f++)
    {
        const Feature &feature = column.features[f];
        if (feature.source == col)
            continue; // a carried feature, which a step reads from its lane's history
        const uint8_t *plane = planes.of(feature, values[feature.source], rows);
        const uint16_t shift = uint16_t(column.shift_of[f]);
        // A step reads row `g * group + offset - lag`, inside the plane even where it is outside the chunk.
        const uint8_t *CCF_RESTRICT p = plane + (feature.offset - feature.lag);
        uint16_t *CCF_RESTRICT sum = out;
        if (group == 1)
            for (int32_t g = 0; g < total; g++)
                sum[g] = uint16_t(sum[g] + p[g] * shift);
        else
            for (int32_t g = 0; g < total; g++)
                sum[g] = uint16_t(sum[g] + p[g * group] * shift);
    }
}

} // namespace ccf
