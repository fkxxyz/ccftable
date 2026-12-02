// The runtime form of a declaration: the flat `Column` the decode and encode loops read.
//
// Parsing and writing a declaration, the JSON form and the combination rules are in schema/; they fill the *declared*
// fields of a `Column` and never run a row. The *derived* fields (contexts, carried tables, token sets, dictionary) are
// filled by `codec::prepare`. Nothing in this file knows a word's spelling.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "common.hpp"

namespace ccf
{

constexpr int32_t LANES = 3;
constexpr int32_t MAX_CONTEXTS = 65536;
constexpr int32_t MAX_ALPHABET = 1024;
constexpr int32_t MAX_STATE_BITS = 12;
constexpr int32_t MAX_FEATURES = 8;
constexpr int32_t MAX_GROUP = 8;
constexpr int32_t MAX_GRID = 12;
constexpr int32_t MAX_LAG = 2;
constexpr int32_t MAX_MANTISSA = 8;
constexpr int32_t MAX_COLUMNS = 255;
constexpr int32_t PER_BLOCK = 0xFF;
constexpr int32_t DICTIONARY = 1024;
// The rows a planes column decodes at a time; measured fastest of 128 to 4096 on a one-second month.
constexpr int32_t BLOCK_ROWS = 512;

enum Form
{
    FORM_ABSOLUTE = 0,
    FORM_ANCHORED = 1,
};
// The units an `instant` column counts in, as the file states them. Zero is no instant at all.
enum InstantUnit
{
    INSTANT_NONE = 0,
    INSTANT_SECOND = 1,
    INSTANT_MILLISECOND = 2,
    INSTANT_MICROSECOND = 3,
    INSTANT_NANOSECOND = 4,
};

enum AnchorKind
{
    ANCHOR_VALUE = 0,
    ANCHOR_MAX = 1,
    ANCHOR_MIN = 2,
};
// A column's anchor and its second anchor are indices into the table's columns, and -1 says the column has none.
constexpr int32_t NO_ANCHOR = -1;
enum Coder
{
    CODER_PLANES = 0,
    CODER_TANS = 1,
};
enum Token
{
    TOKEN_SIZE_CLASS = 0,
    TOKEN_RANK = 1,
    TOKEN_DIRECT = 2,
};
enum Transform
{
    TRANSFORM_VALUE = 0,
    TRANSFORM_SAME = 1,
    TRANSFORM_CLASS = 2,
};
enum FrameForm
{
    FRAME_PLANES = 0,
    FRAME_TANS = 1,
    FRAME_STEP = 2,
};

// A value as a symbol plus extra bits: below 2^(mant+3) a value is its own symbol; above, 2^mant symbols an octave

struct Tokens
{
    int32_t mant = 0;
    uint32_t alpha = 0;
    std::vector<uint64_t> base;
    std::vector<uint8_t> extra;

    void init(int32_t mantissa)
    {
        mant = mantissa;
        const uint32_t limit = 1u << (mantissa + 3);
        alpha = limit + static_cast<uint32_t>(64 - (mantissa + 4) + 1) * (1u << mantissa);
        base.resize(alpha);
        extra.resize(alpha);
        for (uint32_t s = 0; s < alpha; s++)
        {
            if (s < limit)
            {
                base[s] = static_cast<uint64_t>(s);
                extra[s] = 0;
                continue;
            }
            const uint32_t bits = (s - limit) / (1u << mantissa) + static_cast<uint32_t>(mantissa) + 4u;
            const uint32_t m = (s - limit) % (1u << mantissa);
            const uint32_t e = bits - 1u - static_cast<uint32_t>(mantissa);
            base[s] = (1ULL << (bits - 1)) | (static_cast<uint64_t>(m) << e);
            extra[s] = static_cast<uint8_t>(e);
        }
    }

