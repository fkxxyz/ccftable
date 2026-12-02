// What the reader and the writer of the container share: little-endian access and the rules that both sides state.

#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "container.hpp"

namespace ccf
{

template <class T> inline T load(const uint8_t *p)
{
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}
template <class T> inline void store(uint8_t *p, T v)
{
    std::memcpy(p, &v, sizeof v);
}

inline constexpr size_t kBoundsSize = 16;
inline constexpr size_t kFrameEntrySize = 12;
inline constexpr size_t kMetadataKeyMin = 1;

// `chunk_count` of a table: `ceil(rows / chunk_rows)`, as a 64-bit number (it may not fit the header's 32 bits).
inline uint64_t chunks_of(uint64_t rows, uint32_t chunk_rows)
{
    return rows / chunk_rows + (rows % chunk_rows != 0);
}

// Reads the 48 header bytes and checks every field rule of the header that needs no other byte of the file (Kind::Format);
// the stored `metadata_crc` goes to `crc`. Magic, version and `required` come first, so a file of another version is
// refused by its version.
Header parse_header(const uint8_t *bytes, uint32_t &crc);
void write_header(uint8_t *bytes, const Header &h, uint32_t crc);

// The refusal text of the first rule the header numbers break (version, `required`, `chunk_rows`, `column_count`,
// `chunk_count` against `rows`, `section_length`), or an empty string.
std::string header_problem(const Header &h);

// The CRC-32 of the first `covered` bytes of a file (header, section and index) with the `metadata_crc` field taken as
// zero.
uint32_t metadata_crc(const uint8_t *file, size_t covered);

// The index column of a declaration, from its second byte: -1 for 255 (none), else a column number below
// `column_count`. Returns the refusal text, or an empty string with `index_column` set. The declaration is otherwise
// opaque here.
std::string declaration_prefix_problem(const std::vector<uint8_t> &declaration, uint32_t column_count,
                                       int &index_column);

// The refusal text of the first rule the index bounds break, or an empty string. Without an index column every bound
// is zero; with one each chunk has `first <= last` and starts no lower than the previous chunk ended.
std::string bounds_problem(const std::vector<Bounds> &bounds, bool has_index);

// The refusal text for a metadata key that is not 1 to 64 bytes of `[a-z0-9._-]`, or an empty string.
std::string metadata_key_problem(const std::string &key);

// The metadata blob: parsed from bytes (Kind::Format) and written from entries (Kind::Argument), which are checked
// against the same rules (at most 255 entries, strictly ascending keys, values of at most 2^24 bytes).
std::vector<MetadataEntry> parse_metadata(const uint8_t *blob, size_t size);
std::vector<uint8_t> serialize_metadata(const std::vector<MetadataEntry> &entries);

} // namespace ccf
