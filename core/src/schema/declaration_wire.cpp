// The bytes of a declaration (spec/declaration.md "The declaration"): one generic reader and one generic writer over
// the vocabulary table. The reader refuses what is not in canonical form, so every schema has one byte string.

#include <algorithm>
#include <cstring>

#include "schema/declaration.hpp"
#include "schema/schema.hpp"

namespace ccf::schema
{

namespace
{

constexpr uint8_t WIRE_INT = 0;
constexpr uint8_t WIRE_TEXT = 1;

class Cursor
{
  public:
    Cursor(const uint8_t *bytes, size_t length) : p_(bytes), end_(bytes + length) {}

    uint8_t u8(const char *what)
    {
        need(1, what);
        return *p_++;
    }

    int64_t i64(const char *what)
    {
        need(8, what);
        int64_t v;
        std::memcpy(&v, p_, 8);
        p_ += 8;
        return v;
    }

    // A length byte and that many bytes of UTF-8.
    std::string text(const char *what)
    {
        const size_t n = u8(what);
        need(n, what);
        std::string s(reinterpret_cast<const char *>(p_), n);
        p_ += n;
        if (!valid_utf8(s))
            refuse(Kind::Format, std::string("the declaration's ") + what + " is not UTF-8");
        return s;
    }

    void done() const
    {
        if (p_ != end_)
            refuse(Kind::Format, "the declaration has " + std::to_string(end_ - p_) + " bytes left over");
    }

  private:
    void need(size_t n, const char *what) const
    {
        if (static_cast<size_t>(end_ - p_) < n)
            refuse(Kind::Format, std::string("the declaration ends before ") + what);
    }

