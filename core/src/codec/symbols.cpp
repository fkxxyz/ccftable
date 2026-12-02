// The writer's symbol stage: a chunk's stored integers cut into steps, coded integers, contexts, symbols and extra bits
// exactly as a decoder will read them (spec/tans.md sections 2 to 4 and 7, writer side).

#include <unordered_map>

#include "codec/internal.hpp"

namespace ccf
{

namespace
{

// The anchor at table row `first + row - lag` or, before the chunk, at the row before it (row 0 for the first chunk).
int64_t anchor_value(const Column &column, const ChunkView &chunk, int64_t row)
{
    const int64_t at = row - column.anchor_lag;
    const int64_t global = at >= 0 ? chunk.first + at : (chunk.first > 0 ? chunk.first - 1 : 0);
    return anchor_at(column, global, chunk.columns);
}

// The coded integer of one chunk's steps, in order: the column's step zigzagged and, for a book, its rank or escape.
class StepCoder
{
  public:
    StepCoder(const Column &column, int32_t col, const ChunkView &chunk)
        : column_(column), chunk_(chunk), own_(chunk.columns[col] + chunk.first)
    {
        if (column.book != NO_ANCHOR)
        {
            keys_ = chunk.columns[column.book] + chunk.first;
            book_.plan(keys_, chunk.rows, column.book_recent);
            view_ = book_.view();
        }
    }

    uint64_t coded(int32_t j)
    {
        const int64_t row = int64_t(j) * column_.group;
        const int64_t raw = own_[row];
        if (column_.book != NO_ANCHOR)
            return book_code(keys_[row], raw);
        int64_t step = raw;
        if (column_.form == FORM_ANCHORED)
        {
            const int64_t anchor = wrap_add(anchor_value(column_, chunk_, row), column_.anchor_bias);
            const int64_t difference = column_.anchor_subtract ? wrap_sub(anchor, raw) : wrap_sub(raw, anchor);
            if (difference % column_.step_scale != 0)
                refuse_column(Kind::Data, column_,
                              "row " + std::to_string(chunk_.first + row) + " steps " + std::to_string(difference) +
                                  " from its anchor, which the scale " + std::to_string(column_.step_scale) +
                                  " does not divide");
            step = difference / column_.step_scale;
        }
        return column_.zigzag ? zigzag(step) : uint64_t(step);
    }

  private:
    // The rank of `raw` among the values its key holds, or a step from the newest, and the map after the row.
    uint64_t book_code(int64_t key, int64_t raw)
    {
        const int32_t recent = column_.book_recent;
        const size_t entry = view_.at(key);
        int64_t *v = view_.values + entry * size_t(recent);
        const int32_t filled = view_.counts[entry];
        const int64_t newest = filled > 0 ? v[0] : 0;
        const int64_t target = wrap_sub(raw, column_.anchor_bias);
        int32_t rank = -1;
        for (int32_t r = filled - 1; r >= 0; r--)
            rank = v[r] == target ? r : rank;
        const int64_t step = wrap_sub(raw, wrap_add(newest, column_.anchor_bias));
        const uint64_t magnitude = column_.zigzag ? zigzag(step) : uint64_t(step);
        int32_t at_rank = rank >= 0 ? rank : filled < recent ? filled : recent - 1;
        for (int32_t r = filled - 1; r >= 0; r--)
            at_rank = v[r] == raw ? r : at_rank;
        for (int32_t r = recent - 1; r > 0; r--)
            v[r] = r <= at_rank ? v[r - 1] : v[r];
        v[0] = raw;
        view_.counts[entry] = uint8_t(filled > at_rank + 1 ? filled : at_rank + 1);
        return rank >= 0 ? uint64_t(rank) : magnitude + uint64_t(recent - 1);
    }

