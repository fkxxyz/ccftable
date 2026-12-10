// The layout of a file, spec/format.md: header, section (declaration, model, metadata), index and payload addressing.
//
// `open` checks everything about a file that needs no decompression of a frame, and returns the facts the other layers
// build on. It does not copy the payload and does not decode a frame: a frame's own validity is the codec's. The
// declaration and the model are handed up as opaque decompressed bytes; the layout looks into the declaration only
// at its second byte, the index column, because the index bounds and the range read depend on whether one exists.
//
// `assemble` is the inverse: it checks its parts against the same limits, so a file it writes is a file `open` accepts.
// The declaration-versus-header checks that need the parsed declaration (its column count, `chunk_rows` against `group`,
// a model that is present exactly when a column is modelled) belong to the layers that parse it.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common.hpp"

namespace ccf
{

inline constexpr uint16_t kVersion = 1;
inline constexpr size_t kHeaderSize = 48;
inline constexpr uint32_t kMaxChunkRows = 1u << 24;
inline constexpr uint32_t kMaxColumns = 255;
inline constexpr uint32_t kMaxSectionLength = 1u << 26;
inline constexpr uint32_t kMaxDeclaration = 1u << 16;
inline constexpr uint32_t kMaxModel = 4u << 20;
inline constexpr uint32_t kMaxMetadataEntries = 255;
inline constexpr uint32_t kMaxMetadataValue = 1u << 24;
inline constexpr size_t kMaxMetadataKey = 64;
inline constexpr uint8_t kNoIndexColumn = 255;

// The numbers of the header, as stored.
struct Header
{
    uint16_t version = kVersion;
    uint16_t required = 0;
    uint64_t rows = 0;
    uint32_t chunk_rows = 0;
    uint32_t chunk_count = 0;
    uint32_t column_count = 0;
    uint32_t section_length = 0;
    uint64_t payload_length = 0;
};

// The index column's value in the first and the last row of a chunk, as stored integers in its own unit.
struct Bounds
{
    int64_t first = 0;
    int64_t last = 0;
};

// One frame in the file: `offset` counts from the start of the file's bytes, not of the payload.
struct Frame
{
    uint64_t offset = 0;
    uint32_t length = 0;
};

struct MetadataEntry
{
    std::string key;
    std::vector<uint8_t> value;
};

// A file that passed every check of `open`. `data` is the caller's buffer and must outlive the view.
struct FileView
{
    const uint8_t *data = nullptr;
    size_t size = 0;
    Header header;
    int index_column = -1; // the declaration's index column, -1 for none
    std::vector<uint8_t> declaration; // decompressed; the schema layer parses it
    std::vector<uint8_t> model;       // decompressed; empty when the model blob is empty
    std::vector<MetadataEntry> metadata; // ascending by key
    std::vector<Bounds> bounds;          // chunk_count entries
    std::vector<Frame> frames;           // column-major: column * chunk_count + chunk

    const Frame &frame(uint32_t chunk, uint32_t column) const { return frames[size_t(column) * header.chunk_count + chunk]; }
    std::span<const uint8_t> frame_bytes(uint32_t chunk, uint32_t column) const
    {
        const Frame &f = frame(chunk, column);
        return {data + f.offset, f.length};
    }
    // The value of a metadata key, or nullptr.
    const std::vector<uint8_t> *find_metadata(std::string_view key) const;
    // Rows held by a chunk: `chunk_rows`, except the last chunk holds the rest.
    uint32_t chunk_length(uint32_t chunk) const;
};

// Throws `Error` (Kind::Format) naming the field and the number for any byte that makes the file unreadable.
FileView open(const uint8_t *data, size_t size);

// The chunks `[begin, end)` whose bounds intersect the index range `start <= v < stop`; empty when `start >= stop`.
// Refuses (Kind::Argument) a file without an index column.
struct ChunkRange
{
    uint32_t begin = 0;
    uint32_t end = 0;
    bool empty() const { return begin >= end; }
};
ChunkRange select_chunks(const FileView &file, int64_t start, int64_t stop);

// Everything `assemble` needs. `frames` is column-major like the index: `frames[column * chunk_count + chunk]` where
// `chunk_count` is derived from `rows` and `chunk_rows`, and is written to the payload in that order without gaps.
// `bounds` has one entry per chunk and is all zero when the declaration has no index column (its byte 1 is 255); the
// index column is not repeated here.
struct WriteParts
{
    uint64_t rows = 0;
    uint32_t chunk_rows = 0;
    uint32_t column_count = 0;
    std::vector<uint8_t> declaration;
    std::vector<uint8_t> model; // empty when no column is modelled
    std::vector<MetadataEntry> metadata;
    std::vector<Bounds> bounds;
    std::vector<std::span<const uint8_t>> frames; // views the caller keeps alive until `assemble` returns
};

// Throws `Error` (Kind::Argument) when the parts break a limit or a rule of the format.
std::vector<uint8_t> assemble(const WriteParts &parts);

// The CRC-32 of the zlib polynomial; pass the previous result as `crc` to continue over more bytes.
uint32_t crc32(const uint8_t *data, size_t size, uint32_t crc = 0);

} // namespace ccf
