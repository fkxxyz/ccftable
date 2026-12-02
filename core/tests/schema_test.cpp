// Tests of the schema layer. Self-checking: exit 0 when everything holds, one line per failure otherwise.
//
// 1. every declaration of spec/conformance parses, writes back to the same bytes and round-trips through JSON;
// 2. the vocabulary table drives the cases: every parameter's range edges, and every rule refused by some combination
//    of the words' own parameter edges and accepted by others;
// 3. the negative cases of tools/second_reader/mutations_container.py that concern the declaration;
// 4. hostile input: truncations, flips and random bytes of wire and JSON never do worse than throw `ccf::Error`.

#include <zstd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <set>

#include "schema/declaration.hpp"
#include "schema/json.hpp"
#include "schema/schema.hpp"

using namespace ccf;
using namespace ccf::schema;
using Bytes = std::vector<uint8_t>;

namespace
{

int failures = 0;

void fail(const std::string &message)
{
    std::printf("FAIL %s\n", message.c_str());
    failures++;
}

void expect(bool ok, const std::string &message)
{
    if (!ok)
        fail(message);
}

// --- a permissive tree of a declaration's bytes: nothing is validated, so a case can say what the grammar refuses ---

struct RParam
{
    std::string name;
    bool text = false;
    int64_t i = 0;
    std::string s;
};

struct RWord
{
    std::string name;
    std::vector<RParam> p;

