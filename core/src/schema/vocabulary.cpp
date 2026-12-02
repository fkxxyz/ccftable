// The vocabulary table (see vocabulary.hpp). Every statement about a word is a row here; spec/declaration.md gives the
// meaning, and a rule's `id` is the number it has there or in spec/tans.md section 8.

#include "schema/vocabulary.hpp"

#include <bit>
#include <cstring>

// The rows name only the fields they state; the rest take their defaults.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif

namespace ccf::schema
{

const char *slot_name(Slot slot)
{
    switch (slot)
    {
    case Slot::Value:
        return "value";
    case Slot::Predict:
        return "predict";
    case Slot::Code:
        return "code";
    case Slot::Feature:
        return "feature";
    case Slot::Column:
        return "column";
    }
    return "";
}

// --- instances ------------------------------------------------------------------------------------------------

namespace
{

size_t index_of(const Word &word, std::string_view name)
{
    for (size_t i = 0; i < word.params.size(); i++)
        if (name == word.params[i].name)
            return i;
    return word.params.size();
}

} // namespace

const Value *Instance::find(std::string_view name) const
{
    const size_t i = index_of(*word, name);
    return i < values.size() && values[i].set ? &values[i] : nullptr;
}

Value *Instance::find(std::string_view name)
{
    return const_cast<Value *>(static_cast<const Instance *>(this)->find(name));
}

int64_t Instance::integer(std::string_view name) const
{
    return find(name)->i;
}

const std::string &Instance::text(std::string_view name) const
{
    return find(name)->s;
}

int Instance::choice(std::string_view name) const
{
    const Param &param = word->params[index_of(*word, name)];
    for (size_t i = 0; i < param.choices.size(); i++)
        if (find(name)->s == param.choices[i])
            return static_cast<int>(i);
    return -1;
}

void Instance::set(std::string_view name, int64_t value)
{
    Value &v = values[index_of(*word, name)];
    v.set = true;
    v.i = value;
}

void Instance::set(std::string_view name, std::string value)
{
    Value &v = values[index_of(*word, name)];
    v.set = true;
    v.s = std::move(value);
}

void Instance::set_choice(std::string_view name, int index)
{
    set(name, std::string(word->params[index_of(*word, name)].choices[static_cast<size_t>(index)]));
}

Instance make_instance(const Word &word)
{
    Instance instance;
    instance.word = &word;
    instance.values.resize(word.params.size());
    return instance;
}

void fill_defaults(Instance &instance)
{
    for (size_t i = 0; i < instance.values.size(); i++)
    {
        const Param &param = instance.word->params[i];
        Value &value = instance.values[i];
        if (value.set)
            continue;
        if (param.default_int)
        {
            value.set = true;
            value.i = *param.default_int;
        }
        else if (param.default_text)
        {
            value.set = true;
            value.s = param.default_text;
        }
    }
}

// --- the words ------------------------------------------------------------------------------------------------

namespace
{

const Param ZIGZAG{.name = "zigzag", .type = Type::Flag, .default_int = 0};
const Param STATE_BITS{.name = "state_bits", .default_int = 10, .ranges = {{1, 12}}};
const Param MANTISSA{.name = "mantissa", .required = true, .ranges = {{0, MAX_MANTISSA}}};
const Param BIAS{.name = "bias", .default_int = 0};

constexpr uint8_t BITS_WIDTH = 7; // eight signed bytes

// A value word's column holds nothing a different value word could hold.
bool plain(const Column &c)
{
    return c.bit_pattern == 0 && c.instant_unit == 0 && c.ordinal == 0;
}
bool eight_bytes_no_grid(const Column &c)
{
    return c.width == BITS_WIDTH && c.grid == 0;
}

void set_eight_bytes(Column &c)
{
    c.width = BITS_WIDTH;
    c.grid = 0;
    c.bit_pattern = 0;
    c.instant_unit = INSTANT_NONE;
    c.ordinal = 0;
}

// predict: what a column holds when it states no anchor and no book
void set_absolute(Column &c)
{
    c.form = FORM_ABSOLUTE;
    c.anchor = NO_ANCHOR;
    c.anchor_other = NO_ANCHOR;
    c.book = NO_ANCHOR;
    c.book_recent = 1;
    c.anchor_kind = ANCHOR_VALUE;
    c.anchor_lag = 1;
    c.anchor_subtract = 0;
    c.anchor_bias = 0;
    c.step_scale = 1;
}

void set_planes(Column &c)
{
    c.coder = CODER_PLANES;
    c.token = TOKEN_SIZE_CLASS;
    c.group = 1;
    c.mantissa = 1;
    c.state_bits = 10;
}

void set_tans(const Instance &in, Column &c, uint8_t token)
{
    set_planes(c);
    c.coder = CODER_TANS;
    c.token = token;
    c.mantissa = static_cast<uint8_t>(in.integer("mantissa"));
    c.state_bits = static_cast<uint8_t>(in.integer("state_bits"));
    c.zigzag = static_cast<uint8_t>(in.integer("zigzag"));
}

bool holds_tans(const View &v, uint8_t token, Instance &out)
{
    const Column &c = v.column;
    if (c.coder != CODER_TANS || c.token != token)
        return false;
    out.set("mantissa", c.mantissa);
    out.set("state_bits", c.state_bits);
    out.set("zigzag", c.zigzag);
    return true;
}

void set_feature(const Instance &in, Target t, uint8_t transform)
{
    t.feature->transform = transform;
    t.feature->radix = in.find("radix") ? static_cast<uint16_t>(in.integer("radix")) : 2; // `same` has two values
    t.feature->divisor = in.find("divisor") ? static_cast<uint8_t>(in.integer("divisor")) : 1;
}

std::vector<Word> build()
{
    const Test code_is_planes{Slot::Code, nullptr, Op::Is, {"planes"}};
    std::vector<Word> w;

    // ----- value
    w.push_back(Word{
        .slot = Slot::Value,
        .name = "int",
        .summary = "A stored integer of `bytes` bytes on the decimal grid 10^-grid; grid 255 decides the grid per chunk.",
        .slot_default = false,
        .params = {{.name = "bytes", .required = true, .ranges = {{1, 1}, {2, 2}, {4, 4}, {8, 8}}},
                   {.name = "signed", .type = Type::Flag, .default_int = 0},
                   {.name = "grid", .default_int = 0, .ranges = {{0, MAX_GRID}, {PER_BLOCK, PER_BLOCK}},
                    .alias = Alias{PER_BLOCK, "block"}}},
        .rules = {{nullptr, "an int of 8 bytes is signed", {{Slot::Value, "bytes", Op::Is, {8}}},
                   {Slot::Value, "signed", Op::Is, {1}}},
                  {"7", "grid 255 requires code planes: a modelled column's grid is the whole file's",
                   {{Slot::Value, "grid", Op::Is, {PER_BLOCK}}}, code_is_planes}},
        .stored = Stored::Width,
        .reading = Reading::Decimal,
        .apply =
            [](const Instance &in, Target t)
        {
            set_eight_bytes(t.column);
            const int64_t bytes = in.integer("bytes");
            t.column.width = static_cast<uint8_t>(in.integer("signed") << 2 | std::countr_zero(static_cast<uint64_t>(bytes)));
            t.column.grid = static_cast<uint8_t>(in.integer("grid"));
        },
        .emit =
            [](const View &v, Instance &out)
        {
            const Column &c = v.column;
            if (!plain(c) || c.width > 7)
                return false;
            out.set("bytes", int64_t{1} << (c.width & 3));
            out.set("signed", c.width >> 2);
            out.set("grid", c.grid);
            return true;
        }});
    w.push_back(Word{
        .slot = Slot::Value,
        .name = "bits",
        .summary = "A 64-bit pattern: the IEEE 754 binary64 those eight bytes spell, so any double is stored exactly.",
        .slot_default = false,
        .params = {},
        .rules = {{"6", "bits requires code planes", {}, code_is_planes},
                  {"6", "a bits column's anchor has scale 1", {{Slot::Predict, nullptr, Op::Is, {"anchor"}}},
                   {Slot::Predict, "scale", Op::Is, {1}}}},
        .stored = Stored::I64,
        .reading = Reading::F64,
        .apply = [](const Instance &, Target t)
        {
            set_eight_bytes(t.column);
            t.column.bit_pattern = 64;
        },
        .emit = [](const View &v, Instance &) { return v.column.bit_pattern == 64 && v.column.instant_unit == 0 &&
                                                       v.column.ordinal == 0 && eight_bytes_no_grid(v.column); }});
    w.push_back(Word{
        .slot = Slot::Value,
        .name = "instant",
        .summary = "A count of `unit` since 1970-01-01T00:00:00Z, as a signed 64-bit integer.",
        .slot_default = false,
        .params = {{.name = "unit", .type = Type::Text, .required = true, .choices = {"s", "ms", "us", "ns"}}},
        .rules = {},
        .stored = Stored::I64,
        .reading = Reading::I64,
        .apply = [](const Instance &in, Target t)
        {
            set_eight_bytes(t.column);
            t.column.instant_unit = static_cast<uint8_t>(in.choice("unit") + INSTANT_SECOND);
        },
        .emit = [](const View &v, Instance &out)
        {
            const Column &c = v.column;
            if (c.instant_unit < INSTANT_SECOND || c.instant_unit > INSTANT_NANOSECOND || c.bit_pattern != 0 ||
                c.ordinal != 0 || !eight_bytes_no_grid(c))
                return false;
            out.set_choice("unit", c.instant_unit - INSTANT_SECOND);
            return true;
        }});
    w.push_back(Word{
        .slot = Slot::Value,
        .name = "ordinal",
        .summary = "A signed 64-bit count that orders rows and is not a time.",
        .slot_default = false,
        .params = {},
        .rules = {},
        .stored = Stored::I64,
        .reading = Reading::I64,
        .apply = [](const Instance &, Target t)
        {
            set_eight_bytes(t.column);
            t.column.ordinal = 1;
        },
        .emit = [](const View &v, Instance &) { return v.column.ordinal == 1 && v.column.bit_pattern == 0 &&
                                                       v.column.instant_unit == 0 && eight_bytes_no_grid(v.column); }});

    // ----- predict
    w.push_back(Word{
        .slot = Slot::Predict,
        .name = "none",
        .summary = "The decoded step is the stored integer.",
        .slot_default = true,
        .params = {},
        .rules = {},
        .stored = Stored::None,
        .reading = Reading::None,
        .apply = [](const Instance &, Target t) { set_absolute(t.column); },
        .emit = [](const View &v, Instance &)
        {
            const Column &c = v.column;
            return c.form == FORM_ABSOLUTE && c.anchor == NO_ANCHOR && c.anchor_other == NO_ANCHOR &&
                   c.book == NO_ANCHOR && c.anchor_bias == 0 && c.step_scale == 1 && c.anchor_subtract == 0;
        }});
    w.push_back(Word{
        .slot = Slot::Predict,
        .name = "anchor",
        .summary = "The stored integer is a step from an anchor: a column, or the larger or smaller of two, one row back or this row.",
        .slot_default = false,
        .params = {{.name = "of", .type = Type::Column, .required = true, .self_ok = true},
                   {.name = "kind", .type = Type::Text, .default_text = "value", .choices = {"value", "max", "min"}},
                   {.name = "other", .type = Type::Column},
                   {.name = "lag", .default_int = 1, .ranges = {{0, 1}}},
                   {.name = "sign", .default_int = 1, .ranges = {{-1, -1}, {1, 1}}},
                   BIAS,
                   {.name = "scale", .default_int = 1, .ranges = {{1, INT64_MAX}}}},
        .rules = {{"2", "an anchor of the column itself has kind value", {{Slot::Predict, "of", Op::Own}},
                   {Slot::Predict, "kind", Op::Is, {"value"}}},
                  {"2", "an anchor of the column itself has lag 1", {{Slot::Predict, "of", Op::Own}},
                   {Slot::Predict, "lag", Op::Is, {1}}},
                  {nullptr, "anchor kind value takes no other", {{Slot::Predict, "kind", Op::Is, {"value"}}},
                   {Slot::Predict, "other", Op::Absent}},
                  {nullptr, "anchor kind max or min requires other", {{Slot::Predict, "kind", Op::IsNot, {"value"}}},
                   {Slot::Predict, "other", Op::Present}},
                  {"4", "lag 0 requires bias 0", {{Slot::Predict, "lag", Op::Is, {0}}},
                   {Slot::Predict, "bias", Op::Is, {0}}},
                  {"4", "lag 0 requires scale 1", {{Slot::Predict, "lag", Op::Is, {0}}},
                   {Slot::Predict, "scale", Op::Is, {1}}}},
        .stored = Stored::None,
        .reading = Reading::None,
        .apply = [](const Instance &in, Target t)
        {
            Column &c = t.column;
            set_absolute(c);
            c.form = FORM_ANCHORED;
            c.anchor = static_cast<int32_t>(in.integer("of"));
            c.anchor_other = in.find("other") ? static_cast<int32_t>(in.integer("other")) : NO_ANCHOR;
            c.anchor_kind = static_cast<uint8_t>(in.choice("kind"));
            c.anchor_lag = static_cast<uint8_t>(in.integer("lag"));
            c.anchor_subtract = in.integer("sign") < 0 ? 1 : 0;
            c.anchor_bias = in.integer("bias");
            c.step_scale = in.integer("scale");
        },
        .emit = [](const View &v, Instance &out)
        {
            const Column &c = v.column;
            if (c.form != FORM_ANCHORED || c.book != NO_ANCHOR || c.anchor_kind > ANCHOR_MIN)
                return false;
            out.set("of", c.anchor);
            out.set_choice("kind", c.anchor_kind);
            if (c.anchor_other != NO_ANCHOR)
                out.set("other", c.anchor_other);
            out.set("lag", c.anchor_lag);
            out.set("sign", c.anchor_subtract ? -1 : 1);
            out.set("bias", c.anchor_bias);
            out.set("scale", c.step_scale);
            return true;
        }});
    w.push_back(Word{
        .slot = Slot::Predict,
        .name = "book",
        .summary = "A step from the value this column last held at a row with the same key.",
        .slot_default = false,
        .params = {{.name = "of", .type = Type::Column, .required = true},
                   {.name = "recent", .default_int = 1, .ranges = {{1, 1}, {2, 2}, {4, 4}, {8, 8}}},
                   BIAS},
        .rules = {{"9", "book requires code tans.size-class or tans.rank", {},
                   {Slot::Code, nullptr, Op::Is, {"tans.size-class", "tans.rank"}}}},
        .stored = Stored::None,
        .reading = Reading::None,
        .apply = [](const Instance &in, Target t)
        {
            Column &c = t.column;
            set_absolute(c);
            c.form = FORM_ANCHORED;
            c.book = static_cast<int32_t>(in.integer("of"));
            c.book_recent = static_cast<uint8_t>(in.integer("recent"));
            c.anchor_lag = 0;
            c.anchor_bias = in.integer("bias");
        },
        .emit = [](const View &v, Instance &out)
        {
            const Column &c = v.column;
            if (c.form != FORM_ANCHORED || c.book == NO_ANCHOR)
                return false;
            out.set("of", c.book);
            out.set("recent", c.book_recent);
            out.set("bias", c.anchor_bias);
            return true;
        }});

    // ----- code
    w.push_back(Word{
        .slot = Slot::Code,
        .name = "planes",
        .summary = "Byte planes of the steps, one zstd frame a chunk.",
        .slot_default = true,
        .params = {ZIGZAG},
        .rules = {{"8", "planes has no features", {}, {Slot::Column, "features", Op::Is, {0}}}},
        .stored = Stored::None,
        .reading = Reading::None,
        .apply = [](const Instance &in, Target t)
        {
            set_planes(t.column);
            t.column.zigzag = static_cast<uint8_t>(in.integer("zigzag"));
        },
        .emit = [](const View &v, Instance &out)
        {
            if (v.column.coder != CODER_PLANES)
                return false;
            out.set("zigzag", v.column.zigzag);
            return true;
        }});
    const Rule alphabet{"D2", "a mantissa above 3 gives an alphabet over 1,024 symbols", {},
                        {Slot::Code, "mantissa", Op::AtMost, {3}}};
    w.push_back(Word{
        .slot = Slot::Code,
        .name = "tans.size-class",
        .summary = "Modelled coding: a symbol is a size class, and the bits under its leading bit follow it.",
        .slot_default = false,
        .params = {MANTISSA, STATE_BITS, ZIGZAG},
        .rules = {alphabet},
        .stored = Stored::None,
        .reading = Reading::None,
        .apply = [](const Instance &in, Target t) { set_tans(in, t.column, TOKEN_SIZE_CLASS); },
        .emit = [](const View &v, Instance &out) { return holds_tans(v, TOKEN_SIZE_CLASS, out); }});
    w.push_back(Word{
        .slot = Slot::Code,
        .name = "tans.rank",
        .summary = "Modelled coding with a dictionary of the frequent steps; any other step is a size class.",
        .slot_default = false,
        .params = {MANTISSA, STATE_BITS, ZIGZAG},
        .rules = {alphabet},
        .stored = Stored::None,
        .reading = Reading::None,
        .apply = [](const Instance &in, Target t) { set_tans(in, t.column, TOKEN_RANK); },
        .emit = [](const View &v, Instance &out) { return holds_tans(v, TOKEN_RANK, out); }});
    w.push_back(Word{
        .slot = Slot::Code,
        .name = "tans.direct",
        .summary = "Modelled coding of one-bit values packed `group` rows to a symbol.",
        .slot_default = false,
        .params = {{.name = "group", .required = true, .ranges = {{1, MAX_GROUP}}}, STATE_BITS},
        .rules = {{"10", "tans.direct requires predict none", {}, {Slot::Predict, nullptr, Op::Is, {"none"}}}},
        .stored = Stored::None,
        .reading = Reading::None,
        .apply = [](const Instance &in, Target t)
        {
            Column &c = t.column;
            set_planes(c);
            c.coder = CODER_TANS;
            c.token = TOKEN_DIRECT;
            c.group = static_cast<uint8_t>(in.integer("group"));
            c.state_bits = static_cast<uint8_t>(in.integer("state_bits"));
            c.zigzag = 0;
        },
        .emit = [](const View &v, Instance &out)
        {
            const Column &c = v.column;
            if (c.coder != CODER_TANS || c.token != TOKEN_DIRECT || c.zigzag != 0)
                return false;
            out.set("group", c.group);
            out.set("state_bits", c.state_bits);
            return true;
        }});

    // ----- feature
    const Rule carried_lag{"D4", "a feature of the column itself has lag 1 or 2",
                           {{Slot::Feature, "own", Op::Is, {1}}}, {Slot::Feature, "lag", Op::Is, {1, 2}}};
    const Param radix{.name = "radix", .required = true, .ranges = {{2, 4096}}};
    w.push_back(Word{
        .slot = Slot::Feature,
        .name = "value",
        .summary = "The neighbouring value, clamped to radix - 1.",
        .slot_default = false,
        .params = {radix},
        .rules = {carried_lag,
                  {"D5", "a value feature of another column has radix at most 256",
                   {{Slot::Feature, "own", Op::Is, {0}}}, {Slot::Feature, "radix", Op::AtMost, {256}}}},
        .stored = Stored::None,
        .reading = Reading::None,
        .apply = [](const Instance &in, Target t) { set_feature(in, t, TRANSFORM_VALUE); },
        .emit = [](const View &v, Instance &out)
        {
            if (v.feature->transform != TRANSFORM_VALUE)
                return false;
            out.set("radix", v.feature->radix);
            return true;
        }});
    w.push_back(Word{
        .slot = Slot::Feature,
        .name = "same",
        .summary = "Whether the neighbouring value equals the one before it; two values, so it counts as radix 2.",
        .slot_default = false,
        .params = {},
        .rules = {{"3", "same is not read from the column itself", {}, {Slot::Feature, "own", Op::Is, {0}}}},
        .stored = Stored::None,
        .reading = Reading::None,
        .apply = [](const Instance &in, Target t) { set_feature(in, t, TRANSFORM_SAME); },
        .emit = [](const View &v, Instance &) { return v.feature->transform == TRANSFORM_SAME; }});
    w.push_back(Word{
        .slot = Slot::Feature,
        .name = "class",
        .summary = "The bit length of the neighbouring value divided by `divisor`, capped at radix - 1.",
        .slot_default = false,
        .params = {radix, {.name = "divisor", .default_int = 1, .ranges = {{1, 64}}}},
        .rules = {carried_lag},
        .stored = Stored::None,
        .reading = Reading::None,
        .apply = [](const Instance &in, Target t) { set_feature(in, t, TRANSFORM_CLASS); },
        .emit = [](const View &v, Instance &out)
        {
            if (v.feature->transform != TRANSFORM_CLASS)
                return false;
            out.set("radix", v.feature->radix);
            out.set("divisor", v.feature->divisor);
            return true;
        }});
    return w;
}

} // namespace

const std::vector<Word> &words()
{
    static const std::vector<Word> table = build();
    return table;
}

const Word *find_word(Slot slot, std::string_view name)
{
    for (const Word &word : words())
        if (word.slot == slot && name == word.name)
            return &word;
    return nullptr;
}

const Word &default_word(Slot slot)
{
    for (const Word &word : words())
        if (word.slot == slot && word.slot_default)
            return word;
    return words().front();
}

const std::vector<Rule> &column_rules()
{
    static const std::vector<Rule> rules = {
        {"5", "the index column is declared with instant or ordinal", {{Slot::Column, "index", Op::Is, {1}}},
         {Slot::Value, nullptr, Op::Is, {"instant", "ordinal"}}},
    };
    return rules;
}

} // namespace ccf::schema