    const Column &column_;
    const ChunkView &chunk_;
    const int64_t *own_;
    const int64_t *keys_ = nullptr;
    BookMap book_;
    BookMap::View view_{};
};

} // namespace

int64_t anchor_base(const Column &column, const ChunkView &chunk, int64_t row)
{
    return anchor_value(column, chunk, row);
}

void coded_of(const Column &column, int32_t col, const ChunkView &chunk, std::vector<uint64_t> &out)
{
    const int32_t steps = (chunk.rows + column.group - 1) / column.group;
    out.resize(size_t(steps));
    StepCoder coder(column, col, chunk);
    for (int32_t j = 0; j < steps; j++)
        out[size_t(j)] = coder.coded(j);
}

void symbols_of(const Column &column, int32_t col, uint32_t dictionary_size, const ChunkView &chunk, Symbols &out)
{
    const int32_t steps = (chunk.rows + column.group - 1) / column.group;
    const int32_t group = column.group;
    out.context.resize(size_t(steps));
    out.symbol.resize(size_t(steps));
    out.extra_value.resize(size_t(steps));
    out.extra_bits.resize(size_t(steps));
    const bool direct = column.token == TOKEN_DIRECT;
    // The lanes of the frame: a book is one run, every other column three.
    const int32_t lane = column.book != NO_ANCHOR ? steps : (steps + LANES - 1) / LANES;
    // The carried features read the symbols a lane has already stated, so the encoder keeps those and nothing else.
    uint32_t history[LANES][MAX_LAG] = {};
    const bool carried = column.carries[0] || column.carries[1];
    const int64_t *own = chunk.columns[col] + chunk.first;
    std::unordered_map<uint64_t, uint32_t> rank_of;
    if (column.token == TOKEN_RANK)
        for (uint32_t r = dictionary_size; r-- > 0;)
            rank_of[uint64_t(column.dictionary[r])] = r;
    StepCoder coder(column, col, chunk);
    for (int32_t j = 0; j < steps; j++)
    {
        const int32_t l = lane > 0 ? std::min(LANES - 1, j / lane) : 0;
        int32_t context = 0;
        for (size_t f = 0; f < column.features.size(); f++)
        {
            const Feature &feature = column.features[f];
            if (feature.source == col)
            {
                // Lag 1 is the symbol this lane decoded last, which sits at index 0.
                context += carried_digit(column, feature, history[l][feature.lag - 1]) * int32_t(column.shift_of[f]);
                continue;
            }
            const int64_t *source = chunk.columns[feature.source] + chunk.first;
            const int64_t row = int64_t(j) * group + feature.offset - feature.lag;
            const int64_t value = row >= 0 && row < chunk.rows ? source[row] : 0;
            const int64_t neighbour = row - 1 >= 0 && row - 1 < chunk.rows ? source[row - 1] : 0;
            context += feature_digit(feature, value, neighbour) * int32_t(column.shift_of[f]);
        }
        out.context[size_t(j)] = uint16_t(context);
        uint32_t symbol;
        out.extra_value[size_t(j)] = 0;
        out.extra_bits[size_t(j)] = 0;
        if (direct)
        {
            symbol = 0;
            for (int32_t i = 0; i < group; i++)
            {
                const int64_t row = int64_t(j) * group + i;
                if (row >= chunk.rows)
                    break;
                if (own[row] != 0 && own[row] != 1)
                    refuse_column(Kind::Data, column, "row " + std::to_string(chunk.first + row) + " holds " +
                                                          std::to_string(own[row]) + ", and a direct column holds 0 or 1");
                symbol |= uint32_t(own[row]) << i;
            }
        }
        else
        {
            const uint64_t m = coder.coded(j);
            int32_t extra_bits = 0;
            uint64_t low = 0;
            if (column.token == TOKEN_RANK)
            {
                // A rank dictionary holds coded integers, so a column that zigzags looks up their zigzags.
                const auto found = rank_of.find(m);
                symbol = found != rank_of.end()
                             ? uint32_t(column.rank_tokens.split(found->second, &extra_bits, &low))
                             : column.rank_symbols + uint32_t(column.size_class.split(m, &extra_bits, &low));
            }
            else
                symbol = uint32_t(column.size_class.split(m, &extra_bits, &low));
            out.extra_value[size_t(j)] = low;
            out.extra_bits[size_t(j)] = uint8_t(extra_bits);
        }
        out.symbol[size_t(j)] = uint16_t(symbol);
        if (carried)
        {
            history[l][1] = history[l][0];
            history[l][0] = symbol;
        }
    }
}

} // namespace ccf
