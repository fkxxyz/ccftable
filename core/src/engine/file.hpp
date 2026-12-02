// An open file: the container's facts, the prepared codec with the file's model, and the schema text. Immutable after
// `open_file`, so any number of threads may read one concurrently.

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "codec/codec.hpp"
#include "container/container.hpp"

namespace ccf
{

struct File
{
    FileView view;
    Codec codec;
    std::string schema_json;

    uint32_t chunk_count() const { return view.header.chunk_count; }
    int32_t column_count() const { return int32_t(codec.table.columns.size()); }
};

// Checks what only the three layers together can: the declaration against the header, the model against the modelled
// columns, the index column of the header against the declaration's.
std::unique_ptr<File> open_file(const uint8_t *data, size_t size);

// Rows [first, first + count) of the index column's range `start <= v < stop`. Decodes the index column of a chunk only where an edge of the range falls inside it.
struct RowRange
{
    int64_t first = 0;
    int64_t rows = 0;
};
RowRange range_rows(const File &file, int64_t start, int64_t stop);

// One destination for rows [first_row, first_row + rows) of a file.
struct SinkSpec
{
    uint8_t *base = nullptr;
    int64_t stride = 0;
    std::vector<Slot> slots;
};
struct ReadItem
{
    const File *file = nullptr;
    int64_t first_row = 0;
    int64_t rows = 0;
    std::vector<SinkSpec> sinks;
};
// Returns the number of chunks it decoded: each chunk of each item that holds a wanted row, once.
int64_t read_items(const std::vector<ReadItem> &items, int32_t workers);

// Decodes every frame of the file and checks it: the index column against its bounds and, when `expected` is given (a
// writer's read-back), every stored integer against what was written.
void verify_file(const File &file, int32_t workers, const Values *expected = nullptr);

// A table in one call.
struct Input
{
    std::string name;
    const uint8_t *data = nullptr;
    int64_t stride = 0;
    int32_t type = 0; // ccf.h CCF_I8 .. CCF_F64
};
std::vector<uint8_t> encode_table(const std::string &schema_json, const std::vector<Input> &inputs, int64_t rows,
                                  int32_t chunk_rows, std::vector<MetadataEntry> metadata, int32_t workers);

} // namespace ccf
