// The vocabulary: one table with one row per word, and the generic types the rest of schema/ reads it through.
//
// A row is the only statement of a word: its slot, name, summary, typed parameters (range, default, required), the
// rules it states about other slots, the stored and value types it gives, and the two conversions between its
// parameters and the runtime `Column` (`apply` and `emit`). The wire form, the JSON form, the combination rules and the
// vocabulary JSON are generic routines over this table; adding a word is one row and one `apply`/`emit` pair.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "schema/column.hpp"

namespace ccf::schema
{

// `Column` and `Feature` name pseudo-slots that exist only in a rule's tests: `Column` holds facts about the column
// as a whole (`index`, `features`), `Feature` the feature being checked (`own`, `lag`, `offset`, and its parameters).
enum class Slot : uint8_t
{
    Value,
    Predict,
    Code,
    Feature,
    Column,
};
constexpr size_t COLUMN_SLOTS = 3; // value, predict, code

const char *slot_name(Slot slot);

// `Flag` is an integer 0 or 1 that JSON spells true or false; `Column` is a text that names a column of the table.
enum class Type : uint8_t
{
    Int,
    Flag,
    Text,
    Column,
};

struct Interval
{
    int64_t lo;
    int64_t hi;
};

struct Alias
{
    int64_t value;
    const char *name;
};

struct Param
{
    const char *name;
    Type type = Type::Int;
    bool required = false;
    std::optional<int64_t> default_int;
    const char *default_text = nullptr;
    std::vector<Interval> ranges; // Int: the accepted values; empty means any
    std::vector<const char *> choices; // Text: the accepted strings; empty means any name
    std::optional<Alias> alias;       // Int: a word JSON may write for a value
    bool self_ok = false;             // Column: may name the column that holds the word
};

// What a rule compares: the word's name (`param` null) or one parameter or pseudo-parameter of a slot.
enum class Op : uint8_t
{
    Is,      // equals one of `of`
    IsNot,   // equals none of `of`
    AtMost,  // is at most `of[0]`
    Present, // the parameter is stated
    Absent,  // the parameter is not stated
    Own,     // names the column that holds the word
};

struct Lit
{
    int64_t i = 0;
    const char *s = nullptr;
    Lit(int v) : i(v) {}
    Lit(const char *text) : s(text) {}
};

struct Test
{
    Slot slot;
    const char *param;
    Op op;
    std::vector<Lit> of = {};
};

// "When every `when` holds, `then` must hold." `id` is the rule's number in the spec, or null for a rule of the word's
// own parameter table; `text` states the requirement and is the refusal's message.
struct Rule
{
    const char *id;
    const char *text;
    std::vector<Test> when;
    Test then;
};

struct Word;

// A word's parameters as a file or a schema states them, parallel to `word->params`.
struct Value
{
    bool set = false;
    int64_t i = 0;     // Int, Flag; for Column the resolved index
    std::string s;     // Text, Column
};

struct Instance
{
    const Word *word = nullptr;
    std::vector<Value> values;

    const Value *find(std::string_view name) const;
    Value *find(std::string_view name);
    int64_t integer(std::string_view name) const; // a stated or defaulted integer
    const std::string &text(std::string_view name) const;
    int choice(std::string_view name) const; // the index of the stated text among the parameter's choices
    void set_choice(std::string_view name, int index);
    void set(std::string_view name, int64_t value);
    void set(std::string_view name, std::string value);
};

// The column a word's conversions write (`Target`) or read (`View`); `feature` is the feature of a `Slot::Feature`
// word, else null.
struct Target
{
    Column &column;
    Feature *feature;
};
struct View
{
    const Column &column;
    const Feature *feature;
};

enum class Stored : uint8_t
{
    None,  // not a value word
    Width, // the integer type of `bytes` and `signed`
    I64,
};
enum class Reading : uint8_t
{
    None,
    Decimal, // stored divided by 10^grid; hosts return float64
    F64,
    I64,
};

struct Word
{
    Slot slot;
    const char *name;
    const char *summary;
    bool slot_default; // the word a schema in JSON gets when it does not state the slot
    std::vector<Param> params;
    std::vector<Rule> rules;
    Stored stored;
    Reading reading;
    // Fills the declared fields from a validated instance whose defaults are filled and whose column references are
    // resolved to indices.
    void (*apply)(const Instance &, Target);
    // Says whether the column (or feature) holds this word and, if so, states its parameters; every parameter it
    // can state, default or not.
    bool (*emit)(const View &, Instance &);
};

const std::vector<Word> &words();
const Word *find_word(Slot slot, std::string_view name);
const Word &default_word(Slot slot);
// Rules about a column that no single word states.
const std::vector<Rule> &column_rules();

Instance make_instance(const Word &word);
void fill_defaults(Instance &instance);

} // namespace ccf::schema
