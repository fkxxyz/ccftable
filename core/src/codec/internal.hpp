// What more than one file of the codec needs. The row-level work (a feature digit, an anchor, a token) is inline on
// purpose: a decode loop must not pay a call a row.

#pragma once

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "codec/codec.hpp"

namespace ccf
{

#if defined(__GNUC__) || defined(__clang__)
#define CCF_RESTRICT __restrict
#else
#define CCF_RESTRICT
#endif

constexpr int32_t TANS_HEAD = 40;   // grid, width, form, reserved, three lane lengths, three lane bases
constexpr int32_t PLANE_HEAD = 12;  // grid, width, form, reserved, base
constexpr int32_t STEP_FRAME = 20;
constexpr int32_t FRAME_LEVEL = 1;
constexpr int32_t MAX_NT = 57;      // a step reads its state bits and extra bits in one 64-bit window: 57 are valid
constexpr uint32_t UNUSED_CELL = 63u << 16;
constexpr int64_t MAX_MODEL_CELLS = int64_t(1) << 28;

inline uint64_t read64(const uint8_t *p)
{
    uint64_t value;
    std::memcpy(&value, p, 8);
    return value;
}

// The low `bits` bits of `value`, for `bits` below 64.
inline uint64_t low_mask(uint64_t value, uint32_t bits)
{
    return value & ((uint64_t(1) << bits) - 1);
}

inline int64_t power_of_ten(int32_t exponent)
{
    int64_t value = 1;
    for (int32_t i = 0; i < exponent; i++)
        value *= 10;
    return value;
}

// Uninitialised bytes that grow and never shrink: a decode overwrites every byte it reads.
template <typename T>
class Buffer
{
  public:
    T *ensure(size_t count)
    {
        if (count > capacity_)
        {
            data_.reset(new T[count]);
            capacity_ = count;
        }
        return data_.get();
    }
    T *data() const { return data_.get(); }

  private:
    std::unique_ptr<T[]> data_;
    size_t capacity_ = 0;
};

[[noreturn]] void refuse_column(Kind kind, const Column &column, const std::string &what);

// --- tokens and features ---------------------------------------------------------------------------------------

// A `same` reading has two values, so it counts as radix 2 in the product of contexts.
inline int32_t effective_radix(const Feature &feature)
{
    return feature.transform == TRANSFORM_SAME ? 2 : feature.radix;
}

// The integer a symbol stands for: what a carried feature reads before its digit is taken (tans.md section 4). It is a
// function of the symbol alone.
inline uint64_t symbol_integer(const Column &column, uint32_t symbol)
{
    if (column.token == TOKEN_DIRECT)
        return (symbol >> (column.group - 1)) & 1u;
    if (column.token == TOKEN_RANK)
        return symbol < column.rank_symbols ? column.rank_tokens.base[symbol]
                                            : column.size_class.base[symbol - column.rank_symbols];
    return column.size_class.base[symbol];
}

inline int32_t carried_digit(const Column &column, const Feature &feature, uint32_t symbol)
{
    const uint64_t integer = symbol_integer(column, symbol);
    const uint64_t bucket =
        feature.transform == TRANSFORM_CLASS ? uint64_t(bit_length(integer) / feature.divisor) : integer;
    return int32_t(bucket < feature.radix ? bucket : uint64_t(feature.radix) - 1);
}

// The digit of an external reading of stored integer `value`, whose neighbour one row before is `neighbour`.
inline int32_t feature_digit(const Feature &feature, int64_t value, int64_t neighbour)
{
    switch (feature.transform)
    {
    case TRANSFORM_SAME:
        return value == neighbour ? 1 : 0;
    case TRANSFORM_CLASS: {
        // The magnitude as an unsigned number: the smallest int64 has magnitude 2^63.
        const uint64_t magnitude = value < 0 ? 0 - uint64_t(value) : uint64_t(value);
        const int32_t bucket = bit_length(magnitude) / feature.divisor;
        return bucket < feature.radix ? bucket : feature.radix - 1;
    }
    default:
        if (value < 0)
            return 0;
        return value < feature.radix ? int32_t(value) : feature.radix - 1;
    }
}

// What an external feature reads from an earlier column, one byte a row. A chunk computes each distinct
// (column, reading, radix, divisor) once: several features read one plane. A plane also holds the rows a step reads
// outside its chunk (virtual rows of stored integer 0), so a step reads its plane and nothing else.
struct Planes
{
    static constexpr int32_t BEFORE = MAX_LAG;
    static constexpr int32_t AFTER = MAX_GROUP + MAX_LAG;