    const uint8_t *p_;
    const uint8_t *end_;
};

// `count` parameters of `word`, in the order the file gives them.
Instance read_params(Cursor &in, const Word &word, size_t count, const std::string &where)
{
    Instance instance = make_instance(word);
    const std::string at = where + ", " + slot_name(word.slot) + " " + word.name;
    std::string previous;
    for (size_t k = 0; k < count; k++)
    {
        const std::string name = in.text("a parameter name");
        const uint8_t type = in.u8("a parameter type");
        Value value;
        value.set = true;
        if (type == WIRE_INT)
            value.i = in.i64("a parameter value");
        else if (type == WIRE_TEXT)
            value.s = in.text("a parameter value");
        else
            refuse(Kind::Format, at + ": parameter '" + name + "' has type " + std::to_string(type) + ", and a type is 0 or 1");
        if (k > 0 && name <= previous)
            refuse(Kind::Format, at + ": parameter '" + name + "' follows '" + previous +
                                     "', and parameters are in ascending order without repeats (not canonical)");
        previous = name;
        size_t index = 0;
        while (index < word.params.size() && name != word.params[index].name)
            index++;
        if (index == word.params.size())
            refuse(Kind::Format, at + ": unknown parameter '" + name + "'");
        const Param &param = word.params[index];
        const bool is_int = param.type == Type::Int || param.type == Type::Flag;
        if (is_int != (type == WIRE_INT))
            refuse(Kind::Format, at + ": parameter '" + name + "' has type " + std::to_string(type) + ", expected " +
                                     (is_int ? "0 (integer)" : "1 (text)"));
        if ((param.default_int && is_int && value.i == *param.default_int) ||
            (param.default_text && !is_int && value.s == param.default_text))
            refuse(Kind::Format, at + ": parameter '" + name + "' states its default (not canonical)");
        instance.values[index] = std::move(value);
    }
    validate(instance, at);
    fill_defaults(instance);
    return instance;
}

Instance read_word(Cursor &in, Slot slot, const std::string &where)
{
    const std::string name = in.text("a word name");
    const size_t count = in.u8("a parameter count");
    const Word *word = find_word(slot, name);
    if (word == nullptr)
        refuse(Kind::Format, where + ": unknown " + slot_name(slot) + " word '" + name + "'");
    return read_params(in, *word, count, where);
}

FeatureDecl read_feature(Cursor &in, const std::string &where)
{
    const std::string name = in.text("a feature name");
    FeatureDecl feature;
    feature.source = in.text("a feature source");
    feature.offset = in.u8("a feature offset");
    feature.lag = static_cast<int8_t>(in.u8("a feature lag"));
    const size_t count = in.u8("a parameter count");
    const Word *word = find_word(Slot::Feature, name);
    if (word == nullptr)
        refuse(Kind::Format, where + ": unknown feature word '" + name + "'");
    feature.word = read_params(in, *word, count, where);
    return feature;
}

// --- writing --------------------------------------------------------------------------------------------------

void put_text(std::vector<uint8_t> &out, const std::string &text)
{
    out.push_back(static_cast<uint8_t>(text.size()));
    out.insert(out.end(), text.begin(), text.end());
}

void put_params(std::vector<uint8_t> &out, const Instance &instance)
{
    const Word &word = *instance.word;
    std::vector<size_t> order;
    for (size_t i = 0; i < word.params.size(); i++)
    {
        const Param &param = word.params[i];
        const Value &value = instance.values[i];
        const bool is_default = (param.default_int && value.i == *param.default_int) ||
                                (param.default_text && value.s == param.default_text);
        if (value.set && !is_default)
            order.push_back(i);
    }
    std::sort(order.begin(), order.end(),
              [&](size_t a, size_t b) { return std::string_view(word.params[a].name) < word.params[b].name; });
    out.push_back(static_cast<uint8_t>(order.size()));
    for (const size_t i : order)
    {
        const Param &param = word.params[i];
        put_text(out, param.name);
        if (param.type == Type::Int || param.type == Type::Flag)
        {
            out.push_back(WIRE_INT);
            const int64_t v = instance.values[i].i;
            out.insert(out.end(), reinterpret_cast<const uint8_t *>(&v), reinterpret_cast<const uint8_t *>(&v) + 8);
        }
        else
        {
            out.push_back(WIRE_TEXT);
            put_text(out, instance.values[i].s);
        }
    }
}

void put_word(std::vector<uint8_t> &out, const Instance &instance)
{
    put_text(out, instance.word->name);
    put_params(out, instance);
}

} // namespace

Table parse_wire(const uint8_t *bytes, size_t length, uint32_t column_count, uint32_t chunk_rows)
{
    if (length > MAX_DECLARATION)
        refuse(Kind::Format, "the declaration is " + std::to_string(length) + " bytes, limit " +
                                 std::to_string(MAX_DECLARATION));
    if (column_count < 1 || column_count > MAX_COLUMNS)
        refuse(Kind::Format, "the header states " + std::to_string(column_count) + " columns, outside 1.." +
                                 std::to_string(MAX_COLUMNS));
    Cursor in(bytes, length);
    const uint8_t count = in.u8("its column count");
    if (count != column_count)
        refuse(Kind::Format, "the declaration states " + std::to_string(count) + " columns and the header " +
                                 std::to_string(column_count));
    Declaration d;
    d.index = in.u8("its index column");
    if (d.index != 255 && d.index >= count)
        refuse(Kind::Format, "index_column is " + std::to_string(d.index) + ", neither 255 nor below the column count " +
                                 std::to_string(count));
    d.columns.resize(count);
    for (size_t c = 0; c < count; c++)
    {
        ColumnDecl &column = d.columns[c];
        column.name = in.text("a column name");
        const std::string where = "column '" + column.name + "'";
        if (column.name.empty())
            refuse(Kind::Format, "column " + std::to_string(c) + " has an empty name");
        for (size_t s = 0; s < COLUMN_SLOTS; s++)
            column.slots[s] = read_word(in, static_cast<Slot>(s), where);
        const size_t features = in.u8("a feature count");
        if (features > MAX_FEATURES)
            refuse(Kind::Format, where + " declares " + std::to_string(features) + " features, limit " +
                                     std::to_string(MAX_FEATURES));
        for (size_t f = 0; f < features; f++)
            column.features.push_back(read_feature(in, where));
    }
    in.done();
    Table table = build(d, chunk_rows);
    // A declaration that says the same as a canonical one in other words (a feature naming its own column) is not
    // canonical either.
    const std::vector<uint8_t> canonical = write_wire(table);
    if (canonical.size() != length || std::memcmp(canonical.data(), bytes, length) != 0)
        refuse(Kind::Format, "the declaration is not in canonical form (for example a feature names its own column "
                             "instead of leaving the source empty)");
    return table;
}

std::vector<uint8_t> write_wire(const Table &table)
{
    const Declaration d = describe(table);
    check_declaration(d, 0);
    std::vector<uint8_t> out;
    out.push_back(static_cast<uint8_t>(d.columns.size()));
    out.push_back(static_cast<uint8_t>(d.index));
    for (const ColumnDecl &column : d.columns)
    {
        put_text(out, column.name);
        for (const Instance &instance : column.slots)
            put_word(out, instance);
        out.push_back(static_cast<uint8_t>(column.features.size()));
        for (const FeatureDecl &feature : column.features)
        {
            put_text(out, feature.word.word->name);
            put_text(out, feature.source);
            out.push_back(feature.offset);
            out.push_back(static_cast<uint8_t>(feature.lag));
            put_params(out, feature.word);
        }
    }
    return out;
}

} // namespace ccf::schema
