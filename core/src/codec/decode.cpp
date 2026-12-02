// Decoding one chunk: the frames of its columns, in declaration order, into the caller's slots.
//
// Every decoded column leaves its stored integers as an int64 array of the chunk's rows when a modelled column reads it
// (an anchor, a book key, a feature source), when it is read from another run of planes columns, or when it is written
// to the caller's own int64 array. A run of consecutive planes columns is decoded together a block of rows at a time,
// and a column only that run reads keeps one block. The row loops (kernels.hpp) never throw: they return a status and
// this file refuses with the column and the rule.

#include "codec/kernels.hpp"
#include "codec/store.hpp"

namespace ccf
{

struct Target
{
    const Sink *sink = nullptr;
    const Slot *slot = nullptr;
};

// One planes column of a run, decoded a block at a time.
struct PlanesPart
{
    int32_t column;
    const Column *spec;
    Target target;
    bool in_place;
    int32_t grid, stop;
    uint32_t form, width;
    const uint8_t *planes;
    int64_t base, start, increment, acc;
    int64_t *full; // the chunk's stored integers, when something outside the run (or the caller) wants them whole
    int64_t *keep; // else, when a later column of the run anchors on this one: one block and the row before it
    Fit fit;
    uint64_t outside;
};

struct ScratchData
{
    std::unique_ptr<Decompressor, DecompressorDeleter> zstd = make_decompressor();
    Buffer<uint8_t> plain;
    Buffer<uint16_t> external;
    Buffer<int64_t> block;
    Planes planes;
    std::vector<Buffer<int64_t>> kept;
    std::vector<const int64_t *> values;
    std::vector<Buffer<uint8_t>> plains; // the bodies of the frames of a run of planes columns
    std::vector<uint8_t> needed, needed_full, decode;
    std::vector<PlanesPart> parts;
    std::vector<Target> targets;
    BookMap book;
};

Scratch::Scratch() : data(new ScratchData) {}
Scratch::~Scratch() = default;
Scratch::Scratch(Scratch &&) noexcept = default;
Scratch &Scratch::operator=(Scratch &&) noexcept = default;

namespace
{

// --- one frame -------------------------------------------------------------------------------------------------

[[noreturn]] void refuse_frame(const Column &column, const std::string &what)
{
    refuse(Kind::Format, "column '" + column.name + "': " + what);
}

int64_t read_i64(const uint8_t *p)
{
    int64_t value;
    std::memcpy(&value, p, 8);
    return value;
}

std::string bytes_of(const Column &column)
{
    return std::to_string(1 << (column.width & 3)) + ((column.width & 4) ? " signed" : " unsigned") + " byte(s)";
}

// An opened frame: its decompressed body (in `plain`) and the checked head.
struct Opened
{
    const uint8_t *body;
    size_t length;
    uint32_t form;
    int32_t grid;
};

Opened open_column_frame(const Codec &codec, const ChunkJob &job, ScratchData &s, int32_t c, Buffer<uint8_t> &plain)
{
    const Column &column = codec.table.columns[size_t(c)];
    const int32_t n = job.rows;
    const bool tans = column.coder == CODER_TANS;
    // A frame's declared content size is bounded by what its column's code word allows for the chunk's rows.
    const size_t steps = size_t(n + column.group - 1) / size_t(column.group);
    const size_t max_content = tans ? 72 + 8 * steps : std::max<size_t>(20, 12 + 8 * size_t(n));
    Opened o;
    o.length = open_frame(*s.zstd, job.frames[c], max_content, plain, "column '" + column.name + "' frame");
    o.body = plain.data();
    if (o.length < 4)
        refuse_frame(column, "the frame body has " + std::to_string(o.length) + " bytes, less than its head");
    o.form = o.body[2];
    if (o.body[3] != 0)
        refuse_frame(column, "the reserved byte of the frame head is " + std::to_string(o.body[3]));
    if (tans ? o.form != FRAME_TANS : (o.form != FRAME_PLANES && o.form != FRAME_STEP))
        refuse_frame(column, "a frame of form " + std::to_string(o.form) + " in a column coded by " +
                                 (tans ? "a tans word" : "planes"));
    o.grid = o.body[0];
    if (column.grid != PER_BLOCK ? o.grid != column.grid : o.grid > MAX_GRID)
        refuse_frame(column, "the frame states grid " + std::to_string(o.grid) + " and the declaration " +
                                 (column.grid == PER_BLOCK ? "allows 0 to 12" : std::to_string(column.grid)));
    return o;
}

// Where the stored integers of a column go: the caller's own int64 array when that is exactly what the slot is (a
// multiplier would otherwise reach the columns that read this one).
bool in_place_of(const ChunkJob &job, const Target &target)
{
    return target.sink != nullptr && target.slot->type == SLOT_I64 && target.slot->multiplier == 1 && job.skip == 0 &&
           job.take == job.rows && target.sink->stride == 8 && target.slot->offset == 0 &&
           reinterpret_cast<uintptr_t>(target.sink->base) % alignof(int64_t) == 0;
}

void deliver(const ChunkJob &job, const Target &target, bool in_place, const Column &column, int32_t grid,
             const int64_t *v, int32_t from, int32_t to)
{
    // Rows [from, to) of the chunk, held at v[0 .. to - from).
    const int32_t lo = std::max(from, job.skip), hi = std::min(to, job.skip + job.take);
    if (target.sink != nullptr && !in_place && lo < hi)
        store_rows(*target.sink, *target.slot, column, grid, lo - job.skip, v + (lo - from), hi - lo);
}

// --- a modelled column -----------------------------------------------------------------------------------------

void decode_tans_column(const Codec &codec, const ChunkJob &job, ScratchData &s, int32_t c)
{
    const Column &column = codec.table.columns[size_t(c)];
    const int32_t n = job.rows;
    const int32_t steps = (n + column.group - 1) / column.group;
    const Target target = s.targets[size_t(c)];
    if (codec.models[size_t(c)].cells.size() != size_t(column.contexts) << column.state_bits)
        refuse_column(Kind::Argument, column, "the codec holds no model for this column: parse_model or build_model first");
    const Opened frame = open_column_frame(codec, job, s, c, s.plain);
    const bool in_place = in_place_of(job, target);
    int64_t *const full = in_place ? reinterpret_cast<int64_t *>(target.sink->base) : s.kept[size_t(c)].ensure(size_t(n));
    if (frame.length < size_t(TANS_HEAD))
        refuse_frame(column, "rule F1: a tans frame has at least " + std::to_string(TANS_HEAD) + " bytes, this one " +
                                 std::to_string(frame.length));
    const uint8_t *const body = frame.body;
    TansInput in{};
    in.column = &column;
    in.model = &codec.models[size_t(c)];
    in.bits = body + TANS_HEAD;
    in.rows = n;
    in.steps = steps;
    const bool book = column.book != NO_ANCHOR;
    in.lane_size = book ? steps : (steps + LANES - 1) / LANES;
    uint64_t at = 0;
    for (int32_t l = 0; l < LANES; l++)
    {
        uint32_t lane_length;
        std::memcpy(&lane_length, body + 4 + 4 * l, 4);
        in.lane_base[l] = read_i64(body + 16 + 8 * l);
        in.lane_offset[l] = at;
        at += lane_length;
        in.lane_limit[l] = int64_t(8 * (in.lane_offset[l] + lane_length)) - 64;
        const int32_t lane_steps = std::max(0, std::min(in.lane_size, steps - l * in.lane_size));
        if (lane_steps == 0 && (lane_length != 0 || in.lane_base[l] != 0))
            refuse_frame(column, "a lane without steps has length " + std::to_string(lane_length) + " and base " +
                                     std::to_string(in.lane_base[l]) + ", not 0");
    }
    if (at != frame.length - TANS_HEAD)
        refuse_frame(column, "rule F3: the lanes total " + std::to_string(at) + " bytes and the body holds " +
                                 std::to_string(frame.length - TANS_HEAD));
    if (column.external_features)
    {
        uint16_t *external = s.external.ensure(size_t(steps) + 8);
        external_contexts(column, c, s.values.data(), n, external, s.planes);
        in.external = external;
    }
    in.values = s.values.data();
    in.out = full;
    if (book)
    {
        in.book_key = s.values[size_t(column.book)];
        s.book.plan(in.book_key, steps, column.book_recent);
        in.book = s.book.view();
    }
    const int32_t status = run_tans(column, c, in);
    if (status == TANS_LANE)
        refuse_frame(column, "rule F4: a lane ends in a state other than 0 or reads more bits than its length allows");
    if (status == TANS_UNUSED)
        refuse_frame(column, "rule F6: a step reaches a context the model does not use");
    // The stored integers must fit the column's bytes and signed: one pass over what was just written.
    // (a direct column holds 0 or 1, which every width holds)
    const Fit fit(column);
    if (fit.active && column.token != TOKEN_DIRECT)
    {
        uint64_t outside = 0;
        for (int32_t i = 0; i < n; i++)
            outside |= uint64_t(fit.outside(full[i]));
        if (outside)
            refuse_frame(column, "a stored integer does not fit " + bytes_of(column));
    }
    deliver(job, target, in_place, column, frame.grid, full, 0, n);
    s.values[size_t(c)] = full;
}

// --- a run of planes columns -----------------------------------------------------------------------------------

// The columns of a run are decoded together, block by block: every column's pass over a block stays in the caches, and
// the caller's rows (a structure of several columns) are written while they are still there. A column only the run reads
// keeps one block and the row before it; a column read from outside, or the caller's own int64 array, is whole.
void decode_planes_run(const Codec &codec, const ChunkJob &job, ScratchData &s, int32_t first, int32_t last)
{
    const int32_t n = job.rows;
    std::vector<PlanesPart> &parts = s.parts;
    parts.clear();
    int32_t from = job.skip / BLOCK_ROWS * BLOCK_ROWS, end = 0;
    for (int32_t c = first; c < last; c++)
    {
        if (!s.decode[size_t(c)])
            continue;
        const Column &column = codec.table.columns[size_t(c)];
        if (s.plains.size() <= size_t(c))
            s.plains.resize(size_t(c) + 1);
        const Opened frame = open_column_frame(codec, job, s, c, s.plains[size_t(c)]);
        PlanesPart part{};
        part.column = c;
        part.spec = &column;
        part.target = s.targets[size_t(c)];
        part.in_place = in_place_of(job, part.target);
        part.grid = frame.grid;
        part.form = frame.form;
        part.fit = Fit(column);
        if (frame.form == FRAME_STEP)
        {
            if (frame.length != size_t(STEP_FRAME))
                refuse_frame(column, "a step frame has " + std::to_string(STEP_FRAME) + " bytes, this one " +
                                         std::to_string(frame.length));
            part.start = read_i64(frame.body + 4);
            part.increment = read_i64(frame.body + 12);
        }
        else
        {
            part.width = frame.body[1];
            if (part.width < 1 || part.width > 8)
                refuse_frame(column, "the plane width is " + std::to_string(part.width) + ", not 1 to 8");
            const size_t expected = size_t(PLANE_HEAD) + size_t(part.width) * size_t(n);
            if (frame.length != expected)
                refuse_frame(column, "a planes frame of width " + std::to_string(part.width) + " and " + std::to_string(n) +
                                         " rows has " + std::to_string(expected) + " bytes, this one " +
                                         std::to_string(frame.length));
            part.base = read_i64(frame.body + 4);
            part.planes = frame.body + PLANE_HEAD;
        }
        part.acc = part.base;
        const bool whole = s.needed_full[size_t(c)] || part.in_place;
        const bool read_by_run = s.needed[size_t(c)] != 0;
        if (part.in_place)
            part.full = reinterpret_cast<int64_t *>(part.target.sink->base);
        else if (whole)
            part.full = s.kept[size_t(c)].ensure(size_t(n));
        else if (read_by_run)
            part.keep = s.kept[size_t(c)].ensure(size_t(BLOCK_ROWS) + 1);
        // A column nothing reads is decoded only where it is delivered; the others to the end of the chunk.
        part.stop = whole || read_by_run ? n : std::min<int32_t>(n, job.skip + job.take);
        if (whole || read_by_run || (column.form == FORM_ANCHORED && column.anchor == c))
            from = 0; // an own anchor chains from row 0, and what others read is read whole
        end = std::max(end, part.stop);
        parts.push_back(part);
    }
    for (PlanesPart &part : parts)
        if (part.full != nullptr)
            s.values[size_t(part.column)] = part.full;
    int64_t *const block = s.block.ensure(BLOCK_ROWS);
    for (int32_t b0 = from; b0 < end; b0 += BLOCK_ROWS)
    {
        const int32_t b1 = std::min(end, b0 + BLOCK_ROWS);
        for (PlanesPart &part : parts)
            if (part.keep != nullptr)
                s.values[size_t(part.column)] = part.keep + 1 - b0;
        for (PlanesPart &part : parts)
        {
            const int32_t to = std::min(b1, part.stop);
            if (b0 >= to)
                continue;
            int64_t *vals = part.full != nullptr ? part.full + b0 : part.keep != nullptr ? part.keep + 1 : block;
            if (part.form == FRAME_STEP)
                for (int32_t i = 0; i < to - b0; i++)
                    vals[i] = wrap_add(part.start, wrap_mul(part.increment, b0 + i));
            else
                planes_block_any(part.width, *part.spec, part.column, part.planes, n, b0, to, part.base, &part.acc,
                                 s.values.data(), vals);
            if (part.fit.active)
                for (int32_t i = 0; i < to - b0; i++)
                    part.outside |= uint64_t(part.fit.outside(vals[i]));
            deliver(job, part.target, part.in_place, *part.spec, part.grid, vals, b0, to);
        }
        // Every column of the block has read the row before it: now the block's last row is that row.
        for (PlanesPart &part : parts)
            if (part.keep != nullptr && b1 - b0 > 0 && part.stop >= b1)
                part.keep[0] = part.keep[b1 - b0];
    }
    for (PlanesPart &part : parts)
    {
        if (part.outside)
            refuse_frame(*part.spec, "a stored integer does not fit " + bytes_of(*part.spec));
        s.values[size_t(part.column)] = part.full; // a block-only column is not readable after its run
    }
}

// Whether a slot of `type` can hold every stored integer of `column`.
bool slot_holds(const Column &column, int32_t type)
{
    const bool plain_integer = column.bit_pattern == 0 && column.instant_unit == 0 && column.ordinal == 0;
    if (type == SLOT_I64)
        return true;
    if (type == SLOT_F64)
        return plain_integer || column.bit_pattern != 0;
    if (!plain_integer)
        return false;
    const int32_t bytes = 1 << (column.width & 3);
    const bool is_signed = (column.width & 4) != 0;
    const int32_t slot_bytes = type == SLOT_I8 || type == SLOT_U8 ? 1 : type == SLOT_I16 || type == SLOT_U16 ? 2 : 4;
    const bool slot_signed = type == SLOT_I8 || type == SLOT_I16 || type == SLOT_I32;
    if (slot_signed)
        return is_signed ? bytes <= slot_bytes : bytes < slot_bytes;
    return !is_signed && bytes <= slot_bytes;
}

} // namespace

void decode_chunk(const Codec &codec, const ChunkJob &job, Scratch &scratch)
{
    ScratchData &s = *scratch.data;
    const Table &table = codec.table;
    const size_t count = table.columns.size();
    if (job.rows < 1 || job.rows > (1 << 24) || job.skip < 0 || job.take < 0 ||
        int64_t(job.skip) + job.take > job.rows || job.frames == nullptr || job.sink_count < 0)
        refuse(Kind::Argument, "a chunk has 1 to 2^24 rows and delivers rows within them");
    s.targets.assign(count, {});
    for (int32_t i = 0; i < job.sink_count; i++)
    {
        const Sink &sink = job.sinks[i];
        for (int32_t k = 0; k < sink.slot_count; k++)
        {
            const Slot &slot = sink.slots[k];
            if (slot.column < 0 || size_t(slot.column) >= count)
                refuse(Kind::Argument, "a slot names column " + std::to_string(slot.column) + " of " + std::to_string(count));
            const Column &column = table.columns[size_t(slot.column)];
            if (slot.type < SLOT_I8 || slot.type > SLOT_F64 || !slot_holds(column, slot.type))
                refuse_column(Kind::Argument, column, "a slot of type " + std::to_string(slot.type) +
                                                          " cannot hold what this column stores");
            if (slot.multiplier != 1 && slot.type != SLOT_I64)
                refuse_column(Kind::Argument, column, "only an int64 slot has a multiplier");
            if (s.targets[size_t(slot.column)].sink != nullptr)
                refuse_column(Kind::Argument, column, "two slots receive this column");
            if (job.take > 0 && sink.base == nullptr)
                refuse_column(Kind::Argument, column, "the destination has no memory");
            s.targets[size_t(slot.column)] = {&sink, &slot};
        }
    }
    // The columns to decode: those delivered and, transitively, what they read.
    s.needed.assign(count, 0);
    s.decode.assign(count, 0);
    for (size_t c = count; c-- > 0;)
    {
        const bool has_frame = job.frames[c].data != nullptr;
        if (s.targets[c].sink != nullptr && !has_frame)
            refuse_column(Kind::Argument, table.columns[c], "a slot receives this column and the chunk has no frame for it");
        if (!has_frame || (s.targets[c].sink == nullptr && !s.needed[c]))
            continue;
        s.decode[c] = 1;
        for (int32_t dependency : codec.dependencies[c])
        {
            if (job.frames[dependency].data == nullptr)
                refuse(Kind::Format, "rule D9: column '" + table.columns[c].name + "' reads column '" +
                                         table.columns[size_t(dependency)].name + "', which has no frame in this chunk");
            s.needed[size_t(dependency)] = 1;
        }
    }
    // A run is a stretch of consecutive planes columns. What a run's column is read by outside the run (a modelled
    // column reads whole columns) must be whole.
    std::vector<int32_t> run(count, 0);
    int32_t current = 0;
    for (size_t c = 0; c < count; c++)
    {
        if (table.columns[c].coder == CODER_TANS)
            current++;
        run[c] = current;
        if (table.columns[c].coder == CODER_TANS)
            current++;
    }
    s.needed_full.assign(count, 0);
    for (size_t c = 0; c < count; c++)
        if (s.decode[c])
            for (int32_t dependency : codec.dependencies[c])
                if (run[c] != run[size_t(dependency)] || table.columns[c].coder == CODER_TANS)
                    s.needed_full[size_t(dependency)] = 1;
    s.values.assign(count, nullptr);
    s.planes.reset();
    if (s.kept.size() < count)
        s.kept.resize(count);
    for (size_t c = 0; c < count;)
    {
        if (!s.decode[c] && table.columns[c].coder != CODER_TANS)
        {
            c++;
            continue;
        }
        if (table.columns[c].coder == CODER_TANS)
        {
            if (s.decode[c])
                decode_tans_column(codec, job, s, int32_t(c));
            c++;
            continue;
        }
        size_t last = c;
        while (last < count && table.columns[last].coder != CODER_TANS)
            last++;
        decode_planes_run(codec, job, s, int32_t(c), int32_t(last));
        c = last;
    }
}

} // namespace ccf