    struct Entry
    {
        int32_t source = 0, transform = 0, divisor = 1, radix = 2;
        std::vector<uint8_t> bytes;
        const uint8_t *rows() const { return bytes.data() + BEFORE; }
    };
    std::vector<Entry> entries;
    int32_t used = 0; // entries[0, used) belong to the chunk in progress

    void reset() { used = 0; }

    // The plane of `feature` over `source` (the stored integers of `rows` rows of the feature's column).
    const uint8_t *of(const Feature &feature, const int64_t *source, int32_t rows);
};

// The context of every step of an externally featured column: the sum of its features' digits times their shifts.
void external_contexts(const Column &column, int32_t col, const int64_t *const *values, int32_t rows, uint16_t *out, Planes &planes);

// The stored integer's anchor at `row`.
inline int64_t anchor_at(const Column &column, int64_t row, const int64_t *const *values)
{
    const int64_t a = values[column.anchor][row];
    if (column.anchor_kind == ANCHOR_VALUE)
        return a;
    const int64_t b = values[column.anchor_other][row];
    return column.anchor_kind == ANCHOR_MAX ? std::max(a, b) : std::min(a, b);
}

// The integer range a column's declared `bytes` and `signed` allow, as a wrapping test.
struct Fit
{
    int64_t low = 0;
    uint64_t span = ~uint64_t(0);
    bool active = false;

    Fit() = default;
    explicit Fit(const Column &column)
    {
        const int32_t bytes = 1 << (column.width & 3);
        const bool is_signed = (column.width & 4) != 0;
        if (bytes == 8)
            return;
        const int32_t bits = 8 * bytes;
        low = is_signed ? -(int64_t(1) << (bits - 1)) : 0;
        span = (uint64_t(1) << bits) - 1;
        active = true;
    }
    bool outside(int64_t value) const { return uint64_t(value) - uint64_t(low) > span; }
};

// --- the values a book column last held at each key ------------------------------------------------------------

// A key holds up to `recent` values, newest first (tans.md section 7). The map is empty at the start of every chunk.
// Two layouts chosen from the key column alone, so the values a reader computes are the same either way: an array
// indexed by the key's offset from the smallest key when the keys sit in a narrow band, else a hash table of entry
// numbers. The memory is bounded by the span or by the rows.
struct BookMap
{
    static constexpr int64_t DENSE_SLACK = 8;

    // The row operations on a copy of what they read, so a loop that writes through its caller's pointers keeps the
    // map's fields in registers.
    struct View
    {
        int64_t *values;
        uint8_t *counts;
        int64_t *keys;
        uint32_t *index;
        int64_t base;
        size_t mask;
        uint32_t used;
        int32_t recent;
        bool dense;

        size_t at(int64_t key)
        {
            if (dense)
                return size_t(uint64_t(key) - uint64_t(base));
            uint64_t h = uint64_t(key) * 0x9E3779B97F4A7C15ULL;
            h ^= h >> 29;
            for (size_t i = size_t(h) & mask;; i = (i + 1) & mask)
            {
                if (index[i] == 0)
                {
                    const uint32_t entry = used++;
                    index[i] = entry + 1;
                    keys[entry] = key;
                    counts[entry] = 0;
                    return entry;
                }
                if (keys[index[i] - 1] == key)
                    return index[i] - 1;
            }
        }

        // One row of a key that holds N values, N known when the loop is compiled: the value the coded integer names
        // and the key's values with that value in front. Nothing branches on the data, so a rank that is hard to
        // predict costs the same as one that is not.
        template <int32_t N>
        int64_t row_of(int64_t key, uint64_t code, int64_t bias, bool zigzag_escape)
        {
            const size_t entry = at(key);
            int64_t *v = values + entry * N;
            const int32_t filled = counts[entry];
            const int64_t newest = filled > 0 ? v[0] : 0;
            const bool hit = code < uint64_t(N) && int32_t(code) < filled;
            const uint64_t escape = code - uint64_t(N) + 1;
            const int64_t named = v[hit ? int32_t(code) : 0];
            const int64_t stepped = wrap_add(newest, zigzag_escape ? unzigzag(escape) : int64_t(escape));
            const int64_t value = wrap_add(hit ? named : stepped, bias);
            // Where the value goes: where it already is, else the place of the value it continues, else the first free
            // place, or the last when full.
            int32_t at_rank = hit ? int32_t(code) : filled < N ? filled : N - 1;
            for (int32_t r = N - 1; r >= 0; r--)
                at_rank = (r < filled && v[r] == value) ? r : at_rank;
            for (int32_t r = N - 1; r > 0; r--)
                v[r] = r <= at_rank ? v[r - 1] : v[r];
            v[0] = value;
            counts[entry] = uint8_t(filled > at_rank + 1 ? filled : at_rank + 1);
            return value;
        }
    };

