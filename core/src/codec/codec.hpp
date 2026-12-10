// The codec: everything that turns the stored integers of one column of one chunk into one frame's bytes and back.
//
// It knows no file layout, no declaration bytes and no threads. The engine above it plans, schedules and parallelises:
//
//   write   prepare -> store_values -> build_model -> encode_frame / encode_frames -> verify_frames
//   read    prepare -> parse_model -> (closure) -> decode_chunk, one call a chunk, on any thread
//
// A `Codec` is the prepared table and the model of its modelled columns. After `parse_model` or `build_model` it is
// read-only: any number of threads may decode chunks of one `const Codec` at the same time, each with its own `Scratch`.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "codec/destination.hpp"
#include "schema/column.hpp"

namespace ccf
{

// The decoder's view of one modelled column's model: for every context, `2^state_bits` cells
// `base | nb << 12 | nt << 16 | symbol << 22` (tans.md section 5.1). A context no symbol uses holds `nt` 63 in every cell,
// which a decode refuses (rule F6) without a test in the row loop.
struct ColumnModel
{
    uint32_t contexts = 0;
    uint32_t alpha = 0;
    uint32_t bits = 0;
    uint32_t dictionary_size = 0; // entries of a rank column's dictionary as the file states them, before padding
    std::vector<uint32_t> cells;
};

// What only a writer needs: the frequency of every (context, symbol), its running total, and the slot of the k-th
// occurrence of a symbol.
struct EncoderTables
{
    std::vector<uint32_t> freq;
    std::vector<uint32_t> cum;
    std::vector<uint16_t> positions;
};

struct Codec
{
    Table table;
    std::vector<ColumnModel> models;     // one per column, empty for a column coded by planes
    std::vector<EncoderTables> encoders; // filled by `build_model` only
    // The earlier columns each column reads: its anchors, its book key and the sources of its external features.
    std::vector<std::vector<int32_t>> dependencies;

    // The columns to decode for a set of wanted ones: the wanted columns and, transitively, every column they depend on.
    // `wanted` has one flag a column.
    std::vector<uint8_t> closure(const std::vector<uint8_t> &wanted) const;
};

// Checks what the codec relies on (Kind::Schema; the schema layer states the same rules, this keeps a hand-built table
// from reaching a loop with a bad index) and derives the fields of `Column` the declaration does not state.
Codec prepare(Table table);

// --- reading ---------------------------------------------------------------------------------------------------

// The model blob of a file, decompressed (tans.md section 5). Throws Kind::Format naming the rule M1 to M7.
void parse_model(Codec &codec, const uint8_t *blob, size_t length);

// One frame of the payload: the bytes of a standard zstd frame, or `data == nullptr` for none.
struct FrameRef
{
    const uint8_t *data = nullptr;
    size_t length = 0;
};

// One chunk to decode. A column with a frame and a slot is delivered; a column with a frame and no slot is decoded only
// when a delivered column depends on it. Every column a decoded column depends on MUST have a frame (`Codec::closure`
// says which): the decode refuses with Kind::Format when one is missing and never reads it.
struct ChunkJob
{
    int32_t rows = 0;                // rows of the chunk
    int32_t skip = 0;                // rows [skip, skip + take) of the chunk are delivered
    int32_t take = 0;
    const FrameRef *frames = nullptr; // one per column
    const Sink *sinks = nullptr;      // each Sink.base points at the destination of row `skip`
    int32_t sink_count = 0;
};

// Per-thread working memory of a decode. Reusing one across chunks avoids reallocating.
struct ScratchData;
class Scratch
{
  public:
    Scratch();
    ~Scratch();
    Scratch(Scratch &&) noexcept;
    Scratch &operator=(Scratch &&) noexcept;
    std::unique_ptr<ScratchData> data;
};

// Decodes the frames of one chunk into the sinks. Kind::Format for a frame the format refuses, Kind::Argument for a call
// that is wrong (a slot for a column that does not exist, a slot type the column cannot fill). No row loop throws.
void decode_chunk(const Codec &codec, const ChunkJob &job, Scratch &scratch);

// --- writing ---------------------------------------------------------------------------------------------------

// One column as the caller holds it for the whole table: stored integers (`instant`, `ordinal`, `bits` patterns, or an
// `int` already on its declared grid) or doubles (an `int` column the writer finds a grid for, or `bits`). Exactly one.
struct RawColumn
{
    const int64_t *integers = nullptr;
    const double *doubles = nullptr;
};

// The stored integers of the whole table and the grid of every frame.
struct Values
{
    int64_t rows = 0;
    int32_t chunk_rows = 0;
    int32_t chunks = 0;
    std::vector<std::vector<int64_t>> stored; // one array of `rows` a column
    std::vector<uint8_t> grids;               // `column * chunks + chunk`
};

// The value stage of a write: each column's stored integers and each frame's grid. Kind::Data for a value the column's
// word cannot hold, a decreasing index column, or a block no grid up to 12 decimals holds.
Values store_values(const Codec &codec, int64_t rows, int32_t chunk_rows, const RawColumn *columns);

// Counts every context over the whole table, fills the dictionaries and the model tables and returns the model blob
// (tans.md section 5). Empty when no column is modelled. Kind::Data when a column cannot be coded as declared.
std::vector<uint8_t> build_model(Codec &codec, const Values &values);

// One frame: the standard zstd frame (content size declared, checksum set) of column `column` in chunk `chunk`.
// Needs the tables `build_model` left in the codec.
std::vector<uint8_t> encode_frame(const Codec &codec, const Values &values, int32_t column, int32_t chunk);

// Every frame, `column * chunks + chunk`, one after another.
std::vector<std::vector<uint8_t>> encode_frames(const Codec &codec, const Values &values);

// Decodes `frames` (as `encode_frames` returns them) and compares every stored integer, and every double of a column
// given as doubles, bit for bit with what the writer was given. Kind::Data on a difference.
void verify_frames(const Codec &codec, const Values &values, const RawColumn *columns,
                   const std::vector<std::vector<uint8_t>> &frames);

} // namespace ccf
