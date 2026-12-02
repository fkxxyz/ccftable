// The combination rules of spec/declaration.md and the declaration rules of spec/tans.md section 8: the rows a word
// states in the vocabulary table, evaluated generically, and the checks that are about the table rather than a word
// (names, references, the contexts a column's features multiply to, the model's cell budget, `chunk_rows`).

#include <unordered_set>

#include "schema/declaration.hpp"

namespace ccf::schema
{

namespace
{

constexpr uint64_t MAX_CELLS = uint64_t{1} << 28;
constexpr uint32_t MAX_CHUNK_ROWS = 1u << 24;

struct Context
{
    const Declaration &d;
    size_t column;
    const FeatureDecl *feature; // the feature being checked, or null
};

// What a test looks at: absent, an integer or a text.
struct Got
{
    bool has = false;
    bool text = false;
    int64_t i = 0;
    std::string_view s;
};

Got of_instance(const Instance &instance, const char *param)
{
    if (param == nullptr)
        return {true, true, 0, instance.word->name};
    const Value *value = instance.find(param);
    if (value == nullptr)
        return {};
    for (const Param &p : instance.word->params)
        if (std::string_view(p.name) == param)
            return p.type == Type::Text ? Got{true, true, 0, value->s} : Got{true, false, value->i, {}};
    return {};
}

Got lookup(const Test &test, const Context &x)
{
    const ColumnDecl &column = x.d.columns[x.column];
    switch (test.slot)
    {
    case Slot::Column:
    {
        const std::string_view name = test.param;
        if (name == "index")
            return {true, false, x.d.index == static_cast<int>(x.column), {}};
        return {true, false, static_cast<int64_t>(column.features.size()), {}};
    }
    case Slot::Feature:
    {
        const std::string_view name = test.param;
        if (name == "own")
            return {true, false, x.feature->source_index == static_cast<int>(x.column), {}};
        if (name == "lag")
            return {true, false, x.feature->lag, {}};
        if (name == "offset")
            return {true, false, x.feature->offset, {}};
        return of_instance(x.feature->word, test.param);
    }
    default:
        return of_instance(column.slots[static_cast<size_t>(test.slot)], test.param);
    }
}

bool equals(const Got &got, const Lit &lit)
{
    return lit.s ? got.has && got.text && got.s == lit.s : got.has && !got.text && got.i == lit.i;
}

bool holds(const Test &test, const Context &x)
{
    const Got got = lookup(test, x);
    switch (test.op)
    {
    case Op::Present:
        return got.has;
    case Op::Absent:
        return !got.has;
    case Op::Is:
    case Op::IsNot:
    {
        bool any = false;
        for (const Lit &lit : test.of)
            any = any || equals(got, lit);
        return any == (test.op == Op::Is);
    }
    case Op::AtMost:
        return got.has && !got.text && got.i <= test.of[0].i;
    case Op::Own:
        return got.has && !got.text && got.i == static_cast<int64_t>(x.column);
    }
    return false;
}

void apply_rules(const std::vector<Rule> &rules, const Context &x, const std::string &where)
{
    for (const Rule &rule : rules)
    {
        bool active = true;
        for (const Test &test : rule.when)
            active = active && holds(test, x);
        if (active && !holds(rule.then, x))
            refuse(Kind::Schema, where + ": " + (rule.id ? std::string("rule ") + rule.id + ": " : "") + rule.text);
    }
}

// The radices of a column's features multiply to its contexts; a reading without a radix (`same`) has two values.
uint64_t radix_of(const Instance &feature)
{
    const Value *radix = feature.find("radix");
    return radix ? static_cast<uint64_t>(radix->i) : 2;
}

void check_references(const Declaration &d, size_t c)
{
    const ColumnDecl &column = d.columns[c];
    const std::string where = "column '" + column.name + "'";
    const auto n = static_cast<int64_t>(d.columns.size());
    for (const Instance &instance : column.slots)
        for (size_t i = 0; i < instance.values.size(); i++)
        {
            const Param &param = instance.word->params[i];
            if (param.type != Type::Column || !instance.values[i].set)
                continue;
            const int64_t index = instance.values[i].i;
            const std::string at = where + ": rule " + (index < 0 || index >= n ? "1" : "2") + ": " +
                                   instance.word->name + " " + param.name + " ";
            if (index < 0 || index >= n)
                refuse(Kind::Schema, at + "names no column");
            if (index > static_cast<int64_t>(c) || (index == static_cast<int64_t>(c) && !param.self_ok))
                refuse(Kind::Schema, at + "names '" + instance.values[i].s +
                                         "', which is not declared before this column");
        }
    for (size_t f = 0; f < column.features.size(); f++)
    {
        const int source = column.features[f].source_index;
        if (source < 0 || source >= n)
            refuse(Kind::Schema, where + ": rule 1: feature " + std::to_string(f) + " names no column as its source");
        if (source > static_cast<int>(c))
            refuse(Kind::Schema, where + ": rule 3: feature " + std::to_string(f) + " reads '" +
                                     d.columns[static_cast<size_t>(source)].name + "', declared after this column");
    }
}

// Returns the number of cells of the column's state tables, 0 when it has none.
uint64_t check_column(const Declaration &d, size_t c)
{
    const ColumnDecl &column = d.columns[c];
    const std::string where = "column '" + column.name + "'";
    for (const Instance &instance : column.slots)
        validate(instance, where + ", " + slot_name(static_cast<Slot>(&instance - column.slots)) + " " + instance.word->name);
    if (column.features.size() > MAX_FEATURES)
        refuse(Kind::Format, where + " declares " + std::to_string(column.features.size()) + " features, limit " +
                                 std::to_string(MAX_FEATURES));
    for (size_t f = 0; f < column.features.size(); f++)
    {
        const FeatureDecl &feature = column.features[f];
        const std::string at = where + ", feature " + std::to_string(f) + " (" + feature.word.word->name + ")";
        if (feature.offset > MAX_GROUP)
            refuse(Kind::Format, at + ": offset is " + std::to_string(feature.offset) + ", outside 0..8");
        if (feature.lag < -MAX_LAG || feature.lag > MAX_LAG)
            refuse(Kind::Format, at + ": lag is " + std::to_string(feature.lag) + ", outside -2..2");
        validate(feature.word, at);
    }
    check_references(d, c);

    const Context x{d, c, nullptr};
    for (const Instance &instance : column.slots)
        apply_rules(instance.word->rules, x, where);
    apply_rules(column_rules(), x, where);
    uint64_t contexts = 1;
    for (size_t f = 0; f < column.features.size(); f++)
    {
        const FeatureDecl &feature = column.features[f];
        const Context fx{d, c, &feature};
        apply_rules(feature.word.word->rules, fx,
                    where + ", feature " + std::to_string(f) + " (" + feature.word.word->name + ")");
        contexts *= radix_of(feature.word);
        if (contexts > MAX_CONTEXTS)
            refuse(Kind::Schema, where + ": rule 11: the radices of the features multiply to more than " +
                                     std::to_string(MAX_CONTEXTS) + " by feature " + std::to_string(f));
    }
    // Only a modelled coder has a state table, and only a modelled coder states `state_bits`.
    const Value *state_bits = column.slots[static_cast<size_t>(Slot::Code)].find("state_bits");
    return state_bits ? contexts << state_bits->i : 0;
}

} // namespace

void check_declaration(const Declaration &d, uint32_t chunk_rows)
{
    const size_t n = d.columns.size();
    if (n < 1 || n > MAX_COLUMNS)
        refuse(Kind::Format, "a table has 1 to " + std::to_string(MAX_COLUMNS) + " columns, this declaration has " +
                                 std::to_string(n));
    if (d.index != 255 && (d.index < 0 || d.index >= static_cast<int>(n)))
        refuse(Kind::Format, "index_column is " + std::to_string(d.index) + ", neither 255 nor below the column count " +
                                 std::to_string(n));
    std::unordered_set<std::string> names;
    for (size_t c = 0; c < n; c++)
    {
        const std::string &name = d.columns[c].name;
        if (name.empty() || name.size() > 255)
            refuse(Kind::Format, "column " + std::to_string(c) + " has a name of " + std::to_string(name.size()) +
                                     " bytes, outside 1..255");
        if (!valid_utf8(name))
            refuse(Kind::Format, "the name of column " + std::to_string(c) + " is not UTF-8");
        if (!names.insert(name).second)
            refuse(Kind::Schema, "rule 1: two columns are named '" + name + "'");
    }
    uint64_t cells = 0;
    int64_t group = 1;
    for (size_t c = 0; c < n; c++)
    {
        cells += check_column(d, c);
        if (const Value *g = d.columns[c].slots[static_cast<size_t>(Slot::Code)].find("group"))
            group = std::max(group, g->i);
    }
    if (cells > MAX_CELLS)
        refuse(Kind::Format, "the state tables of the modelled columns hold " + std::to_string(cells) +
                                 " cells, limit " + std::to_string(MAX_CELLS));
    if (chunk_rows > MAX_CHUNK_ROWS)
        refuse(Kind::Format, "chunk_rows " + std::to_string(chunk_rows) + " is above " + std::to_string(MAX_CHUNK_ROWS));
    if (chunk_rows != 0 && chunk_rows % group != 0)
        refuse(Kind::Schema, "chunk_rows " + std::to_string(chunk_rows) + " is not a multiple of the largest group " +
                                 std::to_string(group));
}

} // namespace ccf::schema