    Buffer<int64_t> values;
    Buffer<uint8_t> counts;
    Buffer<int64_t> keys;
    Buffer<uint32_t> index;
    std::vector<uint32_t> index_storage;
    int64_t base = 0;
    size_t mask = 0;
    int32_t recent = 1;
    bool dense = false;

    // Chooses the layout for a chunk whose key column holds `count` rows.
    void plan(const int64_t *keys_of_rows, int32_t count, int32_t recent_of_column)
    {
        recent = recent_of_column;
        dense = false;
        mask = 0;
        base = 0;
        if (count <= 0)
            return;
        int64_t low = keys_of_rows[0], high = low;
        for (int32_t i = 1; i < count; i++)
        {
            low = std::min(low, keys_of_rows[i]);
            high = std::max(high, keys_of_rows[i]);
        }
        const uint64_t span = uint64_t(high) - uint64_t(low);
        if (span <= uint64_t(count) * DENSE_SLACK / uint64_t(recent) + 1024)
        {
            dense = true;
            base = low;
            const size_t size = size_t(span) + 1;
            values.ensure(size * size_t(recent));
            std::memset(counts.ensure(size), 0, size);
            return;
        }
        size_t size = 1024;
        while (size < size_t(count) * 2)
            size <<= 1;
        mask = size - 1;
        index_storage.assign(size, 0);
        values.ensure(size_t(count) * size_t(recent));
        keys.ensure(size_t(count));
        counts.ensure(size_t(count));
    }

    View view()
    {
        return View{values.data(), counts.data(), keys.data(), index_storage.data(), base, mask, 0, recent, dense};
    }
};

// --- zstd frames -----------------------------------------------------------------------------------------------

// The decompressed body of a frame, in `out` with 8 zero bytes after it (a stream is read eight bytes at a time).
// Refuses a skippable frame, a dictionary, a window above 2^23, a missing content size or checksum, a declared content
// size above `max_content` (before decompressing), bytes after the frame, and a checksum or size mismatch.
// Returns the body length.
struct Decompressor;
size_t open_frame(Decompressor &state, const FrameRef &frame, size_t max_content, Buffer<uint8_t> &out,
                  const std::string &what);

struct DecompressorDeleter
{
    void operator()(Decompressor *) const;
};
std::unique_ptr<Decompressor, DecompressorDeleter> make_decompressor();

// A zstd frame of `plain`: content size declared, checksum set.
std::vector<uint8_t> compress_frame(const uint8_t *plain, size_t length);

// --- the writer's symbol stage ---------------------------------------------------------------------------------

// One chunk's steps of one column cut into contexts, symbols and extra bits; shared by the counter and the encoder so
// the frequencies a model states and the symbols an encode emits cannot disagree.
struct Symbols
{
    std::vector<uint16_t> context;
    std::vector<uint16_t> symbol;
    std::vector<uint64_t> extra_value;
    std::vector<uint8_t> extra_bits;
};

// The whole table's stored integers, one pointer a column, and the chunk in question.
struct ChunkView
{
    const int64_t *const *columns; // each points at row 0 of the whole table
    int64_t first;                 // first row of the chunk
    int32_t rows;
};

void symbols_of(const Column &column, int32_t col, uint32_t dictionary_size, const ChunkView &chunk, Symbols &out);
// The coded integer of every step of a chunk (the value a rank dictionary counts).
void coded_of(const Column &column, int32_t col, const ChunkView &chunk, std::vector<uint64_t> &out);

// The base of the first row of a lane starting at chunk row `row`: the anchor of row `row - lag`, or of the row before
// the chunk (row 0 of the table for the first chunk) when that is negative.
int64_t anchor_base(const Column &column, const ChunkView &chunk, int64_t row);

// The alphabet, rank symbols and carried tables of a column, once its dictionary size is known.
void derive_alphabet(Column &column, int32_t index);

// Builds the cells of one context from its `present` symbols (ascending) and their frequencies. Returns false when a
// symbol needs more than MAX_NT bits in a step (rule M4). `cells` points at `2^bits` entries; a writer also passes the
// context's `positions` and the running totals `cum` of its frequencies, indexed by symbol.
bool build_cells(const uint32_t *symbols, const uint32_t *freqs, uint32_t present, uint32_t bits,
                 const std::vector<uint8_t> &extra, uint32_t *cells, uint16_t *positions, const uint32_t *cum);

// How many extra bits each symbol of a modelled column carries (empty for `direct`).
std::vector<uint8_t> extra_of(const Column &column);

} // namespace ccf
