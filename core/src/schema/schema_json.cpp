// The JSON form of a schema (docs/design.md "Schema form") and the vocabulary as JSON: generic over the vocabulary table.
//
//   {"index": "ts", "columns": [
//     {"name": "ts", "value": {"word": "instant", "unit": "ms"}, "predict": {"word": "anchor", "of": "ts"}}]}
//
// A slot object holds `word` and the word's parameters; a feature object also `source`, `offset` and `lag`. `predict`
// and `code` default to the slot's default word, a parameter to its default.

#include <tuple>

#include "schema/declaration.hpp"
#include "schema/json.hpp"
#include "schema/schema.hpp"

namespace ccf::schema
{

namespace
{

// --- reading --------------------------------------------------------------------------------------------------

[[noreturn]] void fail(const std::string &where, const std::string &why)
{
    refuse(Kind::Format, "JSON " + where + ": " + why);
}

const Json &need(const Json &object, const char *key, Json::Kind kind, const char *what, std::string_view where)
{
    const Json *v = object.get(key);
    if (v == nullptr)
        fail(std::string(where), std::string("'") + key + "' is missing");
    if (v->kind != kind)
        fail(std::string(where), std::string("'") + key + "' is not " + what);
    return *v;
}

void only_keys(const Json &object, std::initializer_list<const char *> keys, const std::string &where)
{
    for (const auto &member : object.members)
    {
        bool known = false;
        for (const char *key : keys)
            known = known || member.first == key;
        if (!known)
            fail(where, "unknown key '" + member.first + "'");
    }
}

int64_t number(const Json &v, const std::string &where, const char *what)
{
    if (v.kind != Json::Kind::Int)
        fail(where, std::string(what) + " is not an integer");
    return v.i;
}

// A slot object (or a feature object, whose `extra` keys the caller reads) as an instance of one of the slot's words.
Instance read_word(const Json &object, Slot slot, const std::string &where, std::initializer_list<const char *> extra)
{
    if (object.kind != Json::Kind::Object)
        fail(where, std::string("the ") + slot_name(slot) + " is not an object");
    const std::string at = where + ", " + slot_name(slot);
    const Json &name = need(object, "word", Json::Kind::String, "a string", at);
    const Word *word = find_word(slot, name.s);
    if (word == nullptr)
        fail(at, "unknown " + std::string(slot_name(slot)) + " word '" + name.s + "'");
    Instance instance = make_instance(*word);
    for (const auto &[key, v] : object.members)
    {
        bool positional = key == "word";
        for (const char *k : extra)
            positional = positional || key == k;
        if (positional)
            continue;
        size_t i = 0;
        while (i < word->params.size() && key != word->params[i].name)
            i++;
        if (i == word->params.size())
            fail(at + " " + word->name, "unknown parameter '" + key + "'");
        const Param &param = word->params[i];
        const std::string p = at + " " + word->name + " parameter '" + key + "'";
        Value &value = instance.values[i];
        value.set = true;
        switch (param.type)
        {
        case Type::Int:
            if (v.kind == Json::Kind::String && param.alias && v.s == param.alias->name)
                value.i = param.alias->value;
            else if (v.kind == Json::Kind::Int)
                value.i = v.i;
            else
                fail(p, "is not an integer");
            break;
        case Type::Flag:
            if (v.kind != Json::Kind::Bool)
                fail(p, "is not true or false");
            value.i = v.b ? 1 : 0;
            break;
        case Type::Text:
        case Type::Column:
            if (v.kind != Json::Kind::String)
                fail(p, "is not a string");
            value.s = v.s;
            break;
        }
    }
    validate(instance, at + " " + word->name);
    fill_defaults(instance);
    return instance;
}

Instance default_instance(Slot slot)
{
    Instance instance = make_instance(default_word(slot));
    fill_defaults(instance);
    return instance;
}

ColumnDecl read_column(const Json &object, size_t c)
{
    const std::string at = "column " + std::to_string(c);
    if (object.kind != Json::Kind::Object)
        fail(at, "is not an object");
    only_keys(object, {"name", "value", "predict", "code", "features"}, at);
    ColumnDecl column;
    column.name = need(object, "name", Json::Kind::String, "a string", at).s;
    const std::string where = "column '" + column.name + "'";
    column.slots[0] = read_word(need(object, "value", Json::Kind::Object, "an object", where), Slot::Value, where, {});
    const Json *predict = object.get("predict");
    column.slots[1] = predict ? read_word(*predict, Slot::Predict, where, {}) : default_instance(Slot::Predict);
    const Json *code = object.get("code");
    column.slots[2] = code ? read_word(*code, Slot::Code, where, {}) : default_instance(Slot::Code);
    if (const Json *features = object.get("features"))
    {
        if (features->kind != Json::Kind::Array)
            fail(where, "'features' is not an array");
        if (features->items.size() > MAX_FEATURES)
            refuse(Kind::Format, where + " declares " + std::to_string(features->items.size()) + " features, limit " +
                                     std::to_string(MAX_FEATURES));
        for (const Json &item : features->items)
        {
            const std::string at_feature = where + ", feature " + std::to_string(column.features.size());
            FeatureDecl feature;
            feature.word = read_word(item, Slot::Feature, at_feature, {"source", "offset", "lag"});
            if (const Json *source = item.get("source"))
            {
                if (source->kind != Json::Kind::String || source->s.empty())
                    fail(at_feature, "'source' is not the name of a column (omit it for the column itself)");
                feature.source = source->s;
            }
            if (const Json *offset = item.get("offset"))
            {
                const int64_t v = number(*offset, at_feature, "'offset'");
                if (v < 0 || v > MAX_GROUP)
                    fail(at_feature, "'offset' is " + std::to_string(v) + ", outside 0..8");
                feature.offset = static_cast<uint8_t>(v);
            }
            if (const Json *lag = item.get("lag"))
            {
                const int64_t v = number(*lag, at_feature, "'lag'");
                if (v < -MAX_LAG || v > MAX_LAG)
                    fail(at_feature, "'lag' is " + std::to_string(v) + ", outside -2..2");
                feature.lag = static_cast<int8_t>(v);
            }
            column.features.push_back(std::move(feature));
        }
    }
    return column;
}

// --- writing --------------------------------------------------------------------------------------------------

bool is_default(const Param &param, const Value &value)
{
    return !value.set || (param.default_int && value.i == *param.default_int) ||
           (param.default_text && value.s == param.default_text);
}

void write_word(JsonWriter &out, const Instance &instance)
{
    out.begin_object();
    out.key("word");
    out.string(instance.word->name);
    for (size_t i = 0; i < instance.values.size(); i++)
    {
        const Param &param = instance.word->params[i];
        const Value &value = instance.values[i];
        if (is_default(param, value))
            continue;
        out.key(param.name);
        switch (param.type)
        {
        case Type::Int:
            if (param.alias && value.i == param.alias->value)
                out.string(param.alias->name);
            else
                out.integer(value.i);
            break;
        case Type::Flag:
            out.boolean(value.i != 0);
            break;
        case Type::Text:
        case Type::Column:
            out.string(value.s);
            break;
        }
    }
}

// A slot's default word with every parameter at its default is not written.
bool unstated(const Instance &instance)
{
    if (!instance.word->slot_default)
        return false;
    for (size_t i = 0; i < instance.values.size(); i++)
        if (!is_default(instance.word->params[i], instance.values[i]))
            return false;
    return true;
}

const char *type_name(Type type)
{
    switch (type)
    {
    case Type::Int:
        return "int";
    case Type::Flag:
        return "flag";
    case Type::Text:
        return "text";
    case Type::Column:
        return "column";
    }
    return "";
}

const char *stored_name(Stored stored)
{
    return stored == Stored::Width ? "width" : "i64";
}

const char *reading_name(Reading reading)
{
    return reading == Reading::Decimal ? "decimal" : reading == Reading::F64 ? "f64" : "i64";
}

void write_rules(JsonWriter &out, const std::vector<Rule> &rules)
{
    out.begin_array();
    for (const Rule &rule : rules)
    {
        out.begin_object();
        if (rule.id)
        {
            out.key("rule");
            out.string(rule.id);
        }
        out.key("text");
        out.string(rule.text);
        out.end_object();
    }
    out.end_array();
}

void write_param(JsonWriter &out, const Param &param)
{
    out.begin_object();
    out.key("name");
    out.string(param.name);
    out.key("type");
    out.string(type_name(param.type));
    out.key("required");
    out.boolean(param.required);
    if (param.default_int)
    {
        out.key("default");
        if (param.type == Type::Flag)
            out.boolean(*param.default_int != 0);
        else
            out.integer(*param.default_int);
    }
    if (param.default_text)
    {
        out.key("default");
        out.string(param.default_text);
    }
    if (param.type == Type::Flag)
    {
        out.key("ranges");
        out.begin_array();
        out.begin_array();
        out.integer(0);
        out.integer(1);
        out.end_array();
        out.end_array();
    }
    else if (!param.ranges.empty())
    {
        out.key("ranges");
        out.begin_array();
        for (const Interval &r : param.ranges)
        {
            out.begin_array();
            out.integer(r.lo);
            out.integer(r.hi);
            out.end_array();
        }
        out.end_array();
    }
    if (!param.choices.empty())
    {
        out.key("choices");
        out.begin_array();
        for (const char *choice : param.choices)
            out.string(choice);
        out.end_array();
    }
    if (param.alias)
    {
        out.key("alias");
        out.begin_object();
        out.key("name");
        out.string(param.alias->name);
        out.key("value");
        out.integer(param.alias->value);
        out.end_object();
    }
    if (param.type == Type::Column)
    {
        out.key("may_name_itself");
        out.boolean(param.self_ok);
    }
    out.end_object();
}

} // namespace

Table from_json(std::string_view text)
{
    const Json root = parse_json(text);
    if (root.kind != Json::Kind::Object)
        fail("the schema", "is not an object");
    only_keys(root, {"index", "columns"}, "the schema");
    const Json &columns = need(root, "columns", Json::Kind::Array, "an array", "the schema");
    if (columns.items.empty() || columns.items.size() > MAX_COLUMNS)
        refuse(Kind::Format, "a table has 1 to " + std::to_string(MAX_COLUMNS) + " columns, this schema has " +
                                 std::to_string(columns.items.size()));
    Declaration d;
    for (size_t c = 0; c < columns.items.size(); c++)
        d.columns.push_back(read_column(columns.items[c], c));
    if (const Json *index = root.get("index"))
    {
        if (index->kind != Json::Kind::String)
            fail("the schema", "'index' is not a column name");
        d.index = -1;
        for (size_t c = 0; c < d.columns.size(); c++)
            if (d.columns[c].name == index->s)
                d.index = static_cast<int>(c);
        if (d.index < 0)
            refuse(Kind::Format, "JSON the schema: 'index' names '" + index->s + "', which is no column");
    }
    return build(d, 0);
}

std::string to_json(const Table &table)
{
    const Declaration d = describe(table);
    check_declaration(d, 0);
    JsonWriter out;
    out.begin_object();
    if (d.index != 255)
    {
        out.key("index");
        out.string(d.columns[static_cast<size_t>(d.index)].name);
    }
    out.key("columns");
    out.begin_array(true);
    for (const ColumnDecl &column : d.columns)
    {
        out.begin_object();
        out.key("name");
        out.string(column.name);
        const char *keys[COLUMN_SLOTS] = {"value", "predict", "code"};
        for (size_t s = 0; s < COLUMN_SLOTS; s++)
        {
            if (unstated(column.slots[s]))
                continue;
            out.key(keys[s]);
            write_word(out, column.slots[s]);
            out.end_object();
        }
        if (!column.features.empty())
        {
            out.key("features");
            out.begin_array();
            for (const FeatureDecl &feature : column.features)
            {
                write_word(out, feature.word);
                if (!feature.source.empty())
                {
                    out.key("source");
                    out.string(feature.source);
                }
                if (feature.offset != 0)
                {
                    out.key("offset");
                    out.integer(feature.offset);
                }
                if (feature.lag != 0)
                {
                    out.key("lag");
                    out.integer(feature.lag);
                }
                out.end_object();
            }
            out.end_array();
        }
        out.end_object();
    }
    out.end_array();
    out.end_object();
    return out.text();
}

std::string vocabulary_json()
{
    JsonWriter out;
    out.begin_object();
    out.key("layout");
    out.integer(1);
    out.key("slots");
    out.begin_array(true);
    for (const Slot slot : {Slot::Value, Slot::Predict, Slot::Code, Slot::Feature})
    {
        out.begin_object();
        out.key("slot");
        out.string(slot_name(slot));
        out.key("words");
        out.begin_array(true);
        for (const Word &word : words())
        {
            if (word.slot != slot)
                continue;
            out.begin_object();
            out.key("name");
            out.string(word.name);
            out.key("summary");
            out.string(word.summary);
            if (word.slot_default)
            {
                out.key("default_word");
                out.boolean(true);
            }
            if (word.stored != Stored::None)
            {
                out.key("stored");
                out.string(stored_name(word.stored));
                out.key("reading");
                out.string(reading_name(word.reading));
            }
            out.key("params");
            out.begin_array();
            for (const Param &param : word.params)
                write_param(out, param);
            out.end_array();
            out.key("rules");
            write_rules(out, word.rules);
            out.end_object();
        }
        out.end_array();
        out.end_object();
    }
    out.end_array();
    // What every feature states beside its word's parameters: the column it reads and where it reads it.
    out.key("feature_fields");
    out.begin_array();
    out.begin_object();
    out.key("name");
    out.string("source");
    out.key("type");
    out.string("column");
    out.key("default");
    out.string("");
    out.end_object();
    for (const auto &[name, lo, hi] : {std::tuple{"offset", 0, MAX_GROUP}, std::tuple{"lag", -MAX_LAG, MAX_LAG}})
    {
        out.begin_object();
        out.key("name");
        out.string(name);
        out.key("type");
        out.string("int");
        out.key("default");
        out.integer(0);
        out.key("range");
        out.begin_array();
        out.integer(lo);
        out.integer(hi);
        out.end_array();
        out.end_object();
    }
    out.end_array();
    out.key("column_rules");
    write_rules(out, column_rules());
    out.end_object();
    return out.text();
}

} // namespace ccf::schema