    RWord &i(const std::string &n, int64_t v)
    {
        erase(n);
        p.push_back({n, false, v, ""});
        return *this;
    }
    RWord &s(const std::string &n, const std::string &v)
    {
        erase(n);
        p.push_back({n, true, 0, v});
        return *this;
    }
    RWord &erase(const std::string &n)
    {
        for (size_t k = 0; k < p.size(); k++)
            if (p[k].name == n)
            {
                p.erase(p.begin() + static_cast<long>(k));
                break;
            }
        return *this;
    }
};

RWord W(const std::string &name)
{
    RWord w;
    w.name = name;
    return w;
}

struct RFeature
{
    RWord w;
    std::string source;
    uint8_t offset = 0;
    int8_t lag = 0;
};

struct RColumn
{
    std::string name;
    RWord slot[3];
    std::vector<RFeature> features;
};

struct RDecl
{
    uint8_t index = 255;
    std::vector<RColumn> cols;
};

struct Reader
{
    const Bytes &b;
    size_t pos = 0;
    uint8_t u8() { return b.at(pos++); }
    std::string text()
    {
        const size_t n = u8();
        std::string s(b.begin() + static_cast<long>(pos), b.begin() + static_cast<long>(pos + n));
        pos += n;
        return s;
    }
    RWord word(std::string name, size_t count)
    {
        RWord w = W(name);
        for (size_t k = 0; k < count; k++)
        {
            RParam p;
            p.name = text();
            p.text = u8() == 1;
            if (p.text)
                p.s = text();
            else
            {
                std::memcpy(&p.i, &b.at(pos), 8);
                pos += 8;
            }
            w.p.push_back(p);
        }
        return w;
    }
};

RDecl raw_parse(const Bytes &b)
{
    Reader r{b};
    RDecl d;
    const size_t n = r.u8();
    d.index = r.u8();
    for (size_t c = 0; c < n; c++)
    {
        RColumn col;
        col.name = r.text();
        for (RWord &w : col.slot)
        {
            std::string name = r.text();
            w = r.word(name, r.u8());
        }
        const size_t features = r.u8();
        for (size_t f = 0; f < features; f++)
        {
            RFeature feature;
            const std::string name = r.text();
            feature.source = r.text();
            feature.offset = r.u8();
            feature.lag = static_cast<int8_t>(r.u8());
            feature.w = r.word(name, r.u8());
            col.features.push_back(feature);
        }
        d.cols.push_back(col);
    }
    return d;
}

enum Mode
{
    CANONICAL,
    REORDER,  // parameters in descending order
    DEFAULTS, // every default stated
};

void put_text(Bytes &out, const std::string &s)
{
    out.push_back(static_cast<uint8_t>(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}

void put_word(Bytes &out, Slot slot, RWord w, Mode mode, bool name_first = true)
{
    if (const Word *word = find_word(slot, w.name))
    {
        std::vector<RParam> kept;
        for (const Param &param : word->params)
        {
            const RParam *stated = nullptr;
            for (const RParam &p : w.p)
                if (p.name == param.name)
                    stated = &p;
            const bool is_default = stated && ((param.default_int && !stated->text && stated->i == *param.default_int) ||
                                               (param.default_text && stated->text && stated->s == param.default_text));
            if (stated && !(is_default && mode != DEFAULTS))
                kept.push_back(*stated);
            else if (!stated && mode == DEFAULTS && param.default_int)
                kept.push_back({param.name, false, *param.default_int, ""});
            else if (!stated && mode == DEFAULTS && param.default_text)
                kept.push_back({param.name, true, 0, param.default_text});
        }
        for (const RParam &p : w.p) // parameters the table does not know stay, to be refused
        {
            bool known = false;
            for (const Param &param : word->params)
                known = known || p.name == param.name;
            if (!known)
                kept.push_back(p);
        }
        w.p = kept;
    }
    std::sort(w.p.begin(), w.p.end(), [&](const RParam &a, const RParam &b) { return a.name < b.name; });
    if (mode == REORDER)
        std::reverse(w.p.begin(), w.p.end());
    if (name_first)
        put_text(out, w.name);
    out.push_back(static_cast<uint8_t>(w.p.size()));
    for (const RParam &p : w.p)
    {
        put_text(out, p.name);
        out.push_back(p.text ? 1 : 0);
        if (p.text)
            put_text(out, p.s);
        else
            out.insert(out.end(), reinterpret_cast<const uint8_t *>(&p.i), reinterpret_cast<const uint8_t *>(&p.i) + 8);
    }
}

Bytes raw_serialize(const RDecl &d, Mode mode = CANONICAL)
{
    Bytes out;
    out.push_back(static_cast<uint8_t>(d.cols.size()));
    out.push_back(d.index);
    for (const RColumn &c : d.cols)
    {
        put_text(out, c.name);
        for (size_t s = 0; s < 3; s++)
            put_word(out, static_cast<Slot>(s), c.slot[s], mode);
        out.push_back(static_cast<uint8_t>(c.features.size()));
        for (const RFeature &f : c.features)
        {
            put_text(out, f.w.name);
            put_text(out, f.source);
            out.push_back(f.offset);
            out.push_back(static_cast<uint8_t>(f.lag));
            put_word(out, Slot::Feature, f.w, mode, false);
        }
    }
    return out;
}

// --- running a declaration --------------------------------------------------------------------------------------

struct Outcome
{
    std::string kind; // ok, format, schema, data, argument, CRASH
    std::string message;
};

bool same(const Feature &a, const Feature &b)
{
    return a.transform == b.transform && a.source == b.source && a.offset == b.offset && a.lag == b.lag &&
           a.radix == b.radix && a.divisor == b.divisor;
}

bool same(const Table &a, const Table &b)
{
    if (a.index_column != b.index_column || a.retain != b.retain || a.anchored != b.anchored ||
        a.columns.size() != b.columns.size())
        return false;
    for (size_t c = 0; c < a.columns.size(); c++)
    {
        const Column &x = a.columns[c];
        const Column &y = b.columns[c];
        if (x.name != y.name || x.form != y.form || x.zigzag != y.zigzag || x.anchor != y.anchor ||
            x.anchor_other != y.anchor_other || x.book != y.book || x.book_recent != y.book_recent ||
            x.anchor_kind != y.anchor_kind || x.anchor_lag != y.anchor_lag || x.anchor_subtract != y.anchor_subtract ||
            x.width != y.width || x.anchor_bias != y.anchor_bias || x.step_scale != y.step_scale ||
            x.grid != y.grid || x.bit_pattern != y.bit_pattern || x.instant_unit != y.instant_unit ||
            x.ordinal != y.ordinal || x.coder != y.coder || x.group != y.group || x.token != y.token ||
            x.mantissa != y.mantissa || x.state_bits != y.state_bits || x.contexts != y.contexts ||
            x.external_features != y.external_features || x.features.size() != y.features.size())
            return false;
        for (size_t f = 0; f < x.features.size(); f++)
            if (!same(x.features[f], y.features[f]) || x.shift_of[f] != y.shift_of[f])
                return false;
    }
    return true;
}

const char *kind_name(Kind k)
{
    switch (k)
    {
    case Kind::Format:
        return "format";
    case Kind::Schema:
        return "schema";
    case Kind::Data:
        return "data";
    case Kind::Argument:
        return "argument";
    }
    return "?";
}

// Runs `parse` and, when it accepts, checks the declaration is its own canonical bytes and round-trips through JSON.
template <class F> Outcome run(const std::string &label, const Bytes *canonical, F parse)
{
    try
    {
        const Table t = parse();
        if (canonical)
            expect(write_wire(t) == *canonical, label + ": write_wire differs from the bytes it parsed");
        const Table u = from_json(to_json(t));
        expect(same(t, u), label + ": JSON round trip changed the table");
        expect(write_wire(u) == write_wire(t), label + ": JSON round trip changed the bytes");
        check(t, 0);
        return {"ok", ""};
    }
    catch (const Error &e)
    {
        return {kind_name(e.kind), e.what()};
    }
    catch (const std::exception &e)
    {
        return {"CRASH", e.what()};
    }
}

Outcome run_wire(const std::string &label, const Bytes &b, uint32_t columns, uint32_t chunk_rows)
{
    return run(label, &b, [&] { return parse_wire(b.data(), b.size(), columns, chunk_rows); });
}

// --- the corpus ---------------------------------------------------------------------------------------------------

struct Case
{
    std::string name;
    Bytes decl;
    uint32_t columns;
    uint32_t chunk_rows;
};

Bytes read_file(const std::filesystem::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}

uint32_t u32_at(const Bytes &b, size_t at)
{
    uint32_t v;
    std::memcpy(&v, &b.at(at), 4);
    return v;
}

// The declaration blob of a file: a minimal reader of the header and the first blob of the section.
Case load_case(const std::filesystem::path &path)
{
    const Bytes file = read_file(path);
    Case c;
    c.name = path.stem().string();
    c.chunk_rows = u32_at(file, 16);
    c.columns = u32_at(file, 24);
    const uint32_t length = u32_at(file, 48);
    const unsigned long long size = ZSTD_getFrameContentSize(file.data() + 52, length);
    expect(size != ZSTD_CONTENTSIZE_UNKNOWN && size != ZSTD_CONTENTSIZE_ERROR, c.name + ": declaration size");
    c.decl.resize(size);
    expect(ZSTD_decompress(c.decl.data(), c.decl.size(), file.data() + 52, length) == size, c.name + ": zstd");
    return c;
}

std::vector<Case> corpus;

const Case &named(const char *name)
{
    for (const Case &c : corpus)
        if (c.name == name)
            return c;
    fail(std::string("no corpus case ") + name);
    return corpus.front();
}

void test_corpus()
{
    for (const auto &entry : std::filesystem::directory_iterator("spec/conformance"))
        if (entry.path().extension() == ".ccf")
            corpus.push_back(load_case(entry.path()));
    std::sort(corpus.begin(), corpus.end(), [](const Case &a, const Case &b) { return a.name < b.name; });
    expect(corpus.size() >= 17, "the corpus has " + std::to_string(corpus.size()) + " cases");
    for (const Case &c : corpus)
    {
        const Outcome o = run_wire(c.name, c.decl, c.columns, c.chunk_rows);
        expect(o.kind == "ok", c.name + ": " + o.kind + ": " + o.message);
        // the second writer (raw_serialize) agrees with the first
        expect(raw_serialize(raw_parse(c.decl)) == c.decl, c.name + ": the test's own serializer differs");
    }
}

// --- the vocabulary vs the table ----------------------------------------------------------------------------------

// Scaffold: t (instant, index), k (int), x (the column under test), z (int, declared after x).
struct XColumn
{
    RWord slot[3] = {W("int").i("bytes", 8).i("signed", 1), W("none"), W("planes")};
    std::vector<RFeature> features;
};

constexpr uint32_t SCAFFOLD_CHUNK_ROWS = 512;

RDecl scaffold(const XColumn &x, int index = 0)
{
    RDecl d;
    d.index = static_cast<uint8_t>(index);
    auto plain = [](const char *name)
    {
        RColumn c;
        c.name = name;
        c.slot[0] = W("int").i("bytes", 8).i("signed", 1);
        c.slot[1] = W("none");
        c.slot[2] = W("planes");
        return c;
    };
    RColumn t = plain("t");
    t.slot[0] = W("instant").s("unit", "ms");
    RColumn xc = plain("x");
    for (size_t s = 0; s < 3; s++)
        xc.slot[s] = x.slot[s];
    xc.features = x.features;
    d.cols = {t, plain("k"), xc, plain("z")};
    return d;
}

Outcome run_decl(const std::string &label, const RDecl &d, Mode mode = CANONICAL)
{
    const Bytes b = raw_serialize(d, mode);
    return run_wire(label, b, static_cast<uint32_t>(d.cols.size()), SCAFFOLD_CHUNK_ROWS);
}

// The values a parameter takes at its edges, and some outside them.
std::vector<RParam> inside(const Param &p)
{
    std::vector<RParam> out;
    auto num = [&](int64_t v) { out.push_back({p.name, false, v, ""}); };
    auto txt = [&](const std::string &v) { out.push_back({p.name, true, 0, v}); };
    switch (p.type)
    {
    case Type::Flag:
        num(0), num(1);
        break;
    case Type::Int:
        if (p.ranges.empty())
            for (const int64_t v : {INT64_MIN, int64_t{-1}, int64_t{0}, int64_t{1}, int64_t{7}, INT64_MAX})
                num(v);
        for (const Interval &r : p.ranges)
        {
            num(r.lo);
            if (r.hi != r.lo)
                num(r.hi);
        }
        break;
    case Type::Text:
        for (const char *choice : p.choices)
            txt(choice);
        break;
    case Type::Column:
        for (const char *name : {"k", "x", "z"})
            txt(name);
        break;
    }
    return out;
}

std::vector<RParam> outside(const Param &p)
{
    std::vector<RParam> out;
    auto in_range = [&](int64_t v)
    {
        for (const Interval &r : p.ranges)
            if (v >= r.lo && v <= r.hi)
                return true;
        return false;
    };
    switch (p.type)
    {
    case Type::Flag:
        out.push_back({p.name, false, -1, ""});
        out.push_back({p.name, false, 2, ""});
        break;
    case Type::Int:
        for (const Interval &r : p.ranges)
        {
            if (r.lo > INT64_MIN && !in_range(r.lo - 1))
                out.push_back({p.name, false, r.lo - 1, ""});
            if (r.hi < INT64_MAX && !in_range(r.hi + 1))
                out.push_back({p.name, false, r.hi + 1, ""});
        }
        break;
    case Type::Text:
        if (!p.choices.empty())
            out.push_back({p.name, true, 0, "zz"});
        out.push_back({p.name, true, 0, ""});
        break;
    case Type::Column:
        out.push_back({p.name, true, 0, ""});
        break;
    }
    return out;
}

void set_param(RWord &w, const RParam &p)
{
    w.erase(p.name);
    w.p.push_back(p);
}

// The word with its required parameters at their first inside values.
RWord typical(const Word &word)
{
    RWord w = W(word.name);
    for (const Param &param : word.params)
        if (param.required)
            set_param(w, inside(param).front());
    return w;
}

// Typical, then each parameter at each inside value, and with `pairs` every two parameters together.
std::vector<RWord> variants(const Word &word, bool pairs)
{
    std::vector<RWord> out = {typical(word)};
    for (size_t a = 0; a < word.params.size(); a++)
        for (const RParam &va : inside(word.params[a]))
        {
            RWord one = typical(word);
            set_param(one, va);
            out.push_back(one);
            if (!pairs)
                continue;
            for (size_t b = a + 1; b < word.params.size(); b++)
                for (const RParam &vb : inside(word.params[b]))
                {
                    RWord two = one;
                    set_param(two, vb);
                    out.push_back(two);
                }
        }
    return out;
}

RWord anchor(const RColumn &c, const std::string &of, const std::string &kind = "value", int lag = 1, int64_t bias = 0,
             int64_t scale = 1)
{
    return W("anchor").s("of", of).s("kind", kind).i("lag", lag).i("sign", 1).i("bias", bias).i("scale", scale);
}

RFeature feature(const char *word, int64_t radix, const char *source, int lag = 0, int offset = 0)
{
    RFeature f;
    f.w = W(word);
    if (radix)
        f.w.i("radix", radix);
    f.source = source;
    f.lag = static_cast<int8_t>(lag);
    f.offset = static_cast<uint8_t>(offset);
    return f;
}

void test_parameters()
{
    size_t accepted = 0, edges = 0;
    for (const Word &word : words())
    {
        if (word.slot == Slot::Feature)
            continue;
        const size_t s = static_cast<size_t>(word.slot);
        for (size_t a = 0; a < word.params.size(); a++)
        {
            const Param &param = word.params[a];
            const std::string at = std::string(slot_name(word.slot)) + " " + word.name + " " + param.name;
            size_t ok = 0;
            for (const RParam &v : inside(param))
            {
                XColumn x;
                x.slot[s] = typical(word);
                set_param(x.slot[s], v);
                const Outcome o = run_decl(at + " inside", scaffold(x));
                edges++;
                expect(o.kind == "ok" || o.kind == "schema", at + " = " + (v.text ? v.s : std::to_string(v.i)) +
                                                                " is inside its range but the outcome is " + o.kind +
                                                                ": " + o.message);
                // a value no context accepts (mantissa 8: rule D2) is fine; the others need a context
                ok += o.kind == "ok";
            }
            accepted += ok;
            for (const RParam &v : outside(param))
            {
                XColumn x;
                x.slot[s] = typical(word);
                set_param(x.slot[s], v);
                const Outcome o = run_decl(at + " outside", scaffold(x));
                edges++;
                expect(o.kind == "format", at + " = " + (v.text ? v.s : std::to_string(v.i)) +
                                               " is outside its range and the outcome is " + o.kind);
                // Column names resolve before the rule check, so an empty name is the format error here
            }
            // a required parameter missing, and a parameter of the other wire type
            if (param.required)
            {
                XColumn x;
                x.slot[s] = typical(word);
                x.slot[s].erase(param.name);
                expect(run_decl(at + " missing", scaffold(x)).kind == "format", at + " missing is not a format error");
            }
            XColumn x;
            x.slot[s] = typical(word);
            RParam wrong = inside(param).front();
            wrong.text = !wrong.text;
            wrong.s = "1";
            set_param(x.slot[s], wrong);
            expect(run_decl(at + " type", scaffold(x)).kind == "format", at + " of the wrong wire type is not a format error");
        }
        XColumn x;
        x.slot[s] = typical(word);
        x.slot[s].s("no-such-parameter", "v");
        expect(run_decl(std::string(word.name) + " unknown parameter", scaffold(x)).kind == "format", std::string(word.name) + ": unknown parameter");
    }
    std::printf("parameters: %zu edge cases, %zu accepted inside values\n", edges, accepted);
}

// Which rules some combination of the words' own parameter edges refuses, and the words some combination accepts.
void test_rules()
{
    std::set<std::string> refused;
    std::set<std::string> accepted_words;
    size_t total = 0;
    auto note = [&](const std::string &label, const Outcome &o, const XColumn &x)
    {
        total++;
        expect(o.kind == "ok" || o.kind == "schema" || o.kind == "format", label + ": " + o.kind + " " + o.message);
        if (o.kind == "schema")
            refused.insert(o.message);
        if (o.kind == "ok")
        {
            for (const RWord &w : x.slot)
                accepted_words.insert(w.name);
            for (const RFeature &f : x.features)
                accepted_words.insert(f.w.name);
        }
    };
    // 1. every word with pairs of its own parameters, the other slots plain
    for (const Word &word : words())
    {
        if (word.slot == Slot::Feature)
            continue;
        for (const RWord &v : variants(word, true))
        {
            XColumn x;
            x.slot[static_cast<size_t>(word.slot)] = v;
            note("own " + std::string(word.name), run_decl("own " + std::string(word.name), scaffold(x)), x);
        }
    }
    // 2. every combination of one parameter varied in each of the three slots
    std::vector<RWord> by_slot[3];
    for (const Word &word : words())
        if (word.slot != Slot::Feature)
            for (const RWord &v : variants(word, false))
                by_slot[static_cast<size_t>(word.slot)].push_back(v);
    for (const RWord &v : by_slot[0])
        for (const RWord &p : by_slot[1])
            for (const RWord &c : by_slot[2])
            {
                XColumn x;
                x.slot[0] = v, x.slot[1] = p, x.slot[2] = c;
                note("cross", run_decl("cross", scaffold(x)), x);
            }
    // 3. the index column
    for (const RWord &v : by_slot[0])
    {
        XColumn x;
        x.slot[0] = v;
        note("index", run_decl("index", scaffold(x, 2)), x);
    }
    // 4. a feature on a modelled column: each reading, its parameters, its source and its position
    for (const Word &word : words())
    {
        if (word.slot != Slot::Feature)
            continue;
        for (const RWord &v : variants(word, true))
            for (const char *source : {"", "k", "z"})
                for (const int lag : {-2, 0, 1, 2})
                    for (const int offset : {0, 8})
                    {
                        XColumn x;
                        x.slot[2] = W("tans.size-class").i("mantissa", 1);
                        x.features = {RFeature{v, source, static_cast<uint8_t>(offset), static_cast<int8_t>(lag)}};
                        note("feature " + std::string(word.name), run_decl("feature " + std::string(word.name), scaffold(x)), x);
                    }
    }
    // 5. a feature on a planes column
    {
        XColumn x;
        x.features = {feature("value", 2, "k")};
        note("planes feature", run_decl("planes feature", scaffold(x)), x);
    }
    // 6. contexts: 256 * 256 * 2 is over the limit, 256 * 256 is not, and nine features are too many
    auto features = [](std::initializer_list<int> radices)
    {
        XColumn x;
        x.slot[2] = W("tans.size-class").i("mantissa", 1);
        for (const int r : radices)
            x.features.push_back(RFeature{W("value").i("radix", r), "k", 0, 0});
        return x;
    };
    const XColumn over = features({256, 256, 2});
    note("contexts", run_decl("contexts over", scaffold(over)), over);
    const XColumn exact = features({256, 256});
    expect(run_decl("contexts exact", scaffold(exact)).kind == "ok", "256 * 256 contexts are within the limit");
    const XColumn many = features({2, 2, 2, 2, 2, 2, 2, 2, 2});
    expect(run_decl("nine features", scaffold(many)).kind == "format", "nine features are refused as format");
    // the cell budget: five modelled columns of 65,536 contexts at 2^10 states are 2^28 + 2^26 cells
    {
        RDecl d = scaffold(exact);
        for (int k = 0; k < 4; k++)
        {
            RColumn extra = d.cols[2];
            extra.name = "x" + std::to_string(k);
            d.cols.push_back(extra);
        }
        const Outcome o = run_decl("cells", d);
        expect(o.kind == "format" && o.message.find("cells") != std::string::npos, "the cell budget: " + o.kind + " " + o.message);
        d.cols.pop_back();
        d.cols.pop_back();
        expect(run_decl("cells within", d).kind == "ok", "four columns of 2^26 cells are within the budget");
    }

    // every rule of the table is refused by some case, and every word accepted by some case
    auto rule_seen = [&](const Rule &rule, const std::string &owner)
    {
        for (const std::string &message : refused)
            if (message.find(rule.text) != std::string::npos)
                return;
        fail("no case refuses the rule \"" + std::string(rule.text) + "\" of " + owner);
    };
    for (const Word &word : words())
    {
        for (const Rule &rule : word.rules)
            rule_seen(rule, word.name);
        expect(accepted_words.count(word.name) > 0, "no case accepts the word " + std::string(word.name));
    }
    for (const Rule &rule : column_rules())
        rule_seen(rule, "the table");
    std::printf("rules: %zu declarations, %zu distinct refusals\n", total, refused.size());
}

// --- the cases of mutations_container.py that concern the declaration -----------------------------------------------

struct Mutation
{
    const char *name;
    const char *file;
    std::function<void(RDecl &)> change;
    const char *expect; // ok, format, schema
    const char *note;   // where the reader script and the spec differ
};

void test_mutations()
{
    auto name = [](RDecl &d, size_t c) -> const std::string & { return d.cols[c].name; };
    const Mutation table[] = {
        {"1 duplicate column name", "anchors", [](RDecl &d) { d.cols[2].name = "low"; }, "schema", ""},
        {"1 anchor of names no column", "anchors", [&](RDecl &d) { d.cols[5].slot[1] = anchor(d.cols[5], "nosuch"); }, "schema", ""},
        {"1 anchor other names no column", "anchors", [&](RDecl &d) { d.cols[9].slot[1] = anchor(d.cols[9], "low", "max", 0).s("other", "nosuch"); }, "schema", ""},
        {"2 anchor of a later column", "anchors", [&](RDecl &d) { d.cols[3].slot[1] = anchor(d.cols[3], "p_bias_scale"); }, "schema", ""},
        {"2 anchor other a later column", "anchors", [&](RDecl &d) { d.cols[9].slot[1] = anchor(d.cols[9], "low", "max", 0).s("other", "p_min_sub"); }, "schema", ""},
        {"2 anchor of self, lag 0", "anchors", [&](RDecl &d) { d.cols[5].slot[1] = anchor(d.cols[5], name(d, 5), "value", 0); }, "schema", ""},
        {"2 anchor of self, kind max", "anchors", [&](RDecl &d) { d.cols[5].slot[1] = anchor(d.cols[5], name(d, 5), "max").s("other", "low"); }, "schema", ""},
        {"2 anchor of self, kind value lag 1 (allowed)", "anchors", [&](RDecl &d) { d.cols[3].slot[1] = anchor(d.cols[3], name(d, 3)); }, "ok", ""},
        {"2 anchor other == self", "anchors", [&](RDecl &d) { d.cols[9].slot[1] = anchor(d.cols[9], "low", "max", 0).s("other", name(d, 9)); }, "schema", ""},
        {"3 feature source names no column (p_self is not in this table)", "tans-size-class", [](RDecl &d) { d.cols[3].features.push_back(feature("value", 2, "p_self")); }, "schema", ""},
        {"3 feature source is a later column", "tans-size-class", [](RDecl &d) { d.cols[1].slot[2] = W("tans.size-class").i("mantissa", 1); d.cols[1].features = {feature("value", 2, "x")}; }, "schema", ""},
        {"3 feature source = own name", "tans-size-class", [](RDecl &d) { d.cols[3].features = {feature("value", 2, "x", 1)}; }, "format", "non-canonical here, a model mismatch (M6) in the reader script"},
        {"3 feature source names no column (zz)", "tans-size-class", [](RDecl &d) { d.cols[3].features = {feature("value", 2, "zz")}; }, "schema", ""},
        {"3 same() on own column (empty source)", "tans-size-class", [](RDecl &d) { d.cols[3].features = {feature("same", 0, "")}; }, "schema", ""},
        {"3 same() on own column (named source)", "tans-size-class", [](RDecl &d) { d.cols[3].features = {feature("same", 0, "x")}; }, "schema", ""},
        {"4 lag 0 with bias", "anchors", [&](RDecl &d) { d.cols[8].slot[1] = anchor(d.cols[8], "low", "value", 0, 5); }, "schema", ""},
        {"4 lag 0 with scale", "anchors", [&](RDecl &d) { d.cols[8].slot[1] = anchor(d.cols[8], "low", "value", 0, 0, 2); }, "schema", ""},
        {"5 index column is int", "anchors", [](RDecl &d) { d.index = 1; }, "schema", ""},
        {"5 index column number out of range", "anchors", [](RDecl &d) { d.index = 77; }, "format", "spec/format.md Errors lists it under format; the reader script says schema"},
        {"5/6 bits as index column", "bits", [](RDecl &d) { d.index = 1; }, "schema", ""},
        {"6 bits anchor with scale 3", "bits", [&](RDecl &d) { d.cols[2].slot[1] = anchor(d.cols[2], "x", "value", 1, 0, 3); }, "schema", ""},
        {"6 bits with tans", "bits", [](RDecl &d) { d.cols[1].slot[2] = W("tans.size-class").i("mantissa", 2); }, "schema", ""},
        {"7 grid 255 with tans", "tans-size-class", [](RDecl &d) { d.cols[3].slot[0] = W("int").i("bytes", 8).i("signed", 1).i("grid", 255); }, "schema", ""},
        {"8 planes with a feature", "tans-size-class", [](RDecl &d) { d.cols[1].features = {feature("value", 2, "t")}; }, "schema", ""},
        {"9 book with planes", "tans-book", [](RDecl &d) { d.cols[3].slot[2] = W("planes").i("zigzag", 1); }, "schema", ""},
        {"9 book with tans.direct", "tans-book", [](RDecl &d) { d.cols[3].slot[2] = W("tans.direct").i("group", 1); }, "schema", ""},
        {"9 book of self", "tans-book", [](RDecl &d) { d.cols[3].slot[1] = W("book").s("of", "x").i("recent", 2); }, "schema", ""},
        {"9 book of unknown column", "tans-book", [](RDecl &d) { d.cols[3].slot[1] = W("book").s("of", "nosuch").i("recent", 2); }, "schema", ""},
        {"10 tans.direct with anchor predict", "tans-direct", [&](RDecl &d) { d.cols[3].slot[1] = anchor(d.cols[3], "low"); }, "schema", ""},
        {"10 tans.direct with book predict", "tans-direct", [](RDecl &d) { d.cols[3].slot[1] = W("book").s("of", "low"); }, "schema", ""},
        {"10 tans.direct as index column", "tans-direct", [](RDecl &d) { d.cols[0].slot[2] = W("tans.direct").i("group", 8); }, "ok", "no rule of the spec refuses it; the reader script refuses it as schema"},
        {"11 radices multiply over 65536", "tans-size-class", [](RDecl &d) { d.cols[3].features = {feature("value", 256, "low"), feature("value", 256, "high"), feature("value", 2, "low")}; }, "schema", ""},
        {"11 radices multiply to exactly 65536", "tans-size-class", [](RDecl &d) { d.cols[3].features = {feature("value", 256, "low"), feature("value", 256, "high")}; }, "ok", "the model is too short for it (M7), which is not the declaration's to see"},
        {"11 nine features", "tans-size-class", [](RDecl &d) { d.cols[3].features.assign(9, feature("value", 2, "low")); }, "format", ""},
        {"- int 8 bytes unsigned", "anchors", [](RDecl &d) { d.cols[1].slot[0] = W("int").i("bytes", 8).i("signed", 0); }, "schema", ""},
        {"- int bytes 3", "anchors", [](RDecl &d) { d.cols[1].slot[0] = W("int").i("bytes", 3).i("signed", 1); }, "format", ""},
        {"- int grid 13", "anchors", [](RDecl &d) { d.cols[1].slot[0] = W("int").i("bytes", 8).i("signed", 1).i("grid", 13); }, "format", ""},
        {"- instant unit 'h'", "anchors", [](RDecl &d) { d.cols[0].slot[0] = W("instant").s("unit", "h"); }, "format", ""},
        {"- anchor kind max without other", "anchors", [&](RDecl &d) { d.cols[9].slot[1] = anchor(d.cols[9], "low", "max", 0); }, "schema", ""},
        {"- anchor kind value with other", "anchors", [&](RDecl &d) { d.cols[9].slot[1] = anchor(d.cols[9], "low", "value", 0).s("other", "high"); }, "schema", ""},
        {"- anchor scale 0", "anchors", [&](RDecl &d) { d.cols[5].slot[1] = anchor(d.cols[5], name(d, 5), "value", 1, 0, 0); }, "format", ""},
        {"- anchor sign 0", "anchors", [&](RDecl &d) { d.cols[5].slot[1] = anchor(d.cols[5], name(d, 5)).i("sign", 0); }, "format", ""},
        {"- anchor lag 2", "anchors", [&](RDecl &d) { d.cols[5].slot[1] = anchor(d.cols[5], name(d, 5), "value", 2); }, "format", ""},
        {"- planes zigzag 2", "anchors", [](RDecl &d) { d.cols[1].slot[2] = W("planes").i("zigzag", 2); }, "format", ""},
        {"- tans mantissa 9", "tans-size-class", [](RDecl &d) { d.cols[3].slot[2] = W("tans.size-class").i("mantissa", 9); }, "format", ""},
        {"- tans mantissa 4 (alphabet over 1,024)", "tans-size-class", [](RDecl &d) { d.cols[3].slot[2] = W("tans.size-class").i("mantissa", 4); }, "schema", ""},
        {"- tans state_bits 13", "tans-size-class", [](RDecl &d) { d.cols[3].slot[2] = W("tans.size-class").i("mantissa", 2).i("state_bits", 13); }, "format", ""},
        {"- tans.direct group 9", "tans-direct", [](RDecl &d) { d.cols[3].slot[2] = W("tans.direct").i("group", 9); }, "format", ""},
        {"- feature radix 1", "tans-size-class", [](RDecl &d) { d.cols[3].features = {feature("value", 1, "low")}; }, "format", ""},
        {"- feature radix 4097", "tans-size-class", [](RDecl &d) { d.cols[3].features = {feature("value", 4097, "low")}; }, "format", ""},
        {"- feature lag 3", "tans-size-class", [](RDecl &d) { d.cols[3].features = {feature("value", 2, "low", 3)}; }, "format", ""},
        {"- feature offset 9", "tans-direct", [](RDecl &d) { d.cols[3].features = {feature("value", 2, "low", 0, 9)}; }, "format", ""},
        {"- feature class divisor 65", "tans-size-class", [](RDecl &d) { d.cols[3].features = {RFeature{W("class").i("radix", 2).i("divisor", 65), "low", 0, 0}}; }, "format", ""},
        {"- index_column 255 (no index)", "anchors", [](RDecl &d) { d.index = 255; }, "ok", "the bounds being nonzero is the container's to refuse"},
        {"chunk_rows not a multiple of group (group 7)", "tans-direct", [](RDecl &d) { d.cols[3].slot[2] = W("tans.direct").i("group", 7); }, "schema", ""},
        {"empty column name", "anchors", [](RDecl &d) { d.cols[1].name = ""; }, "format", ""},
        {"unknown value word", "anchors", [](RDecl &d) { d.cols[0].slot[0].name = "instanx"; }, "format", ""},
        {"unknown predict word", "anchors", [](RDecl &d) { d.cols[1].slot[1].name = "nope"; }, "format", ""},
        {"unknown code word", "anchors", [](RDecl &d) { d.cols[1].slot[2].name = "nope"; }, "format", ""},
        {"unknown feature word", "tans-size-class", [](RDecl &d) { d.cols[3].features[0].w.name = "nope"; }, "format", ""},
        {"unknown parameter on int", "int-grids", [](RDecl &d) { d.cols[2].slot[0].p[2].name = "hrid"; }, "format", ""},
    };
    for (const Mutation &m : table)
    {
        const Case &c = named(m.file);
        RDecl d = raw_parse(c.decl);
        m.change(d);
        const Outcome o = run_wire(m.name, raw_serialize(d), c.columns, c.chunk_rows);
        expect(o.kind == m.expect, std::string(m.name) + ": expected " + m.expect + ", got " + o.kind + " (" + o.message + ")");
    }

    // grammar cases on the bytes
    struct ByteCase
    {
        const char *name;
        const char *file;
        std::function<Bytes(const Case &)> bytes;
        const char *expect;
    };
    const ByteCase bytes[] = {
        {"params in descending order", "anchors", [](const Case &c) { return raw_serialize(raw_parse(c.decl), REORDER); }, "format"},
        {"defaults written explicitly", "anchors", [](const Case &c) { return raw_serialize(raw_parse(c.decl), DEFAULTS); }, "format"},
        {"defaults written explicitly (tans, features)", "tans-size-class", [](const Case &c) { return raw_serialize(raw_parse(c.decl), DEFAULTS); }, "format"},
        {"tans params descending", "tans-size-class", [](const Case &c) { return raw_serialize(raw_parse(c.decl), REORDER); }, "format"},
        {"trailing byte", "anchors", [](const Case &c) { Bytes b = c.decl; b.push_back(0); return b; }, "format"},
        {"ends early", "anchors", [](const Case &c) { Bytes b = c.decl; b.pop_back(); return b; }, "format"},
        {"empty", "anchors", [](const Case &) { return Bytes{}; }, "format"},
        {"column_count byte differs from the header", "anchors", [](const Case &c) { Bytes b = c.decl; b[0] = 11; return b; }, "format"},
        {"invalid UTF-8 name", "anchors", [](const Case &c) { Bytes b = c.decl; b[2 + 1] = 0xFF; return b; }, "format"},
        {"index byte 12 of 12 columns", "anchors", [](const Case &c) { Bytes b = c.decl; b[1] = 12; return b; }, "format"},
        {"oversized declaration", "anchors", [](const Case &) { return Bytes(MAX_DECLARATION + 1, 0); }, "format"},
    };
    for (const ByteCase &m : bytes)
    {
        const Case &c = named(m.file);
        const Outcome o = run_wire(m.name, m.bytes(c), c.columns, c.chunk_rows);
        expect(o.kind == m.expect, std::string(m.name) + ": expected " + m.expect + ", got " + o.kind + " (" + o.message + ")");
    }
}

// --- hand-built tables, JSON, the vocabulary ----------------------------------------------------------------------

template <class F> void refused_as(const char *what, const Table &base, Kind kind, F change)
{
    Table t = base;
    change(t);
    try
    {
        check(t, 0);
        fail(std::string("check accepted ") + what);
    }
    catch (const Error &e)
    {
        expect(e.kind == kind, std::string("check refused ") + what + " as " + kind_name(e.kind) + ": " + e.what());
    }
}

void test_check()
{
    const Table base = parse_wire(named("tans-book").decl.data(), named("tans-book").decl.size(), 4, 512);
    check(base, 512);
    refused_as("mantissa 9", base, Kind::Format, [](Table &t) { t.columns[3].mantissa = 9; });
    refused_as("a book of itself", base, Kind::Schema, [](Table &t) { t.columns[3].book = 3; });
    refused_as("a book of a later column", base, Kind::Schema, [](Table &t) { t.columns[1].book = 2; t.columns[1].form = FORM_ANCHORED; t.columns[1].coder = CODER_TANS; });
    refused_as("a book with planes", base, Kind::Schema, [](Table &t) { t.columns[3].coder = CODER_PLANES; });
    refused_as("a column with a missing name", base, Kind::Format, [](Table &t) { t.columns[1].name.clear(); });
    refused_as("a duplicate name", base, Kind::Schema, [](Table &t) { t.columns[2].name = "low"; });
    refused_as("an index column that is not a column", base, Kind::Format, [](Table &t) { t.index_column = 9; });
    refused_as("a value that is no word", base, Kind::Schema, [](Table &t) { t.columns[1].width = 9; });
    refused_as("an anchor with a bad reference", base, Kind::Schema, [](Table &t) { t.columns[1].form = FORM_ANCHORED; t.columns[1].anchor = 40; });
    try
    {
        check(base, 513);
        check(parse_wire(named("tans-direct").decl.data(), named("tans-direct").decl.size(), 4, 512), 12);
        fail("check accepted chunk_rows 12 with group 8");
    }
    catch (const Error &e)
    {
        expect(e.kind == Kind::Schema, "chunk_rows against group is a schema refusal");
    }
}

void expect_json(const char *what, const std::string &text, const char *expected_kind)
{
    const Outcome o = run(what, nullptr, [&] { return from_json(text); });
    expect(o.kind == expected_kind, std::string("JSON ") + what + ": expected " + expected_kind + ", got " + o.kind + " " + o.message);
}

void test_json()
{
    const std::string head = R"({"index": "ts", "columns": [{"name": "ts", "value": {"word": "instant", "unit": "ms"}, "predict": {"word": "anchor", "of": "ts"}}, )";
    const std::string open = R"({"name": "open", "value": {"word": "int", "bytes": 8, "signed": true, "grid": "block"}})";
    expect_json("design example", head + open + "]}", "ok");
    {
        const Table t = from_json(head + open + "]}");
        expect(t.columns[1].grid == PER_BLOCK && t.columns[1].width == 7, "the block grid and the signed flag are read");
        expect(to_json(t).find("\"grid\": \"block\"") != std::string::npos, "the block grid is written as block");
        const std::string text = to_json(t);
        expect(text.find("\"predict\"") == text.rfind("\"predict\""), "only the column that states a predict word has one");
    }
    expect_json("integer grid 255", head + R"({"name": "open", "value": {"word": "int", "bytes": 8, "signed": true, "grid": 255}}]})", "ok");
    expect_json("escapes", R"({"columns": [{"name": "a\u00e9\n\ud83d\ude00\"", "value": {"word": "ordinal"}}]})", "ok");
    expect_json("signed as integer", head + R"({"name": "o", "value": {"word": "int", "bytes": 8, "signed": 1}}]})", "format");
    expect_json("float", head + R"({"name": "o", "value": {"word": "int", "bytes": 8.0}}]})", "format");
    expect_json("exponent", head + R"({"name": "o", "value": {"word": "int", "bytes": 8e0}}]})", "format");
    expect_json("null", head + R"({"name": "o", "value": null}]})", "format");
    expect_json("duplicate key", head + R"({"name": "o", "name": "p", "value": {"word": "ordinal"}}]})", "format");
    expect_json("leading zero", head + R"({"name": "o", "value": {"word": "int", "bytes": 08}}]})", "format");
    expect_json("huge integer", head + R"({"name": "o", "value": {"word": "int", "bytes": 99999999999999999999}}]})", "format");
    expect_json("unknown column key", head + R"({"name": "o", "value": {"word": "ordinal"}, "extra": 1}]})", "format");
    expect_json("unknown parameter", head + R"({"name": "o", "value": {"word": "ordinal", "x": 1}}]})", "format");
    expect_json("unknown word", head + R"({"name": "o", "value": {"word": "nope"}}]})", "format");
    expect_json("missing value", head + R"({"name": "o"}]})", "format");
    expect_json("bad escape", R"({"columns": [{"name": "\q", "value": {"word": "ordinal"}}]})", "format");
    expect_json("lone surrogate", R"({"columns": [{"name": "\ud800", "value": {"word": "ordinal"}}]})", "format");
    expect_json("invalid UTF-8", std::string(R"({"columns": [{"name": ")") + "\xff" + R"(", "value": {"word": "ordinal"}}]})", "format");
    expect_json("trailing text", head + open + "]} x", "format");
    expect_json("index names no column", R"({"index": "q", "columns": [{"name": "a", "value": {"word": "ordinal"}}]})", "format");
    expect_json("index is an int column", R"({"index": "a", "columns": [{"name": "a", "value": {"word": "int", "bytes": 4}}]})", "schema");
    expect_json("no columns", R"({"columns": []})", "format");
    expect_json("rule: anchor of a later column", R"({"columns": [{"name": "a", "value": {"word": "ordinal"}, "predict": {"word": "anchor", "of": "b"}}, {"name": "b", "value": {"word": "ordinal"}}]})", "schema");
    expect_json("empty source", R"({"columns": [{"name": "a", "value": {"word": "ordinal"}, "code": {"word": "tans.size-class", "mantissa": 1}, "features": [{"word": "value", "radix": 2, "source": "", "lag": 1}]}]})", "format");
    expect_json("own source named is the column itself", R"({"columns": [{"name": "a", "value": {"word": "ordinal"}, "code": {"word": "tans.size-class", "mantissa": 1}, "features": [{"word": "value", "radix": 2, "source": "a", "lag": 1}]}]})", "ok");

    // the vocabulary JSON is a schema-sized JSON document that lists every word and parameter of the table
    const Json v = parse_json(vocabulary_json());
    std::set<std::string> listed;
    size_t params = 0;
    for (const Json &slot : v.get("slots")->items)
        for (const Json &w : slot.get("words")->items)
        {
            listed.insert(slot.get("slot")->s + "." + w.get("name")->s);
            params += w.get("params")->items.size();
        }
    size_t expected = 0;
    for (const Word &w : words())
    {
        expected += w.params.size();
        expect(listed.count(std::string(slot_name(w.slot)) + "." + w.name) == 1, std::string("vocabulary JSON lacks ") + w.name);
    }
    expect(listed.size() == words().size() && params == expected, "vocabulary JSON lists every word and parameter once");
    expect(v.get("column_rules")->items.size() == column_rules().size(), "vocabulary JSON lists the column rules");
}

// --- hostile input ------------------------------------------------------------------------------------------------

template <class F> void never_worse_than_error(const std::string &label, F parse)
{
    try
    {
        parse();
    }
    catch (const Error &)
    {
    }
    catch (const std::exception &e)
    {
        fail(label + ": threw " + e.what());
    }
}

void test_hostile()
{
    std::mt19937_64 rng(20261202);
    size_t cases = 0;
    for (const Case &c : corpus)
    {
        // every truncation of the bytes is refused
        for (size_t n = 0; n < c.decl.size(); n++)
        {
            cases++;
            try
            {
                parse_wire(c.decl.data(), n, c.columns, c.chunk_rows);
                fail(c.name + ": a declaration cut to " + std::to_string(n) + " bytes was accepted");
            }
            catch (const Error &)
            {
            }
        }
        // flips either throw or give another canonical declaration
        for (int k = 0; k < 3000; k++)
        {
            Bytes b = c.decl;
            for (int j = 0; j <= static_cast<int>(rng() % 3); j++)
                b[rng() % b.size()] ^= static_cast<uint8_t>(1 + rng() % 255);
            cases++;
            never_worse_than_error(c.name + " flip", [&] {
                const Table t = parse_wire(b.data(), b.size(), c.columns, c.chunk_rows);
                expect(write_wire(t) == b, c.name + ": a flipped declaration was accepted but is not canonical");
            });
        }
        // the JSON text, truncated and flipped
        const std::string json = to_json(parse_wire(c.decl.data(), c.decl.size(), c.columns, c.chunk_rows));
        for (size_t n = 0; n < json.size(); n++)
        {
            cases++;
            try
            {
                from_json(std::string_view(json).substr(0, n));
                fail(c.name + ": JSON cut to " + std::to_string(n) + " bytes was accepted");
            }
            catch (const Error &)
            {
            }
        }
        for (int k = 0; k < 1500; k++)
        {
            std::string s = json;
            s[rng() % s.size()] = static_cast<char>(rng());
            cases++;
            never_worse_than_error(c.name + " JSON flip", [&] { from_json(s); });
        }
    }
    for (int k = 0; k < 20000; k++)
    {
        Bytes b(rng() % 200);
        for (uint8_t &v : b)
            v = static_cast<uint8_t>(rng());
        if (!b.empty() && k % 2)
            b[0] = static_cast<uint8_t>(1 + rng() % 4);
        cases++;
        never_worse_than_error("random bytes", [&] { parse_wire(b.data(), b.size(), b.empty() ? 1 : b[0], 512); });
    }
    // nesting and size
    for (const char *open : {"[", "{\"a\":"})
    {
        std::string deep;
        for (int k = 0; k < 100; k++)
            deep += open;
        never_worse_than_error("deep", [&] { from_json(deep); });
        try
        {
            from_json(deep);
            fail("JSON nested 100 deep was accepted");
        }
        catch (const Error &)
        {
        }
    }
    try
    {
        from_json(std::string(10u << 20, ' ') + "{}");
        fail("a 10 MB JSON text was accepted");
    }
    catch (const Error &)
    {
    }
    try
    {
        from_json(R"({"columns": [)" + std::string(10u << 20, '1') + "]}");
        fail("a 10 MB integer was accepted");
    }
    catch (const Error &)
    {
    }
    std::printf("hostile: %zu cases\n", cases);
}

} // namespace

int main()
{
    test_corpus();
    test_parameters();
    test_rules();
    test_mutations();
    test_check();
    test_json();
    test_hostile();
    if (failures == 0)
        std::printf("schema_test: all passed\n");
    return failures == 0 ? 0 : 1;
}
