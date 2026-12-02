// `prepare`: what the codec checks of a declared table and what it derives from it, once, before any row runs.

#include "codec/internal.hpp"

namespace ccf
{

void refuse_column(Kind kind, const Column &column, const std::string &what)
{
    refuse(kind, "column '" + column.name + "': " + what);
}

namespace
{

[[noreturn]] void bad(const Column &column, const std::string &what)
{
    refuse_column(Kind::Schema, column, what);
}

bool is_book(const Column &column)
{
    return column.book != NO_ANCHOR;
}

// The columns a column needs decoded before it, and the checks of the declared fields the loops index with.
void check_column(const Table &table, int32_t c, std::vector<int32_t> &dependencies)
{
    const Column &column = table.columns[size_t(c)];
    auto earlier = [&](int32_t index, bool allow_self) {
        return index >= 0 && (index < c || (allow_self && index == c));
    };
    if (column.coder > CODER_TANS || column.token > TOKEN_DIRECT || column.form > FORM_ANCHORED)
        bad(column, "a coder, token or form the codec does not know");
    if (column.group < 1 || column.group > MAX_GROUP)
        bad(column, "group " + std::to_string(column.group) + " is outside 1.." + std::to_string(MAX_GROUP));
    if (column.token != TOKEN_DIRECT && column.group != 1)
        bad(column, "only a direct symbol packs rows");
    if (column.grid != PER_BLOCK && column.grid > MAX_GRID)
        bad(column, "grid " + std::to_string(column.grid) + " is outside 0.." + std::to_string(MAX_GRID));
    if (column.grid == PER_BLOCK && column.coder != CODER_PLANES)
        bad(column, "a per-chunk grid needs planes");
    if (column.width > 7 || column.width == 3)
        bad(column, "an unknown stored integer type");
    if (column.bit_pattern != 0 && (column.bit_pattern != 64 || column.coder != CODER_PLANES || column.step_scale != 1))
        bad(column, "bits need planes and a scale of 1");

    if (is_book(column))
    {
        if (column.book >= c)
            bad(column, "book key column " + std::to_string(column.book) + " is not an earlier column");
        if (column.coder != CODER_TANS || column.token == TOKEN_DIRECT)
            bad(column, "book needs tans.size-class or tans.rank");
        const int32_t r = column.book_recent;
        if (r != 1 && r != 2 && r != 4 && r != 8)
            bad(column, "book recent is " + std::to_string(r) + ", not 1, 2, 4 or 8");
        dependencies.push_back(column.book);
    }
    else if (column.form == FORM_ANCHORED)
    {
        if (column.anchor_lag > 1)
            bad(column, "anchor lag is " + std::to_string(column.anchor_lag) + ", not 0 or 1");
        const bool own = column.anchor == c;
        if (!earlier(column.anchor, own && column.anchor_kind == ANCHOR_VALUE && column.anchor_lag == 1))
            bad(column, "anchor of column " + std::to_string(column.anchor) +
                            " is not an earlier column (a column anchors on itself only by value at lag 1)");
        if (column.anchor_kind > ANCHOR_MIN)
            bad(column, "an unknown anchor kind");
        if (column.anchor_kind != ANCHOR_VALUE && !earlier(column.anchor_other, false))
            bad(column, "anchor other is not an earlier column");
        if (column.step_scale < 1)
            bad(column, "anchor scale is below 1");
        if (column.anchor_lag == 0 && (column.anchor_bias != 0 || column.step_scale != 1))
            bad(column, "anchor lag 0 allows no bias and no scale");
        if (!own)
            dependencies.push_back(column.anchor);
        if (column.anchor_kind != ANCHOR_VALUE)
            dependencies.push_back(column.anchor_other);
    }
    if (column.coder == CODER_PLANES)
    {
        if (!column.features.empty())
            bad(column, "planes has no features");
        return;
    }
    if (column.state_bits < 1 || column.state_bits > MAX_STATE_BITS)
        bad(column, "state_bits " + std::to_string(column.state_bits) + " is outside 1.." + std::to_string(MAX_STATE_BITS));
    if (column.token != TOKEN_DIRECT && column.mantissa > 3)
        bad(column, "mantissa " + std::to_string(column.mantissa) + " gives an alphabet over 1024 symbols");
    if (column.token == TOKEN_DIRECT && (column.form != FORM_ABSOLUTE || column.zigzag || is_book(column)))
        bad(column, "tans.direct has no predict word and no zigzag");
    if (column.features.size() > size_t(MAX_FEATURES))
        bad(column, "more than " + std::to_string(MAX_FEATURES) + " features");
    uint64_t contexts = 1;
    for (const Feature &feature : column.features)
    {
        if (feature.transform > TRANSFORM_CLASS)
            bad(column, "an unknown feature reading");
        if (feature.radix < 2 || feature.radix > 4096)
            bad(column, "feature radix " + std::to_string(feature.radix) + " is outside 2..4096");
        if (feature.transform == TRANSFORM_CLASS && (feature.divisor < 1 || feature.divisor > 64))
            bad(column, "feature divisor is outside 1..64");
        if (feature.offset > MAX_GROUP || feature.lag < -MAX_LAG || feature.lag > MAX_LAG)
            bad(column, "feature offset or lag is out of range");
        if (feature.source > c)
            bad(column, "a feature reads a column decoded later");
        if (feature.source == c)
        {
            if (feature.lag < 1 || feature.transform == TRANSFORM_SAME)
                bad(column, "a feature on the column itself has lag 1 or 2 and is not 'same'");
        }
        else
        {
            if (feature.transform == TRANSFORM_VALUE && feature.radix > 256)
                bad(column, "a value feature on another column has radix at most 256");
            dependencies.push_back(feature.source);
        }
        contexts *= uint64_t(effective_radix(feature));
        if (contexts > uint64_t(MAX_CONTEXTS))
            bad(column, "more than " + std::to_string(MAX_CONTEXTS) + " contexts");
    }
}

} // namespace

std::vector<uint8_t> extra_of(const Column &column)
{
    if (column.token == TOKEN_DIRECT)
        return {};
    if (column.token != TOKEN_RANK)
        return column.size_class.extra;
    // A rank column composes two token sets: the ranks first, then the size classes of what the dictionary lacks.
    std::vector<uint8_t> extra(size_t(column.rank_symbols) + column.size_class.alpha, 0);
    for (uint32_t s = 0; s < column.rank_symbols; s++)
        extra[s] = column.rank_tokens.extra[s];
    for (uint32_t s = 0; s < column.size_class.alpha; s++)
        extra[size_t(column.rank_symbols) + s] = column.size_class.extra[s];
    return extra;
}

void derive_alphabet(Column &column, int32_t index)
{
    if (column.coder != CODER_TANS)
        return;
    if (column.token == TOKEN_DIRECT)
    {
        column.alpha = 1u << column.group;
    }
    else
    {
        column.size_class.init(column.mantissa);
        if (column.token == TOKEN_RANK)
        {
            const uint64_t entries = column.dictionary.size();
            column.rank_tokens.init(column.mantissa);
            int32_t extra_bits = 0;
            uint64_t low = 0;
            column.rank_symbols = uint32_t(column.rank_tokens.split(entries - 1, &extra_bits, &low)) + 1u;
            column.alpha = column.rank_symbols + column.size_class.alpha;
            // The dictionary is padded with zeros to a power of two: a rank symbol's range is aligned to one.
            column.dictionary_mask = 1;
            while (column.dictionary_mask < entries)
                column.dictionary_mask <<= 1;
            column.dictionary.resize(size_t(column.dictionary_mask), 0);
            column.dictionary_mask--;
        }
        else
            column.alpha = column.size_class.alpha;
    }
    if (column.alpha > uint32_t(MAX_ALPHABET))
        refuse_column(Kind::Schema, column, "an alphabet of " + std::to_string(column.alpha) + " symbols, over " +
                                                std::to_string(MAX_ALPHABET));
    // The context a carried feature adds, one table a lag: a step reads both tables, so a lag no feature reads holds zeros.
    for (int32_t lag = 0; lag < MAX_LAG; lag++)
    {
        column.carries[lag] = false;
        std::fill(column.carried[lag], column.carried[lag] + MAX_ALPHABET, uint16_t(0));
    }
    for (size_t f = 0; f < column.features.size(); f++)
    {
        const Feature &feature = column.features[f];
        if (feature.source != index)
            continue;
        const int32_t lag = feature.lag - 1;
        column.carries[lag] = true;
        for (uint32_t symbol = 0; symbol < column.alpha; symbol++)
            column.carried[lag][symbol] = uint16_t(column.carried[lag][symbol] +
                                                   uint32_t(carried_digit(column, feature, symbol)) * column.shift_of[f]);
    }
}

Codec prepare(Table table)
{
    const size_t count = table.columns.size();
    if (count == 0 || count > size_t(MAX_COLUMNS))
        refuse(Kind::Schema, "a table has 1.." + std::to_string(MAX_COLUMNS) + " columns, not " + std::to_string(count));
    if (table.index_column != PER_BLOCK && table.index_column >= count)
        refuse(Kind::Schema, "the index column is column " + std::to_string(table.index_column) + " of " +
                                 std::to_string(count));
    Codec codec;
    codec.dependencies.resize(count);
    codec.models.resize(count);
    int64_t cells = 0;
    for (size_t c = 0; c < count; c++)
    {
        check_column(table, int32_t(c), codec.dependencies[c]);
        std::vector<int32_t> &deps = codec.dependencies[c];
        std::sort(deps.begin(), deps.end());
        deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
        Column &column = table.columns[c];
        column.contexts = 1;
        for (size_t f = column.features.size(); f-- > 0;)
        {
            column.shift_of[f] = column.contexts;
            column.contexts *= uint32_t(effective_radix(column.features[f]));
        }
        column.external_features = false;
        for (const Feature &feature : column.features)
            column.external_features = column.external_features || feature.source != int32_t(c);
        column.scale = column.grid == PER_BLOCK ? 1 : power_of_ten(column.grid);
        column.subtract_sign_scale = column.anchor_subtract ? -column.step_scale : column.step_scale;
        if (column.coder == CODER_TANS)
        {
            cells += int64_t(column.contexts) << column.state_bits;
            if (cells > MAX_MODEL_CELLS)
                refuse_column(Kind::Schema, column, "the modelled columns together need more than 2^28 table cells");
            if (column.token != TOKEN_RANK)
                derive_alphabet(column, int32_t(c));
        }
    }
    codec.table = std::move(table);
    return codec;
}

std::vector<uint8_t> Codec::closure(const std::vector<uint8_t> &wanted) const
{
    std::vector<uint8_t> need(wanted);
    need.resize(table.columns.size(), 0);
    for (size_t c = table.columns.size(); c-- > 0;)
        if (need[c])
            for (int32_t dependency : dependencies[c])
                need[size_t(dependency)] = 1;
    return need;
}

} // namespace ccf
