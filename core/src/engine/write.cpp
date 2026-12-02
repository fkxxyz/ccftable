#include <algorithm>
#include <cstring>
#include <map>

#include "engine/file.hpp"
#include "engine/pool.hpp"
#include "schema/schema.hpp"

namespace ccf
{

namespace
{

constexpr int32_t DEFAULT_CHUNK_ROWS = 131072;

enum InputType : int32_t { I8 = 1, U8, I16, U16, I32, U32, I64, U64, F64 };

template <typename T>
T load(const uint8_t *p)
{
    T value;
    std::memcpy(&value, p, sizeof value);
    return value;
}

// One input as the contiguous array the codec takes: doubles for F64, stored integers for the rest.
struct Converted
{
    std::vector<int64_t> integers;
    std::vector<double> doubles;
};

Converted convert(const Input &input, int64_t rows)
{
    Converted out;
    if (input.type == F64)
        out.doubles.resize(size_t(rows));
    else
        out.integers.resize(size_t(rows));
    for (int64_t r = 0; r < rows; r++)
    {
        const uint8_t *p = input.data + r * input.stride;
        switch (input.type)
        {
        case I8: out.integers[size_t(r)] = load<int8_t>(p); break;
        case U8: out.integers[size_t(r)] = load<uint8_t>(p); break;
        case I16: out.integers[size_t(r)] = load<int16_t>(p); break;
        case U16: out.integers[size_t(r)] = load<uint16_t>(p); break;
        case I32: out.integers[size_t(r)] = load<int32_t>(p); break;
        case U32: out.integers[size_t(r)] = load<uint32_t>(p); break;
        case I64: out.integers[size_t(r)] = load<int64_t>(p); break;
        case U64: {
            const uint64_t v = load<uint64_t>(p);
            if (v > uint64_t(INT64_MAX))
                refuse(Kind::Data, "column '" + input.name + "' row " + std::to_string(r) + " holds " + std::to_string(v) +
                                       ", above what a stored integer of 64 bits holds");
            out.integers[size_t(r)] = int64_t(v);
            break;
        }
        case F64: out.doubles[size_t(r)] = load<double>(p); break;
        default: refuse(Kind::Argument, "column '" + input.name + "' has an unknown input type " + std::to_string(input.type));
        }
    }
    return out;
}

} // namespace

std::vector<uint8_t> encode_table(const std::string &schema_json, const std::vector<Input> &inputs, int64_t rows,
                                  int32_t chunk_rows, std::vector<MetadataEntry> metadata, int32_t workers)
{
    if (rows < 0)
        refuse(Kind::Argument, "a table has 0 or more rows");
    if (chunk_rows == 0)
        chunk_rows = DEFAULT_CHUNK_ROWS;
    Table table = schema::from_json(schema_json);
    schema::check(table, uint32_t(chunk_rows));
    Codec codec = prepare(std::move(table));
    const int32_t columns = int32_t(codec.table.columns.size());

    std::vector<Converted> converted;
    converted.resize(static_cast<size_t>(columns));
    std::vector<RawColumn> raw;
    raw.resize(static_cast<size_t>(columns));
    std::vector<bool> given(size_t(columns), false);
    for (const Input &input : inputs)
    {
        int32_t c = 0;
        while (c < columns && codec.table.columns[size_t(c)].name != input.name)
            c++;
        if (c == columns)
            refuse(Kind::Argument, "the schema has no column '" + input.name + "'");
        if (given[size_t(c)])
            refuse(Kind::Argument, "column '" + input.name + "' is given twice");
        given[size_t(c)] = true;
        if (input.data == nullptr && rows > 0)
            refuse(Kind::Argument, "column '" + input.name + "' has no data");
        converted[size_t(c)] = convert(input, rows);
        // A zero-row table has no array to point at, and the codec wants exactly one of the two pointers set.
        static const int64_t no_integers = 0;
        static const double no_doubles = 0;
        if (input.type == F64)
            raw[size_t(c)].doubles = rows ? converted[size_t(c)].doubles.data() : &no_doubles;
        else
            raw[size_t(c)].integers = rows ? converted[size_t(c)].integers.data() : &no_integers;
    }
    for (int32_t c = 0; c < columns; c++)
        if (!given[size_t(c)])
            refuse(Kind::Argument, "column '" + codec.table.columns[size_t(c)].name + "' has no input");
    const Values values = store_values(codec, rows, chunk_rows, raw.data());
    std::vector<uint8_t> model = build_model(codec, values);

    const int64_t chunks = values.chunks;
    std::vector<std::vector<uint8_t>> frames(size_t(columns) * size_t(chunks));
    parallel_for(int64_t(frames.size()), workers, [&](int64_t i, int32_t) {
        frames[size_t(i)] = encode_frame(codec, values, int32_t(i / chunks), int32_t(i % chunks));
    });

    WriteParts parts;
    parts.rows = uint64_t(rows);
    parts.chunk_rows = uint32_t(chunk_rows);
    parts.column_count = uint32_t(columns);
    parts.declaration = schema::write_wire(codec.table);
    parts.model = std::move(model);
    std::sort(metadata.begin(), metadata.end(), [](const MetadataEntry &a, const MetadataEntry &b) { return a.key < b.key; });
    parts.metadata = std::move(metadata);
    parts.bounds.assign(size_t(chunks), Bounds{});
    if (codec.table.index_column != 255)
    {
        const std::vector<int64_t> &index = values.stored[codec.table.index_column];
        for (int64_t k = 0; k < chunks; k++)
            parts.bounds[size_t(k)] = Bounds{index[size_t(k * chunk_rows)],
                                              index[size_t(std::min<int64_t>(rows, (k + 1) * chunk_rows) - 1)]};
    }
    for (const std::vector<uint8_t> &frame : frames)
        parts.frames.emplace_back(frame.data(), frame.size());
    std::vector<uint8_t> bytes = assemble(parts);

    // The writer reads its own output back through the reader's path and compares it with what it was given.
    const std::unique_ptr<File> back = open_file(bytes.data(), bytes.size());
    verify_file(*back, workers, &values);
    return bytes;
}

} // namespace ccf
