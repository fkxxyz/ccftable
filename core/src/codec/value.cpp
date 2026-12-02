// The value stage of a write: what each column's stored integers are, which decimal grid each chunk of an `int` column
// needs, and whether the integers fit the type the column declares (spec/declaration.md "value", format.md "Writing").
//
// The refusal names the column, the row and the value: a caller who has to find it with a debugger has been failed by
// the message.

#include <bit>
#include <cmath>

#include "codec/internal.hpp"

namespace ccf
{

namespace
{

// Ten to the twelve is the finest grid the format states and every power up to it is exact in a double, so the multiply
// here is the arithmetic the decoder undoes.
constexpr double DECIMAL[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12};

// The most a scaled value may be: int64 reaches 9.2e18, and a value at the limit would leave a step from its neighbour
// no room at all.
constexpr double MAX_SCALED = 4.0e18;

// The stored integer of `value` on grid `k`, or false when the decoder's own arithmetic (the integer converted to a
// double and divided by 10^k) does not give back `value` bit for bit. A negative zero is refused: the integer 0 stands
// for +0.0.
bool on_grid(double value, int32_t k, int64_t *stored)
{
    const double scaled = std::rint(value * DECIMAL[k]);
    if (!(std::fabs(scaled) <= MAX_SCALED))
        return false;
    const int64_t integer = int64_t(scaled);
    *stored = integer;
    return std::bit_cast<uint64_t>(double(integer) / DECIMAL[k]) == std::bit_cast<uint64_t>(value);
}

// The smallest grid every one of these doubles survives, or -1 when none up to the format's limit does.
int32_t block_grid(const double *values, int32_t count)
{
    int64_t unused;
    for (int32_t k = 0; k <= MAX_GRID; k++)
    {
        bool holds = true;
        for (int32_t i = 0; i < count && holds; i++)
            holds = on_grid(values[i], k, &unused);
        if (holds)
            return k;
    }
    return -1;
}

std::string number(double value)
{
    char text[32];
    std::snprintf(text, sizeof text, "%.17g", value);
    return text;
}

} // namespace

Values store_values(const Codec &codec, int64_t rows, int32_t chunk_rows, const RawColumn *raw)
{
    const Table &table = codec.table;
    const int32_t columns = int32_t(table.columns.size());
    if (rows < 0 || chunk_rows < 1 || chunk_rows > (1 << 24))
        refuse(Kind::Argument, "a table has 0 or more rows in chunks of 1 to 2^24");
    Values out;
    out.rows = rows;
    out.chunk_rows = chunk_rows;
    out.chunks = int32_t((rows + chunk_rows - 1) / chunk_rows);
    out.stored.assign(size_t(columns), std::vector<int64_t>(size_t(rows)));
    out.grids.assign(size_t(columns) * size_t(out.chunks), 0);
    const size_t chunks = size_t(out.chunks);
    auto first_of = [&](int32_t chunk) { return int64_t(chunk) * chunk_rows; };
    auto count_of = [&](int32_t chunk) { return int32_t(std::min<int64_t>(chunk_rows, rows - first_of(chunk))); };

    // What each per-chunk column needs of its own, before the columns it meets have a say.
    std::vector<int32_t> found(size_t(columns) * chunks, 0);
    for (int32_t c = 0; c < columns; c++)
    {
        const Column &column = table.columns[size_t(c)];
        const bool integers = raw[c].integers != nullptr, doubles = raw[c].doubles != nullptr;
        if (integers == doubles)
            refuse_column(Kind::Argument, column, "exactly one of integers and doubles must be given");
        if (doubles && column.bit_pattern == 0 && (column.instant_unit != 0 || column.ordinal != 0))
            refuse_column(Kind::Argument, column, "an instant or an ordinal arrives as integers");
        if (column.grid != PER_BLOCK)
            continue;
        if (!doubles)
            refuse_column(Kind::Argument, column, "a column whose grid is found per chunk arrives as doubles");
        for (int32_t chunk = 0; chunk < out.chunks; chunk++)
        {
            const int32_t k = block_grid(raw[c].doubles + first_of(chunk), count_of(chunk));
            if (k < 0)
                refuse_column(Kind::Data, column, "rows " + std::to_string(first_of(chunk)) + " to " +
                                                      std::to_string(first_of(chunk) + count_of(chunk)) +
                                                      " need a grid finer than 1e-" + std::to_string(MAX_GRID));
            found[size_t(c) * chunks + size_t(chunk)] = k;
        }
    }

    // The columns that meet: a column with every column it steps from, transitively. A column stores its difference from
    // the column it steps from, and a max or min anchor compares two columns, so columns on different grids would state
    // their steps in mixed units. One grid serves a group, the finest any member needs, chunk by chunk.
    std::vector<int32_t> parent(static_cast<size_t>(columns));
    for (int32_t c = 0; c < columns; c++)
        parent[size_t(c)] = c;
    auto root = [&](int32_t c) {
        while (parent[size_t(c)] != c)
            c = parent[size_t(c)] = parent[size_t(parent[size_t(c)])];
        return c;
    };
    for (int32_t c = 0; c < columns; c++)
        for (int32_t dependency : codec.dependencies[size_t(c)])
            parent[size_t(root(c))] = root(dependency);

    for (int32_t c = 0; c < columns; c++)
    {
        const Column &column = table.columns[size_t(c)];
        const Fit fit(column);
        for (int32_t chunk = 0; chunk < out.chunks; chunk++)
        {
            const int64_t first = first_of(chunk);
            const int32_t count = count_of(chunk);
            int32_t k = column.grid;
            if (column.grid == PER_BLOCK)
            {
                k = 0;
                for (int32_t d = 0; d < columns; d++)
                    if (table.columns[size_t(d)].grid == PER_BLOCK && root(d) == root(c))
                        k = std::max(k, found[size_t(d) * chunks + size_t(chunk)]);
            }
            out.grids[size_t(c) * chunks + size_t(chunk)] = uint8_t(column.bit_pattern ? 0 : k);
            int64_t *stored = out.stored[size_t(c)].data() + first;
            if (raw[c].integers != nullptr)
                std::memcpy(stored, raw[c].integers + first, size_t(count) * sizeof(int64_t));
            else if (column.bit_pattern != 0)
                // A pattern is not scaled: the double's eight bytes are the integer.
                std::memcpy(stored, raw[c].doubles + first, size_t(count) * sizeof(int64_t));
            else
                for (int32_t i = 0; i < count; i++)
                {
                    const double value = raw[c].doubles[first + i];
                    if (!on_grid(value, k, &stored[i]))
                        refuse_column(Kind::Data, column,
                                      "row " + std::to_string(first + i) + " holds " + number(value) +
                                          ", which is not on the grid 1e-" + std::to_string(k) +
                                          (std::isfinite(value) ? "" : " (a double that is not a number or is infinite needs bits)"));
                }
            if (fit.active)
                for (int32_t i = 0; i < count; i++)
                    if (fit.outside(stored[i]))
                        refuse_column(Kind::Data, column,
                                      "row " + std::to_string(first + i) + " stores " + std::to_string(stored[i]) +
                                          ", outside what " + std::to_string(1 << (column.width & 3)) +
                                          ((column.width & 4) ? " signed" : " unsigned") + " byte(s) hold");
        }
    }

    if (table.index_column != PER_BLOCK)
    {
        const std::vector<int64_t> &index = out.stored[table.index_column];
        for (int64_t r = 1; r < rows; r++)
            if (index[size_t(r)] < index[size_t(r - 1)])
                refuse_column(Kind::Data, table.columns[table.index_column],
                              "the index column decreases at row " + std::to_string(r));
    }
    return out;
}

} // namespace ccf