    int32_t split(uint64_t value, int32_t *extra_bits, uint64_t *low) const
    {
        const uint64_t limit = 1ULL << (mant + 3);
        if (value < limit)
        {
            *extra_bits = 0;
            *low = 0;
            return static_cast<int32_t>(value);
        }
        const int32_t bits = bit_length(value);
        const int32_t e = bits - 1 - mant;
        *extra_bits = e;
        *low = value & ((1ULL << e) - 1);
        return static_cast<int32_t>(limit) + (bits - (mant + 4)) * (1 << mant) +
               static_cast<int32_t>((value >> e) & ((1u << mant) - 1));
    }
};

// --- the declaration ------------------------------------------------------------------------------------------

struct Feature
{
    uint8_t transform = TRANSFORM_VALUE;
    uint8_t source = 0;
    uint8_t offset = 0;
    int8_t lag = 0;
    uint16_t radix = 2;
    uint8_t divisor = 1;
    // The name the file gave this feature's source, before it is resolved to `source`: a declaration names a column
    // rather than numbering it, so a column can be inserted without renumbering anything. Only the parse fills it.
    std::string source_ref;
};

struct Column
{
    std::string name;
    uint8_t form = FORM_ABSOLUTE;
    uint8_t zigzag = 0;
    int32_t anchor = NO_ANCHOR;
    int32_t anchor_other = NO_ANCHOR;
    // The column a `book` prediction keys on: the step is measured from the value this column last held at a row whose
    // key column equals this row's, within the chunk. `NO_ANCHOR` for every column that is not a book.
    int32_t book = NO_ANCHOR;
    // How many of the key's values a book holds, most recent first: 1 states a step from the newest, more let a row
    // name which one it continues. `anchor_bias` says what continuing means: the remembered value, or the one after it.
    uint8_t book_recent = 1;
    uint8_t anchor_kind = ANCHOR_VALUE;
    uint8_t anchor_lag = 1;
    uint8_t anchor_subtract = 0;
    // The integer type every stored value fits, ``signed << 2 | log2(bytes)``: a fact the writer enforced, which the
    // decoder only checks is one it knows. Which type a value is written as is the caller's slot.
    uint8_t width = 7;
    int64_t anchor_bias = 0;
    int64_t step_scale = 1;
    uint8_t grid = 0;
    // 64 when the stored integers are a float's bits: the value is those eight bytes read as a double, so the grid plays
    // no part, and every step from a neighbour is arithmetic modulo 2^64.
    uint8_t bit_pattern = 0;
    // 0 when the integers are not instants, else the unit they count in (see `InstantUnit`).
    uint8_t instant_unit = 0;
    // 1 when the integers are an ordinal: a count that orders the rows and is not a time (see the `ordinal` word).
    uint8_t ordinal = 0;
    uint8_t coder = CODER_PLANES;
    uint8_t group = 1;
    uint8_t token = TOKEN_SIZE_CLASS;
    uint8_t mantissa = 1;
    uint8_t state_bits = 10;
    std::vector<Feature> features;
    // As a feature's `source_ref`: the names the file gave the two columns this one steps from. Only the parse fills
    // them; a Table built from a schema never holds one.
    std::string anchor_ref;
    std::string anchor_other_ref;
    std::string book_ref;

    uint32_t contexts = 1;
    uint32_t shift_of[MAX_FEATURES] = {};
    // Whether any feature reads another column, so a column whose features are all its own history skips the pass.
    bool external_features = false;
    // A carried feature reads the symbol its lane decoded `lag` steps ago, so the features of one lag fold into one
    // table a symbol: a step adds two reads to its context, however many features the column carries.
    bool carries[MAX_LAG] = {};
    uint16_t carried[MAX_LAG][MAX_ALPHABET] = {};
    Tokens size_class;
    Tokens rank_tokens; // a rank column's own token set, which states a rank as a symbol and extra bits
    uint32_t alpha = 0;
    uint32_t rank_symbols = 0;
    uint64_t dictionary_mask = 0;
    std::vector<int64_t> dictionary;
    int64_t scale = 1;
    // ``anchor_subtract`` as a sign on ``step_scale``: a row's reconstruction is then one multiply, not a choice.
    int64_t subtract_sign_scale = 1;
};


// The declared table: what a file states about its columns, before any model.
struct Table
{
    // The index column (the one a range read seeks with), or PER_BLOCK-style 255 for none.
    uint8_t index_column = 255;
    std::vector<Column> columns;
    // Whether a later column's features read this one, so its values must survive the chunk.
    std::vector<bool> retain;
    // Whether a later column's anchor reads this one. An anchor adds to the finished int64 value, so such a column is
    // kept whole; a column only features read needs no more than the byte planes made from it.
    std::vector<bool> anchored;

    int32_t steps(int32_t col, int32_t rows) const
    {
        const int32_t g = columns[static_cast<size_t>(col)].group;
        return (rows + g - 1) / g;
    }
};

} // namespace ccf
