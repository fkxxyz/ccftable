// The declaration of a table: the bytes of a file's declaration blob, the JSON text a person reads, the vocabulary of
// words, and the rules for which combinations are legal. It turns bytes or JSON into the runtime `Table` (the declared
// fields of every `Column`) and back, and never runs a row.
//
// Every refusal is a `ccf::Error`: `Kind::Format` for what the grammar or a word's parameter table refuses,
// `Kind::Schema` for a well-formed declaration that breaks a combination rule (spec/format.md "Errors").

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "schema/column.hpp"

namespace ccf::schema
{

// Parses the declaration blob of a file's section (already decompressed). `column_count` and `chunk_rows` come from the
// header and the declaration must agree with them. The result holds every declared field, the resolved column indices
// and the fields derived from the declaration alone (`contexts`, `shift_of`, `external_features`, `retain`,
// `anchored`); what depends on the model (`size_class`, `rank_tokens`, `carried`, `alpha`, `dictionary`, ...) is left
// to `codec::prepare`. Refuses a declaration that is not in canonical form.
Table parse_wire(const uint8_t *bytes, size_t length, uint32_t column_count, uint32_t chunk_rows);

// The canonical bytes of a table's declaration: the one writer. Refuses a table that `check` refuses.
std::vector<uint8_t> write_wire(const Table &table);

// The JSON form of a schema (docs/design.md "Schema form"); the result is filled as `parse_wire` fills it. The
// `chunk_rows` rule needs the header, so it is `check`'s.
Table from_json(std::string_view text);

// The canonical JSON text: what `describe` prints and documents quote. `from_json(to_json(t))` equals `t`.
std::string to_json(const Table &table);

// Every word as JSON: its slot, summary, parameters (type, range, default, required) and the rules it states.
std::string vocabulary_json();

// The combination rules and limits on a table that was built by hand. `chunk_rows` 0 means not chosen yet: the rule
// that `chunk_rows` is a multiple of the largest `group` is then skipped.
void check(const Table &table, uint32_t chunk_rows);

} // namespace ccf::schema
