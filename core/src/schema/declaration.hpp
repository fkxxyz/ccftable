// A declaration as names and words: what the wire form and the JSON form both read into and write from, before it is
// resolved against the table and applied to the runtime `Column`s.
//
//   wire bytes / JSON  ->  Declaration  ->  resolve -> check_declaration -> to_table  ->  Table
//   Table  ->  describe  ->  Declaration  ->  wire bytes / JSON, and check
//
// Every conversion is generic over the vocabulary table; no word is named here.

#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "schema/vocabulary.hpp"

namespace ccf::schema
{

struct FeatureDecl
{
    Instance word;
    std::string source;     // the name the file gives, empty for the column itself
    int source_index = -1;  // resolved; the column's own index for itself
    uint8_t offset = 0;
    int8_t lag = 0;
};

struct ColumnDecl
{
    std::string name;
    Instance slots[COLUMN_SLOTS]; // value, predict, code; defaults filled
    std::vector<FeatureDecl> features;
};

struct Declaration
{
    int index = 255; // the index column, or 255
    std::vector<ColumnDecl> columns;
};

constexpr uint32_t MAX_DECLARATION = 65536; // spec/format.md "Limits"

bool valid_utf8(std::string_view text);

// The values a parameter accepts, as a person reads them: "1, 2, 4 or 8", "0..12 or 255 (block)".
std::string describe_accepted(const Param &param);

// Refuses (Format) a stated parameter outside its table row, or a required one that is missing. `where` names the
// column and word for the message.
void validate(const Instance &instance, const std::string &where);

// The words a table states, with names for every reference. Refuses (Schema) a table that holds no word for a slot or
// refers to a column it does not have.
Declaration describe(const Table &table);

// Replaces the names of column references (and a feature's source) with indices. Refuses (Schema) an unknown name.
void resolve(Declaration &declaration);

// The combination rules and limits (spec/format.md "Limits", spec/declaration.md "Combination rules"). Needs resolved
// references; `chunk_rows` 0 skips the rule that relates it to `group`.
void check_declaration(const Declaration &declaration, uint32_t chunk_rows);

// Applies a checked declaration and fills what follows from it alone.
Table to_table(const Declaration &declaration);

// resolve, check and apply.
Table build(Declaration &declaration, uint32_t chunk_rows);

} // namespace ccf::schema
