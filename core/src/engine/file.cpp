#include "engine/file.hpp"

#include <algorithm>

#include "engine/pool.hpp"
#include "schema/schema.hpp"

namespace ccf
{

namespace
{

bool modelled(const Table &table)
{
    for (const Column &column : table.columns)
        if (column.coder == CODER_TANS)
            return true;
    return false;
}

// The frames a chunk's decode needs for the columns flagged in `need`; the others stay empty.
void frames_of(const File &file, uint32_t chunk, const std::vector<uint8_t> &need, std::vector<FrameRef> &out)
{
    out.assign(need.size(), FrameRef{});
    for (size_t c = 0; c < need.size(); c++)
        if (need[c])
        {
            const std::span<const uint8_t> bytes = file.view.frame_bytes(chunk, uint32_t(c));
            out[c] = FrameRef{bytes.data(), bytes.size()};
        }
}

int64_t chunk_start(const File &file, uint32_t chunk)
{
    return int64_t(chunk) * file.view.header.chunk_rows;
}

// A whole chunk of one column's stored integers.
void decode_column(const File &file, uint32_t chunk, int32_t column, std::vector<int64_t> &out, Scratch &scratch)
{
    std::vector<uint8_t> wanted(size_t(file.column_count()), 0);
    wanted[size_t(column)] = 1;
    const std::vector<uint8_t> need = file.codec.closure(wanted);
    std::vector<FrameRef> frames;
    frames_of(file, chunk, need, frames);
    const int32_t rows = int32_t(file.view.chunk_length(chunk));
    out.assign(size_t(rows), 0);
    const Slot slot{column, SLOT_I64, 0, 1};
    const Sink sink{reinterpret_cast<uint8_t *>(out.data()), 8, &slot, 1};
    ChunkJob job;
    job.rows = rows;
    job.skip = 0;
    job.take = rows;
    job.frames = frames.data();
    job.sinks = &sink;
    job.sink_count = 1;
    decode_chunk(file.codec, job, scratch);
}

void check_bounds(const File &file, uint32_t chunk, const std::vector<int64_t> &index)
{
    const Bounds &b = file.view.bounds[chunk];
    if (index.empty() || index.front() != b.first || index.back() != b.last)
        refuse(Kind::Format, "chunk " + std::to_string(chunk) + ": the index column runs from " +
                                 std::to_string(index.empty() ? 0 : index.front()) + " to " +
                                 std::to_string(index.empty() ? 0 : index.back()) + " but the index bounds say " +
                                 std::to_string(b.first) + " to " + std::to_string(b.last));
    for (size_t r = 1; r < index.size(); r++)
        if (index[r] < index[r - 1])
            refuse(Kind::Format, "chunk " + std::to_string(chunk) + ": the index column decreases at row " +
                                     std::to_string(chunk_start(file, chunk) + int64_t(r)));
}

} // namespace

std::unique_ptr<File> open_file(const uint8_t *data, size_t size)
{
    auto file = std::make_unique<File>();
    file->view = open(data, size);
    const Header &h = file->view.header;
    Table table = schema::parse_wire(file->view.declaration.data(), file->view.declaration.size(), h.column_count,
                                     h.chunk_rows);
    file->schema_json = schema::to_json(table);
    const bool needs_model = modelled(table);
    file->codec = prepare(std::move(table));
    if (needs_model)
    {
        if (file->view.model.empty())
            refuse(Kind::Format, "a column is coded by a tans word and the file has no model");
        parse_model(file->codec, file->view.model.data(), file->view.model.size());
    }
    else if (!file->view.model.empty())
        refuse(Kind::Format, "the file has a model and no column is coded by a tans word");
    return file;
}

RowRange range_rows(const File &file, int64_t start, int64_t stop)
{
    const ChunkRange chunks = select_chunks(file.view, start, stop);
    if (chunks.empty())
        return {};
    const int32_t index = file.view.index_column;
    Scratch scratch;
    std::vector<int64_t> values;
    uint32_t decoded = UINT32_MAX;
    // The first row of `chunk` whose index value is not below `key`: a chunk is decoded only when its bounds do not say.
    auto lower_bound = [&](uint32_t chunk, int64_t key)
    {
        if (decoded != chunk)
        {
            decode_column(file, chunk, index, values, scratch);
            check_bounds(file, chunk, values);
            decoded = chunk;
        }
        return chunk_start(file, chunk) + (std::lower_bound(values.begin(), values.end(), key) - values.begin());
    };
    // The chunk before the selected ones ends below `start` and the chunk after them begins at or above `stop`, so a range
    // that covers the first selected chunk from its first value, or the last from its last, needs no decoding at its edge.
    const Bounds &head = file.view.bounds[chunks.begin];
    const Bounds &tail = file.view.bounds[chunks.end - 1];
    const int64_t first = start <= head.first ? chunk_start(file, chunks.begin) : lower_bound(chunks.begin, start);
    const int64_t end = stop > tail.last
                            ? chunk_start(file, chunks.end - 1) + file.view.chunk_length(chunks.end - 1)
                            : lower_bound(chunks.end - 1, stop);
    return {first, std::max<int64_t>(0, end - first)};
}

namespace
{

struct Task
{
    size_t item;
    uint32_t chunk;
};

} // namespace

int64_t read_items(const std::vector<ReadItem> &items, int32_t workers)
{
    std::vector<std::vector<uint8_t>> needs(items.size());
    std::vector<Task> tasks;
    for (size_t i = 0; i < items.size(); i++)
    {
        const ReadItem &item = items[i];
        if (item.file == nullptr)
            refuse(Kind::Argument, "a read item has no file");
        const File &file = *item.file;
        const int64_t total = int64_t(file.view.header.rows);
        if (item.first_row < 0 || item.rows < 0 || item.first_row > total || item.rows > total - item.first_row)
            refuse(Kind::Argument, "rows " + std::to_string(item.first_row) + " + " + std::to_string(item.rows) +
                                       " are outside the file's " + std::to_string(total));
        std::vector<uint8_t> wanted(size_t(file.column_count()), 0);
        for (const SinkSpec &sink : item.sinks)
            for (const Slot &slot : sink.slots)
            {
                if (slot.column < 0 || slot.column >= file.column_count())
                    refuse(Kind::Argument, "a slot names column " + std::to_string(slot.column) + " of " +
                                               std::to_string(file.column_count()));
                wanted[size_t(slot.column)] = 1;
            }
        needs[i] = file.codec.closure(wanted);
        if (item.rows == 0)
            continue;
        const int64_t chunk_rows = file.view.header.chunk_rows;
        const int64_t last = item.first_row + item.rows - 1;
        for (int64_t chunk = item.first_row / chunk_rows; chunk <= last / chunk_rows; chunk++)
            tasks.push_back({i, uint32_t(chunk)});
    }
    const int32_t pool = worker_count(workers, int64_t(tasks.size()));
    std::vector<Scratch> scratch(static_cast<size_t>(pool));
    std::vector<std::vector<FrameRef>> frames(static_cast<size_t>(pool));
    std::vector<std::vector<Sink>> sink_lists(static_cast<size_t>(pool));
    parallel_for(int64_t(tasks.size()), pool, [&](int64_t t, int32_t worker) {
        const Task &task = tasks[size_t(t)];
        const ReadItem &item = items[task.item];
        const File &file = *item.file;
        const int64_t begin = chunk_start(file, task.chunk);
        const int64_t length = file.view.chunk_length(task.chunk);
        const int64_t from = std::max(begin, item.first_row);
        const int64_t to = std::min(begin + length, item.first_row + item.rows);
        frames_of(file, task.chunk, needs[task.item], frames[size_t(worker)]);
        std::vector<Sink> &sinks = sink_lists[size_t(worker)];
        sinks.clear();
        for (const SinkSpec &spec : item.sinks)
            sinks.push_back(Sink{spec.base + (from - item.first_row) * spec.stride, spec.stride, spec.slots.data(),
                                 int32_t(spec.slots.size())});
        ChunkJob job;
        job.rows = int32_t(length);
        job.skip = int32_t(from - begin);
        job.take = int32_t(to - from);
        job.frames = frames[size_t(worker)].data();
        job.sinks = sinks.data();
        job.sink_count = int32_t(sinks.size());
        decode_chunk(file.codec, job, scratch[size_t(worker)]);
    });
    return int64_t(tasks.size());
}

void verify_file(const File &file, int32_t workers, const Values *expected)
{
    const int32_t columns = file.column_count();
    const int64_t chunks = file.view.header.chunk_count;
    if (chunks == 0)
        return;
    // The columns of a chunk are decoded in groups that keep the scratch near 64 MiB, so a hostile `chunk_rows` cannot
    // ask for 255 columns of 2^24 rows at once.
    const int64_t per_group = std::clamp<int64_t>((int64_t(64) << 20) / (int64_t(file.view.header.chunk_rows) * 8), 1, columns);
    const int64_t groups = (columns + per_group - 1) / per_group;
    const int32_t pool = worker_count(workers, chunks * groups);
    std::vector<Scratch> scratch(static_cast<size_t>(pool));
    std::vector<std::vector<int64_t>> buffers(static_cast<size_t>(pool));
    std::vector<std::vector<FrameRef>> frames(static_cast<size_t>(pool));
    parallel_for(chunks * groups, pool, [&](int64_t t, int32_t worker) {
        const uint32_t chunk = uint32_t(t / groups);
        const int64_t group = t % groups;
        const int32_t first = int32_t(group * per_group);
        const int32_t last = int32_t(std::min<int64_t>(columns, first + per_group));
        const int32_t width = last - first;
        const int32_t rows = int32_t(file.view.chunk_length(chunk));
        std::vector<int64_t> &buffer = buffers[size_t(worker)];
        buffer.assign(size_t(rows) * size_t(width), 0);
        std::vector<Slot> slots;
        std::vector<uint8_t> wanted(size_t(columns), 0);
        for (int32_t c = first; c < last; c++)
        {
            slots.push_back(Slot{c, SLOT_I64, int64_t(c - first) * 8, 1});
            wanted[size_t(c)] = 1;
        }
        frames_of(file, chunk, file.codec.closure(wanted), frames[size_t(worker)]);
        const Sink sink{reinterpret_cast<uint8_t *>(buffer.data()), int64_t(width) * 8, slots.data(), int32_t(slots.size())};
        ChunkJob job;
        job.rows = rows;
        job.skip = 0;
        job.take = rows;
        job.frames = frames[size_t(worker)].data();
        job.sinks = &sink;
        job.sink_count = 1;
        decode_chunk(file.codec, job, scratch[size_t(worker)]);
        if (expected != nullptr)
            for (int32_t c = first; c < last; c++)
            {
                const int64_t *want = expected->stored[size_t(c)].data() + chunk_start(file, chunk);
                for (int32_t r = 0; r < rows; r++)
                    if (buffer[size_t(r) * size_t(width) + size_t(c - first)] != want[r])
                        refuse(Kind::Data, "reading back column '" + file.codec.table.columns[size_t(c)].name + "' gives " +
                                               std::to_string(buffer[size_t(r) * size_t(width) + size_t(c - first)]) +
                                               " at row " + std::to_string(chunk_start(file, chunk) + r) + ", written " +
                                               std::to_string(want[r]));
            }
        const int32_t index = file.view.index_column;
        if (index >= first && index < last)
        {
            std::vector<int64_t> values(rows > 0 ? size_t(rows) : 0u);
            for (int32_t r = 0; r < rows; r++)
                values[size_t(r)] = buffer[size_t(r) * size_t(width) + size_t(index - first)];
            check_bounds(file, chunk, values);
        }
    });
}

} // namespace ccf
