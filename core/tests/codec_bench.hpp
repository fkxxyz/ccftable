// Decode speed of a bar-like table (planes, anchors) and a tick-like table (modelled columns with features, a rank, a
// direct column), read from raw columns dumped by tools/bench: `CCF_BENCH=<directory>` runs it, `CCF_BENCH_ROWS` caps the
// rows and `CCF_BENCH_ONLY` (bars or ticks) picks one. It prints absolute rows a second, best of 7 (`CCF_BENCH_REPEAT`) on one thread, writing into memory that is already touched.

#pragma once

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "codec_support.hpp"

namespace ccf::test
{

template <typename T>
inline std::vector<T> dump_of(const std::string &path, int64_t rows)
{
    std::ifstream in(path, std::ios::binary);
    std::vector<T> values(static_cast<size_t>(rows));
    in.read(reinterpret_cast<char *>(values.data()), std::streamsize(values.size() * sizeof(T)));
    return values;
}

inline double best_seconds(const std::function<void()> &run)
{
    double best = 1e9;
    const char *repeat = std::getenv("CCF_BENCH_REPEAT");
    for (int i = 0; i < (repeat ? std::atoi(repeat) : 7); i++)
    {
        const auto start = std::chrono::steady_clock::now();
        run();
        best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    }
    return best;
}

// Decodes every chunk into `sinks` of one destination each (`rows` rows), the way an engine would on one thread.
inline void decode_table(const Codec &reader, const Written &w, const std::vector<Sink> &sinks_of_table)
{
    static thread_local Scratch scratch;
    const Values &v = w.values;
    const size_t columns = reader.table.columns.size();
    std::vector<FrameRef> refs(columns);
    std::vector<Sink> sinks(sinks_of_table.size());
    for (int32_t chunk = 0; chunk < v.chunks; chunk++)
    {
        const int64_t first = int64_t(chunk) * v.chunk_rows;
        for (size_t c = 0; c < columns; c++)
        {
            const std::vector<uint8_t> &f = w.frames[c * size_t(v.chunks) + size_t(chunk)];
            refs[c] = {f.data(), f.size()};
        }
        for (size_t i = 0; i < sinks.size(); i++)
        {
            sinks[i] = sinks_of_table[i];
            sinks[i].base += first * sinks[i].stride;
        }
        ChunkJob job;
        job.rows = int32_t(std::min<int64_t>(v.chunk_rows, v.rows - first));
        job.take = job.rows;
        job.frames = refs.data();
        job.sinks = sinks.data();
        job.sink_count = int32_t(sinks.size());
        decode_chunk(reader, job, scratch);
    }
}

inline void report(const std::string &name, int64_t rows, double seconds, size_t bytes)
{
    std::printf("bench %-12s %10.1f Mrows/s  (%.1f ms for %lld rows, %zu bytes)\n", name.c_str(), double(rows) / seconds / 1e6,
                seconds * 1e3, static_cast<long long>(rows), bytes);
}

inline void bench_bars(const std::string &dir, int64_t rows)
{
    const int32_t chunk_rows = 131072;
    Column t = instant_column("timestamp"), close = integer_column("close", 8, true, PER_BLOCK),
           open = integer_column("open", 8, true, PER_BLOCK), high = integer_column("high", 8, true, PER_BLOCK),
           low = integer_column("low", 8, true, PER_BLOCK), volume = integer_column("volume", 8, true, PER_BLOCK);
    // A bar's timestamp steps from the previous one plus an interval; an open steps from the previous close; a high is a
    // step above the larger of open and close and a low a step below the smaller, at their own row.
    anchor(t, 0, ANCHOR_VALUE, NO_ANCHOR, 1, 1, 60000, 60000);
    t.zigzag = 1;
    anchor(close, 1);
    close.zigzag = 1;
    anchor(open, 1);
    open.zigzag = 1;
    anchor(high, 1, ANCHOR_MAX, 2, 0);
    anchor(low, 1, ANCHOR_MIN, 2, 0, -1);
    std::vector<Data> data(6);
    data[0].ints = dump_of<int64_t>(dir + "/bars/timestamp.bin", rows);
    const char *names[] = {"close", "open", "high", "low", "volume"};
    for (int i = 0; i < 5; i++)
        data[size_t(i) + 1].doubles = dump_of<double>(dir + "/bars/" + names[i] + ".bin", rows);
    const Table table = table_of({t, close, open, high, low, volume}, 0);
    const Written w = write_table(table, data, rows, chunk_rows);
    Codec reader = prepare(table);
    parse_model(reader, w.model.data(), w.model.size());
    size_t bytes = 0;
    for (const auto &f : w.frames)
        bytes += f.size();
    std::vector<int64_t> block(size_t(rows) * 6);
    std::vector<Slot> slots;
    for (int c = 0; c < 6; c++)
        slots.push_back(Slot{c, SLOT_I64, c * 8, 1});
    report("bars int64", rows, best_seconds([&] { decode_table(reader, w, {Sink{reinterpret_cast<uint8_t *>(block.data()), 48, slots.data(), 6}}); }), bytes);
    for (int c = 1; c < 6; c++)
        slots[size_t(c)].type = SLOT_F64;
    report("bars float64", rows, best_seconds([&] { decode_table(reader, w, {Sink{reinterpret_cast<uint8_t *>(block.data()), 48, slots.data(), 6}}); }), bytes);
}

inline void bench_ticks(const std::string &dir, int64_t rows)
{
    const int32_t chunk_rows = 131072;
    Column t = instant_column("timestamp"), side = integer_column("side", 1, false), trades = integer_column("trades", 4, false),
           price = integer_column("price", 8, true, 2), quantity = integer_column("quantity", 8, true, 3);
    t.instant_unit = INSTANT_MICROSECOND;
    anchor(t, 0);
    modelled(t, TOKEN_SIZE_CLASS, 1, 10);
    feature(t, TRANSFORM_CLASS, 0, 9, 1, 0, 3);
    feature(t, TRANSFORM_CLASS, 0, 9, 2, 0, 3);
    modelled(side, TOKEN_DIRECT, 1, 10, 0, 4);
    for (int offset = 0; offset <= 4; offset++)
        feature(side, TRANSFORM_SAME, 0, 2, 1, offset);
    feature(side, TRANSFORM_VALUE, 1, 2, 1);
    modelled(trades, TOKEN_SIZE_CLASS, 1, 10);
    feature(trades, TRANSFORM_SAME, 0, 2, 1);
    feature(trades, TRANSFORM_SAME, 0, 2, -1);
    feature(trades, TRANSFORM_VALUE, 1, 2, 0);
    anchor(price, 3);
    price.zigzag = 1;
    modelled(price, TOKEN_SIZE_CLASS, 3, 10, 1);
    feature(price, TRANSFORM_VALUE, 1, 2, 0);
    feature(price, TRANSFORM_VALUE, 1, 2, 1);
    feature(price, TRANSFORM_SAME, 0, 2, 1);
    feature(price, TRANSFORM_CLASS, 3, 5, 1);
    feature(price, TRANSFORM_VALUE, 2, 3, 1);
    modelled(quantity, TOKEN_RANK, 3, 11);
    feature(quantity, TRANSFORM_VALUE, 2, 8, 0);
    feature(quantity, TRANSFORM_SAME, 0, 2, 1);
    feature(quantity, TRANSFORM_SAME, 0, 2, -1);
    std::vector<Data> data(5);
    data[0].ints = dump_of<int64_t>(dir + "/ticks/timestamp.bin", rows);
    data[1].ints = dump_of<int64_t>(dir + "/ticks/side.bin", rows);
    data[2].ints = dump_of<int64_t>(dir + "/ticks/trades.bin", rows);
    data[3].doubles = dump_of<double>(dir + "/ticks/price.bin", rows);
    data[4].doubles = dump_of<double>(dir + "/ticks/quantity.bin", rows);
    const Table table = table_of({t, side, trades, price, quantity}, 0);
    const Written w = write_table(table, data, rows, chunk_rows);
    Codec reader = prepare(table);
    parse_model(reader, w.model.data(), w.model.size());
    size_t bytes = 0;
    for (const auto &f : w.frames)
        bytes += f.size();
    std::vector<std::vector<int64_t>> arrays(5, std::vector<int64_t>(size_t(rows)));
    std::vector<Slot> slots;
    std::vector<Sink> sinks;
    slots.reserve(5);
    for (int c = 0; c < 5; c++)
    {
        slots.push_back(Slot{c, SLOT_I64, 0, 1});
        sinks.push_back(Sink{reinterpret_cast<uint8_t *>(arrays[size_t(c)].data()), 8, &slots.back(), 1});
    }
    report("ticks int64", rows, best_seconds([&] { decode_table(reader, w, sinks); }), bytes);
    // The side as one byte and the trade count as four, the types the declaration states.
    std::vector<uint8_t> sides(static_cast<size_t>(rows));
    std::vector<uint32_t> counts(static_cast<size_t>(rows));
    slots[1] = Slot{1, SLOT_U8, 0, 1};
    slots[2] = Slot{2, SLOT_U32, 0, 1};
    sinks[1] = Sink{sides.data(), 1, &slots[1], 1};
    sinks[2] = Sink{reinterpret_cast<uint8_t *>(counts.data()), 4, &slots[2], 1};
    report("ticks narrow", rows, best_seconds([&] { decode_table(reader, w, sinks); }), bytes);
}

inline void bench(const std::string &dir)
{
    const char *cap = std::getenv("CCF_BENCH_ROWS");
    const int64_t rows = cap ? std::atoll(cap) : 2000000;
    const char *only = std::getenv("CCF_BENCH_ONLY");
    if (!only || std::string(only) == "bars")
        bench_bars(dir, rows);
    if (!only || std::string(only) == "ticks")
        bench_ticks(dir, rows);
}

} // namespace ccf::test
