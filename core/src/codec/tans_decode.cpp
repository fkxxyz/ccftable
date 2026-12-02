// The decode loops are measured faster unrolled (about 5% on modelled columns, 6% on planes).
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("unroll-loops")
#endif

#include <type_traits>

#include "codec/kernels.hpp"

namespace ccf
{

namespace
{

// Steps decoded between two looks at how much room the lanes have left.
constexpr int32_t ROOM_STEPS = 16;

enum Shape : int32_t
{
    SHAPE_NONE = 0, // the value is the stored integer
    SHAPE_SELF = 1, // a step from the column's own previous value
    SHAPE_OTHER = 2, // a step from another column's value (or the larger or smaller of two)
    SHAPE_BOOK = 3,
    SHAPE_BOOK_ONE = 4, // a book whose key holds one value: only the step
};

int32_t shape_of(const Column &column, int32_t col)
{
    if (column.book != NO_ANCHOR)
        return column.book_recent == 1 ? SHAPE_BOOK_ONE : SHAPE_BOOK;
    if (column.form != FORM_ANCHORED)
        return SHAPE_NONE;
    return column.anchor == col ? SHAPE_SELF : SHAPE_OTHER;
}


// One column of one chunk as LANES independent runs of a static model. A run's stream holds its initial state and then,
// for every step, the state bits and the symbol's extra bits, which one 64-bit read gives together.
template <int32_t TOKEN, bool CARRIED, int32_t SHAPE, bool EXTERNAL>
int32_t decode_tans(const TansInput &in)
{
    // A direct column has no predict word: those instances are never run, and are not compiled.
    if constexpr (TOKEN == TOKEN_DIRECT && SHAPE != SHAPE_NONE)
        return TANS_LANE;
    const Column &column = *in.column;
    const uint32_t R = column.state_bits;
    const uint32_t *const entry = in.model->cells.data();
    const int32_t steps = in.steps, lane = in.lane_size, group = column.group, rows = in.rows;
    // Everything a row needs about its column, read once: the row writes through a caller's pointer, which the compiler
    // cannot prove does not alias this column.
    const bool zigzag_on = column.zigzag != 0;
    const int64_t bias = column.anchor_bias;
    const int64_t signed_scale = column.subtract_sign_scale;
    const int32_t anchor_lag = column.anchor_lag;
    const uint64_t *const bases = column.size_class.base.data();
    const uint32_t rank_symbols = column.rank_symbols;
    const uint64_t *const ranks = column.rank_tokens.base.data();
    const int64_t *const dictionary = column.dictionary.data();
    const uint64_t dictionary_mask = column.dictionary_mask;
    const uint16_t *const lag1 = column.carried[0];
    const uint16_t *const lag2 = column.carried[1];
    const uint16_t *const external = in.external;
    const int64_t *const *const values = in.values;
    const uint8_t *const bits = in.bits;
    int64_t *const out = in.out;
    BookMap::View book = in.book;
    const int64_t *const book_key = in.book_key;
    [[maybe_unused]] const int32_t book_recent = column.book_recent;

    int32_t length[LANES], common = lane;
    uint32_t state[LANES];
    uint64_t at[LANES];
    int64_t limit[LANES];
    int64_t acc[LANES];
    uint32_t last[LANES] = {}, before[LANES] = {};
    for (int32_t l = 0; l < LANES; l++)
    {
        length[l] = std::max(0, std::min(lane, steps - l * lane));
        common = std::min(common, length[l]);
        acc[l] = in.lane_base[l];
        limit[l] = in.lane_limit[l];
        if (length[l] == 0)
            continue;
        at[l] = in.lane_offset[l] * 8;
        // A lane too short to hold its initial state, or shorter than the 8 bytes a read may reach, is refused before
        // any read.
        if (int64_t(at[l]) + int64_t(R) > limit[l])
            return TANS_LANE;
        state[l] = uint32_t(read64(bits + in.lane_offset[l]) & ((1u << R) - 1));
        at[l] += R;
    }
    uint32_t unused = 0;

    auto step = [&](int32_t l, int32_t j) __attribute__((always_inline))
    {
        int32_t context = 0;
        if constexpr (EXTERNAL)
            context = int32_t(external[j]);
        if constexpr (CARRIED)
            context += lag1[last[l]] + lag2[before[l]];
        const uint32_t cell = entry[(size_t(context) << R) | state[l]];
        const uint64_t window = read64(bits + (at[l] >> 3)) >> (at[l] & 7);
        const uint32_t nb = (cell >> 12) & 15;
        const uint32_t nt = (cell >> 16) & 63;
        const uint32_t symbol = cell >> 22;
        unused = nt > unused ? nt : unused;
        state[l] = (cell & 0xfff) + uint32_t(low_mask(window, nb));
        const uint64_t low = low_mask(window >> nb, nt - nb); // nt is at most 63
        at[l] += nt;
        if constexpr (CARRIED)
        {
            before[l] = last[l];
            last[l] = symbol;
        }
        if constexpr (TOKEN == TOKEN_DIRECT)
        {
            for (int32_t i = 0; i < group; i++)
            {
                const int64_t row = int64_t(j) * group + i;
                if (row < rows)
                    out[row] = (symbol >> i) & 1;
            }
            return;
        }
        else
        {
            // The token's shape is fixed for a frame, so the row's reconstruction is a table read and an or.
            uint64_t m;
            if constexpr (TOKEN == TOKEN_RANK)
            {
                if (symbol < rank_symbols)
                    m = uint64_t(dictionary[size_t((ranks[symbol] | low) & dictionary_mask)]);
                else
                    m = bases[symbol - rank_symbols] | low;
            }
            else
                m = bases[symbol] | low;
            int64_t value;
            if constexpr (SHAPE == SHAPE_BOOK_ONE)
            {
                // A key holds one value, so every coded integer is a step: rank 0 and a step of 0 are the same row.
                const size_t entry_index = book.at(book_key[j]);
                const int64_t newest = book.counts[entry_index] > 0 ? book.values[entry_index] : 0;
                value = wrap_add(wrap_add(newest, bias), zigzag_on ? unzigzag(m) : int64_t(m));
                book.values[entry_index] = value;
                book.counts[entry_index] = 1;
            }
            else if constexpr (SHAPE == SHAPE_BOOK)
            {
                const int64_t key = book_key[j];
                value = book_recent == 2   ? book.template row_of<2>(key, m, bias, zigzag_on)
                        : book_recent == 4 ? book.template row_of<4>(key, m, bias, zigzag_on)
                                           : book.template row_of<8>(key, m, bias, zigzag_on);
            }
            else
            {
                value = zigzag_on ? unzigzag(m) : int64_t(m);
                if constexpr (SHAPE == SHAPE_SELF)
                {
                    value = wrap_add(wrap_add(acc[l], bias), wrap_mul(value, signed_scale));
                    acc[l] = value;
                }
                else if constexpr (SHAPE == SHAPE_OTHER)
                {
                    const int64_t anchor_row = int64_t(j) - anchor_lag;
                    const int64_t base = anchor_row < 0 ? acc[l] : anchor_at(column, anchor_row, values);
                    value = wrap_add(wrap_add(base, bias), wrap_mul(value, signed_scale));
                }
            }
            out[j] = value;
        }
    };

    // While every lane has room for ROOM_STEPS worst-case steps (63 bits each), no step needs a look at the lane's end.
    int32_t k = 0;
    for (; k + ROOM_STEPS <= common; k += ROOM_STEPS)
    {
        const int64_t reach = int64_t(ROOM_STEPS - 1) * 63;
        if (int64_t(at[0]) + reach > limit[0] || int64_t(at[1]) + reach > limit[1] || int64_t(at[2]) + reach > limit[2])
            break;
#pragma GCC unroll 1
        for (int32_t i = 0; i < ROOM_STEPS; i++)
        {
#pragma GCC unroll 3
            for (int32_t l = 0; l < LANES; l++)
                step(l, l * lane + k + i);
        }
    }
    for (int32_t l = 0; l < LANES; l++)
        for (int32_t s = k; s < length[l]; s++)
        {
            if (int64_t(at[l]) > limit[l])
                return unused == 63 ? TANS_UNUSED : TANS_LANE;
            step(l, l * lane + s);
        }
    for (int32_t l = 0; l < LANES; l++)
        if (length[l] > 0 && (int64_t(at[l]) > limit[l] || state[l] != 0))
            return unused == 63 ? TANS_UNUSED : TANS_LANE;
    if (unused == 63)
        return TANS_UNUSED;
    return TANS_OK;
}

template <typename F>
void with_flag(bool value, F &&f)
{
    if (value)
        f(std::true_type{});
    else
        f(std::false_type{});
}

template <typename F>
void with_choice(int32_t value, F &&f)
{
    switch (value)
    {
    case 0:
        f(std::integral_constant<int32_t, 0>{});
        break;
    case 1:
        f(std::integral_constant<int32_t, 1>{});
        break;
    case 2:
        f(std::integral_constant<int32_t, 2>{});
        break;
    case 3:
        f(std::integral_constant<int32_t, 3>{});
        break;
    default:
        f(std::integral_constant<int32_t, 4>{});
        break;
    }
}

} // namespace

int32_t run_tans(const Column &column, int32_t col, const TansInput &in)
{
    int32_t status = TANS_LANE;
    const int32_t shape = shape_of(column, col);
    const int32_t token = column.token;
    with_choice(token, [&](auto token_tag) {
        with_flag(column.carries[0] || column.carries[1], [&](auto carried_tag) {
            with_choice(shape, [&](auto shape_tag) {
                with_flag(in.external != nullptr, [&](auto external_tag) {
                    constexpr int32_t t = decltype(token_tag)::value > 2 ? 2 : decltype(token_tag)::value;
                    status = decode_tans<t, decltype(carried_tag)::value, decltype(shape_tag)::value,
                                         decltype(external_tag)::value>(in);
                });
            });
        });
    });
    return status;
}

} // namespace ccf
