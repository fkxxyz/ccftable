#include "schema/declaration.hpp"

#include <unordered_map>

#include "schema/schema.hpp"

namespace ccf::schema
{

namespace
{

std::string quoted(std::string_view name)
{
    return "'" + std::string(name) + "'";
}

// "a, b or c"
std::string join_or(const std::vector<std::string> &items)
{
    std::string out;
    for (size_t i = 0; i < items.size(); i++)
        out += (i == 0 ? "" : i + 1 == items.size() ? " or " : ", ") + items[i];
    return out;
}

} // namespace

bool valid_utf8(std::string_view text)
{
    const auto *p = reinterpret_cast<const uint8_t *>(text.data());
    const size_t n = text.size();
    for (size_t i = 0; i < n;)
    {
        const uint8_t b = p[i];
        size_t extra = 0;
        uint32_t code = 0;
        uint32_t least = 0;
        if (b < 0x80)
        {
            i++;
            continue;
        }
        if (b >= 0xC2 && b <= 0xDF)
            extra = 1, code = b & 0x1F, least = 0x80;
        else if (b >= 0xE0 && b <= 0xEF)
            extra = 2, code = b & 0x0F, least = 0x800;
        else if (b >= 0xF0 && b <= 0xF4)
            extra = 3, code = b & 0x07, least = 0x10000;
        else
            return false;
        if (i + extra >= n)
            return false;
        for (size_t k = 1; k <= extra; k++)
        {
            if ((p[i + k] & 0xC0) != 0x80)
                return false;
            code = code << 6 | (p[i + k] & 0x3F);
        }
        if (code < least || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
            return false;
        i += extra + 1;
    }
    return true;
}

std::string describe_accepted(const Param &param)
{
    std::vector<std::string> items;
    switch (param.type)
    {
    case Type::Flag:
        return "0 or 1";
    case Type::Int:
        for (const Interval &r : param.ranges)
        {
            std::string item = r.lo == r.hi ? std::to_string(r.lo) : std::to_string(r.lo) + ".." + std::to_string(r.hi);
            if (param.alias && r.lo == r.hi && r.lo == param.alias->value)
                item += std::string(" (") + param.alias->name + ")";
            items.push_back(item);
        }
        return items.empty() ? "any integer" : join_or(items);
    case Type::Text:
        for (const char *choice : param.choices)
            items.push_back(quoted(choice));
        return items.empty() ? "a name of 1 to 255 bytes" : join_or(items);
    case Type::Column:
        return "the name of a column";
    }
    return "";
}

void validate(const Instance &instance, const std::string &where)
{
    const Word &word = *instance.word;
    for (size_t i = 0; i < word.params.size(); i++)
    {
        const Param &param = word.params[i];
        const Value &value = instance.values[i];
        const std::string at = where + ": parameter " + quoted(param.name);
        if (!value.set)
        {
            if (param.required)
                refuse(Kind::Format, at + " is required");
            continue;
        }
        switch (param.type)
        {
        case Type::Flag:
            if (value.i != 0 && value.i != 1)
                refuse(Kind::Format, at + " is " + std::to_string(value.i) + ", outside 0 or 1");
            break;
        case Type::Int:
        {
            bool inside = param.ranges.empty();
            for (const Interval &r : param.ranges)
                inside = inside || (value.i >= r.lo && value.i <= r.hi);
            if (!inside)
                refuse(Kind::Format, at + " is " + std::to_string(value.i) + ", outside " + describe_accepted(param));
            break;
        }
        case Type::Text:
        case Type::Column:
        {
            if (value.s.empty() || value.s.size() > 255)
                refuse(Kind::Format, at + " is a text of " + std::to_string(value.s.size()) + " bytes, outside 1..255");
            if (!valid_utf8(value.s))
                refuse(Kind::Format, at + " is not UTF-8");
            bool inside = param.choices.empty();
            for (const char *choice : param.choices)
                inside = inside || value.s == choice;
            if (!inside)
                refuse(Kind::Format, at + " is " + quoted(value.s) + ", outside " + describe_accepted(param));
            break;
        }
        }
    }
}

// --- table to words -------------------------------------------------------------------------------------------

namespace
{

// The word of `slot` that the column or feature holds, with its parameters stated.
Instance emit_word(Slot slot, const View &view, const std::string &where)
{
    for (const Word &word : words())
    {
        if (word.slot != slot)
            continue;
        Instance instance = make_instance(word);
        if (word.emit(view, instance))
        {
            fill_defaults(instance);
            return instance;
        }
    }
    refuse(Kind::Schema, where + " holds no " + slot_name(slot) + " word");
}

} // namespace

Declaration describe(const Table &table)
{
    const int64_t count = static_cast<int64_t>(table.columns.size());
    Declaration d;
    d.index = table.index_column;
    for (int64_t c = 0; c < count; c++)
    {
        const Column &column = table.columns[static_cast<size_t>(c)];
        const std::string where = "column " + quoted(column.name);
        auto name_of = [&](int64_t index, const char *what) -> const std::string &
        {
            if (index < 0 || index >= count)
                refuse(Kind::Schema, where + ": rule 1: " + what + " names column " + std::to_string(index) +
                                         ", and the table has " + std::to_string(count));
            return table.columns[static_cast<size_t>(index)].name;
        };
        ColumnDecl decl;
        decl.name = column.name;
        for (size_t s = 0; s < COLUMN_SLOTS; s++)
        {
            Instance instance = emit_word(static_cast<Slot>(s), View{column, nullptr}, where);
            for (size_t i = 0; i < instance.values.size(); i++)
                if (instance.word->params[i].type == Type::Column && instance.values[i].set)
                    instance.values[i].s = name_of(instance.values[i].i, instance.word->params[i].name);
            decl.slots[s] = std::move(instance);
        }
        for (const Feature &feature : column.features)
        {
            FeatureDecl f;
            f.word = emit_word(Slot::Feature, View{column, &feature}, where);
            f.source_index = feature.source;
            const std::string &source = name_of(feature.source, "a feature's source");
            f.source = feature.source == c ? std::string() : source;
            f.offset = feature.offset;
            f.lag = feature.lag;
            decl.features.push_back(std::move(f));
        }
        d.columns.push_back(std::move(decl));
    }
    return d;
}

// --- words to table -------------------------------------------------------------------------------------------

void resolve(Declaration &d)
{
    std::unordered_map<std::string, int> by_name;
    for (size_t c = 0; c < d.columns.size(); c++)
        by_name.emplace(d.columns[c].name, static_cast<int>(c));
    auto find = [&](const std::string &name, const std::string &where) -> int
    {
        const auto it = by_name.find(name);
        if (it == by_name.end())
            refuse(Kind::Schema, where + ": rule 1: " + quoted(name) + " is not the name of a column");
        return it->second;
    };
    for (size_t c = 0; c < d.columns.size(); c++)
    {
        ColumnDecl &column = d.columns[c];
        const std::string where = "column " + quoted(column.name);
        for (Instance &instance : column.slots)
            for (size_t i = 0; i < instance.values.size(); i++)
            {
                const Param &param = instance.word->params[i];
                if (param.type == Type::Column && instance.values[i].set)
                    instance.values[i].i = find(instance.values[i].s, where + ", " + instance.word->name + " " + param.name);
            }
        for (FeatureDecl &feature : column.features)
            feature.source_index =
                feature.source.empty() ? static_cast<int>(c) : find(feature.source, where + ", a feature's source");
    }
}

namespace
{

void derive(Table &t)
{
    const size_t n = t.columns.size();
    t.retain.assign(n, false);
    t.anchored.assign(n, false);
    for (size_t c = 0; c < n; c++)
    {
        Column &column = t.columns[c];
        uint32_t contexts = 1;
        for (const Feature &feature : column.features)
            contexts *= feature.radix;
        column.contexts = contexts;
        // A feature's digit is shifted by the product of the radices declared after it, so a context is a sum.
        uint32_t shift = 1;
        for (size_t f = column.features.size(); f-- > 0;)
        {
            column.shift_of[f] = shift;
            shift *= column.features[f].radix;
        }
        column.external_features = false;
        for (const Feature &feature : column.features)
            if (feature.source != c)
            {
                column.external_features = true;
                t.retain[feature.source] = true;
            }
        // An anchored column adds to its anchor's finished values, so the anchor survives the chunk whole.
        auto anchor_on = [&](int32_t index)
        {
            t.retain[static_cast<size_t>(index)] = true;
            t.anchored[static_cast<size_t>(index)] = true;
        };
        if (column.book != NO_ANCHOR)
            anchor_on(column.book);
        else if (column.form == FORM_ANCHORED)
        {
            if (column.anchor != static_cast<int32_t>(c))
                anchor_on(column.anchor);
            if (column.anchor_kind != ANCHOR_VALUE && column.anchor_other != static_cast<int32_t>(c))
                anchor_on(column.anchor_other);
        }
    }
}

} // namespace

Table to_table(const Declaration &d)
{
    Table t;
    t.index_column = static_cast<uint8_t>(d.index);
    t.columns.resize(d.columns.size());
    for (size_t c = 0; c < d.columns.size(); c++)
    {
        const ColumnDecl &decl = d.columns[c];
        Column &column = t.columns[c];
        column.name = decl.name;
        for (const Instance &instance : decl.slots)
            instance.word->apply(instance, Target{column, nullptr});
        for (const FeatureDecl &f : decl.features)
        {
            Feature feature;
            f.word.word->apply(f.word, Target{column, &feature});
            feature.source = static_cast<uint8_t>(f.source_index);
            feature.offset = f.offset;
            feature.lag = f.lag;
            column.features.push_back(feature);
        }
    }
    derive(t);
    return t;
}

Table build(Declaration &d, uint32_t chunk_rows)
{
    resolve(d);
    check_declaration(d, chunk_rows);
    return to_table(d);
}

void check(const Table &table, uint32_t chunk_rows)
{
    check_declaration(describe(table), chunk_rows);
}

} // namespace ccf::schema
