// The encoders: a chunk of one column as a `planes` frame, a `step` frame or a `tans` frame, framed in zstd, and the
// read-back that checks a writer's own output.

#include "codec/internal.hpp"

namespace ccf
{

namespace
{

struct BitWriter
{
    std::vector<uint8_t> bytes;
    uint64_t acc = 0;
    int32_t held = 0;

    void put(uint64_t value, int32_t bits)
    {
        while (bits > 0)
        {
            const int32_t take = std::min(bits, 32);
            acc |= (value & ((uint64_t(1) << take) - 1)) << held;
            held += take;
            value >>= take;
            bits -= take;
            while (held >= 8)
            {
                bytes.push_back(uint8_t(acc));
                acc >>= 8;
                held -= 8;
            }
        }
    }
    void flush()
    {
        if (held)
        {
            bytes.push_back(uint8_t(acc));
            acc = 0;
            held = 0;
        }
    }
};

void put_i64(std::vector<uint8_t> &out, size_t at, int64_t value)
{
    std::memcpy(out.data() + at, &value, 8);
}

// A chunk of stored integers that is an exact arithmetic progression with a positive difference.
bool progression(const int64_t *v, int32_t rows, int64_t *start, int64_t *step)
{
    if (rows < 2)
        return false;
    const int64_t difference = wrap_sub(v[1], v[0]);
    if (difference <= 0)
        return false;
    for (int32_t i = 2; i < rows; i++)
        if (wrap_sub(v[i], v[i - 1]) != difference)
            return false;
    *start = v[0];
    *step = difference;
    return true;
}

std::vector<uint8_t> planes_body(const Column &column, int32_t col, const ChunkView &chunk, int32_t grid)
{
    const int64_t *stored = chunk.columns[col] + chunk.first;
    // The coded integers are computed whatever the frame form: a column whose step the scale does not divide is refused
    // in a chunk that happens to be a progression too.
    std::vector<uint64_t> coded;
    coded_of(column, col, chunk, coded);
    int64_t start = 0, step = 0;
    std::vector<uint8_t> body;
    if (progression(stored, chunk.rows, &start, &step))
    {
        body.assign(STEP_FRAME, 0);
        body[0] = uint8_t(grid);
        body[2] = FRAME_STEP;
        put_i64(body, 4, start);
        put_i64(body, 12, step);
        return body;
    }
    uint64_t largest = 0;
    for (uint64_t m : coded)
        largest = std::max(largest, m);
    const uint32_t width = std::max<uint32_t>(1, (uint32_t(bit_length(largest)) + 7) / 8);
    const size_t rows = size_t(chunk.rows);
    body.assign(size_t(PLANE_HEAD) + width * rows, 0);
    body[0] = uint8_t(grid);
    body[1] = uint8_t(width);
    body[2] = FRAME_PLANES;
    // The frame carries the anchor of the chunk's first row, not the anchor plus its bias.
    put_i64(body, 4, column.form == FORM_ANCHORED && column.anchor_lag == 1 ? anchor_base(column, chunk, 0) : 0);
    uint8_t *planes = body.data() + PLANE_HEAD;
    for (uint32_t b = 0; b < width; b++)
        for (size_t i = 0; i < rows; i++)
            planes[b * rows + i] = uint8_t(coded[i] >> (8u * b));
    return body;
}

std::vector<uint8_t> tans_body(const Codec &codec, const Column &column, int32_t col, const ChunkView &chunk)
{
    const ColumnModel &model = codec.models[size_t(col)];
    const EncoderTables &tables = codec.encoders[size_t(col)];
    if (tables.freq.empty())
        refuse(Kind::Argument, "encoding a modelled column needs the tables build_model leaves in the codec");
    Symbols symbols;
    symbols_of(column, col, model.dictionary_size, chunk, symbols);
    const uint32_t bits = model.bits, alpha = model.alpha, slots = 1u << bits;
    const int32_t steps = (chunk.rows + column.group - 1) / column.group;
    const int32_t lane = column.book != NO_ANCHOR ? steps : (steps + LANES - 1) / LANES;
    BitWriter writer;
    std::vector<uint32_t> state(size_t(steps) + 1);
    std::vector<uint8_t> state_bits_of(size_t(steps) + 1);
    uint32_t lane_length[LANES] = {0, 0, 0};
    int64_t lane_base[LANES] = {0, 0, 0};
    for (int32_t l = 0; l < LANES; l++)
    {
        const int32_t low = std::min(steps, l * lane), high = std::min(steps, low + lane);
        if (column.form == FORM_ANCHORED && column.book == NO_ANCHOR && low < high)
            lane_base[l] = anchor_base(column, chunk, low);
        const size_t start = writer.bytes.size();
        if (low < high)
        {
            // A lane is encoded back to front from the state of index 0.
            uint32_t now = slots;
            for (int32_t j = high - 1; j >= low; j--)
            {
                const size_t context = symbols.context[size_t(j)];
                const size_t index = context * alpha + symbols.symbol[size_t(j)];
                const uint32_t frequency = tables.freq[index];
                if (frequency == 0)
                    refuse_column(Kind::Argument, column, "the model has no symbol the values need: it was built from other values");
                uint32_t nb = bits - uint32_t(bit_length(frequency) - 1);
                if ((now >> nb) < frequency)
                    nb--;
                state[size_t(j)] = now & ((1u << nb) - 1);
                state_bits_of[size_t(j)] = uint8_t(nb);
                now = slots + tables.positions[context * slots + tables.cum[index] + ((now >> nb) - frequency)];
            }
            writer.put(now - slots, int32_t(bits));
            for (int32_t j = low; j < high; j++)
            {
                writer.put(state[size_t(j)], state_bits_of[size_t(j)]);
                writer.put(symbols.extra_value[size_t(j)], symbols.extra_bits[size_t(j)]);
            }
            writer.flush();
            writer.bytes.insert(writer.bytes.end(), 8, 0);
        }
        lane_length[l] = uint32_t(writer.bytes.size() - start);
    }
    std::vector<uint8_t> body(size_t(TANS_HEAD) + writer.bytes.size(), 0);
    body[0] = column.grid == PER_BLOCK ? 0 : column.grid;
    body[2] = FRAME_TANS;
    for (int32_t l = 0; l < LANES; l++)
    {
        std::memcpy(body.data() + 4 + 4 * l, &lane_length[l], 4);
        put_i64(body, size_t(16 + 8 * l), lane_base[l]);
    }
    std::memcpy(body.data() + TANS_HEAD, writer.bytes.data(), writer.bytes.size());
    return body;
}

ChunkView view_of(const std::vector<const int64_t *> &pointers, const Values &values, int32_t chunk)
{
    const int64_t first = int64_t(chunk) * values.chunk_rows;
    return ChunkView{pointers.data(), first, int32_t(std::min<int64_t>(values.chunk_rows, values.rows - first))};
}

std::vector<const int64_t *> pointers_of(const Values &values)
{
    std::vector<const int64_t *> pointers;
    for (const std::vector<int64_t> &column : values.stored)
        pointers.push_back(column.data());
    return pointers;
}

} // namespace

std::vector<uint8_t> encode_frame(const Codec &codec, const Values &values, int32_t column, int32_t chunk)
{
    const Column &spec = codec.table.columns[size_t(column)];
    const std::vector<const int64_t *> pointers = pointers_of(values);
    const ChunkView view = view_of(pointers, values, chunk);
    const std::vector<uint8_t> body =
        spec.coder == CODER_TANS
            ? tans_body(codec, spec, column, view)
            : planes_body(spec, column, view, values.grids[size_t(column) * size_t(values.chunks) + size_t(chunk)]);
    return compress_frame(body.data(), body.size());
}

std::vector<std::vector<uint8_t>> encode_frames(const Codec &codec, const Values &values)
{
    const int32_t columns = int32_t(codec.table.columns.size());
    std::vector<std::vector<uint8_t>> frames(size_t(columns) * size_t(values.chunks));
    for (int32_t c = 0; c < columns; c++)
        for (int32_t chunk = 0; chunk < values.chunks; chunk++)
            frames[size_t(c) * size_t(values.chunks) + size_t(chunk)] = encode_frame(codec, values, c, chunk);
    return frames;
}

void verify_frames(const Codec &codec, const Values &values, const RawColumn *raw,
                   const std::vector<std::vector<uint8_t>> &frames)
{
    const int32_t columns = int32_t(codec.table.columns.size());
    // Two passes over every chunk: the stored integers of every column (as int64, in one row-major array, so the decode
    // does not write the caller's memory directly) and the float64 values of the columns given as doubles, which also
    // checks the grid arithmetic.
    std::vector<Slot> stored_slots, double_slots;
    std::vector<int32_t> double_column;
    for (int32_t c = 0; c < columns; c++)
    {
        stored_slots.push_back(Slot{c, SLOT_I64, int64_t(c) * 8, 1});
        const Column &column = codec.table.columns[size_t(c)];
        if (raw[c].doubles != nullptr && (column.bit_pattern != 0 || (column.instant_unit == 0 && !column.ordinal)))
        {
            double_slots.push_back(Slot{c, SLOT_F64, int64_t(double_slots.size()) * 8, 1});
            double_column.push_back(c);
        }
    }
    Scratch scratch;
    std::vector<int64_t> stored(size_t(values.chunk_rows) * size_t(columns));
    std::vector<double> doubles(size_t(values.chunk_rows) * double_slots.size());
    std::vector<FrameRef> refs(static_cast<size_t>(columns));
    for (int32_t chunk = 0; chunk < values.chunks; chunk++)
    {
        const int64_t first = int64_t(chunk) * values.chunk_rows;
        const int32_t rows = int32_t(std::min<int64_t>(values.chunk_rows, values.rows - first));
        for (int32_t c = 0; c < columns; c++)
        {
            const std::vector<uint8_t> &frame = frames[size_t(c) * size_t(values.chunks) + size_t(chunk)];
            refs[size_t(c)] = FrameRef{frame.data(), frame.size()};
        }
        ChunkJob job;
        job.rows = rows;
        job.take = rows;
        job.frames = refs.data();
        job.sink_count = 1;
        Sink sink{reinterpret_cast<uint8_t *>(stored.data()), int64_t(columns) * 8, stored_slots.data(), columns};
        job.sinks = &sink;
        decode_chunk(codec, job, scratch);
        for (int32_t c = 0; c < columns; c++)
            for (int32_t r = 0; r < rows; r++)
                if (stored[size_t(r) * size_t(columns) + size_t(c)] != values.stored[size_t(c)][size_t(first + r)])
                    refuse_column(Kind::Data, codec.table.columns[size_t(c)],
                                  "read-back differs from the stored integer at row " + std::to_string(first + r));
        if (double_slots.empty())
            continue;
        sink = Sink{reinterpret_cast<uint8_t *>(doubles.data()), int64_t(double_slots.size()) * 8, double_slots.data(),
                    int32_t(double_slots.size())};
        decode_chunk(codec, job, scratch);
        for (size_t d = 0; d < double_column.size(); d++)
            for (int32_t r = 0; r < rows; r++)
            {
                uint64_t got, want;
                std::memcpy(&got, &doubles[size_t(r) * double_slots.size() + d], 8);
                std::memcpy(&want, raw[double_column[d]].doubles + first + r, 8);
                if (got != want)
                    refuse_column(Kind::Data, codec.table.columns[size_t(double_column[d])],
                                  "read-back differs from the value given at row " + std::to_string(first + r));
            }
    }
}

} // namespace ccf
