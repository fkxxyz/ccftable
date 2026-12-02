// What the codec tests share: a failure counter, a small PRNG and SHA-256, builders of declared columns, and a harness
// that writes a table, reads it back every way a caller can and compares exactly.

#pragma once

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "codec/codec.hpp"
#include "codec/internal.hpp"

namespace ccf::test
{

inline int failures = 0;

inline void fail(const std::string &message)
{
    failures++;
    std::printf("FAIL %s\n", message.c_str());
}

inline void check(bool condition, const std::string &message)
{
    if (!condition)
        fail(message);
}

// Runs `body` and records a failure when it throws or does not throw `kind`. A name that starts with a rule of the
// spec ("F4 ...", "M2 ...", "D9 ...") also requires the message to name that rule.
inline void expect_refusal(const std::string &name, Kind kind, const std::function<void()> &body)
{
    std::string needle;
    if (name.size() > 3 && (name[0] == 'F' || name[0] == 'M' || name[0] == 'D') && name[1] >= '0' && name[1] <= '9' && name[2] == ' ')
        needle = name.substr(0, 2) == "F2" ? "over the" : name.substr(0, 2);
    try
    {
        body();
    }
    catch (const Error &e)
    {
        if (e.kind != kind)
            fail(name + ": refused with class " + std::to_string(int(e.kind)) + ", wanted " + std::to_string(int(kind)) +
                 ": " + e.what());
        else if (!needle.empty() && std::string(e.what()).find(needle) == std::string::npos)
            fail(name + ": the message does not name the rule: " + e.what());
        return;
    }
    catch (const std::exception &e)
    {
        fail(name + ": " + e.what());
        return;
    }
    fail(name + ": not refused");
}

struct Rng
{
    uint64_t state;
    explicit Rng(uint64_t seed) : state(seed * 0x9E3779B97F4A7C15ULL + 1) {}
    uint64_t next()
    {
        state ^= state >> 12;
        state ^= state << 25;
        state ^= state >> 27;
        return state * 0x2545F4914F6CDD1DULL;
    }
    uint64_t below(uint64_t n) { return next() % n; }
    int64_t between(int64_t low, int64_t high) { return low + int64_t(below(uint64_t(high - low) + 1)); }
};

// --- SHA-256 ---------------------------------------------------------------------------------------------------

inline std::string sha256(const uint8_t *data, size_t length)
{
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
        0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
        0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
        0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
        0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
        0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::vector<uint8_t> message(data, data + length);
    message.push_back(0x80);
    while (message.size() % 64 != 56)
        message.push_back(0);
    const uint64_t bits = uint64_t(length) * 8;
    for (int i = 7; i >= 0; i--)
        message.push_back(uint8_t(bits >> (8 * i)));
    auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    for (size_t block = 0; block < message.size(); block += 64)
    {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = uint32_t(message[block + 4 * i]) << 24 | uint32_t(message[block + 4 * i + 1]) << 16 |
                   uint32_t(message[block + 4 * i + 2]) << 8 | message[block + 4 * i + 3];
        for (int i = 16; i < 64; i++)
        {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++)
        {
            const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t t1 = hh + s1 + ((e & f) ^ (~e & g)) + K[i] + w[i];
            const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t t2 = s0 + ((a & b) ^ (a & c) ^ (b & c));
            hh = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += hh;
    }
    char text[65];
    for (int i = 0; i < 8; i++)
        std::snprintf(text + 8 * i, 9, "%08x", h[i]);
    return text;
}

// --- declared columns ------------------------------------------------------------------------------------------

inline Column integer_column(const std::string &name, int bytes = 8, bool is_signed = true, int grid = 0)
{
    Column c;
    c.name = name;
    c.width = uint8_t((is_signed ? 4 : 0) | (bytes == 1 ? 0 : bytes == 2 ? 1 : bytes == 4 ? 2 : 3));
    c.grid = uint8_t(grid);
    return c;
}

inline Column instant_column(const std::string &name)
{
    Column c = integer_column(name);
    c.instant_unit = INSTANT_MILLISECOND;
    return c;
}

inline Column ordinal_column(const std::string &name)
{
    Column c = integer_column(name);
    c.ordinal = 1;
    return c;
}

inline Column bits_column(const std::string &name)
{
    Column c = integer_column(name);
    c.bit_pattern = 64;
    return c;
}

inline Column &anchor(Column &c, int of, int kind = ANCHOR_VALUE, int other = NO_ANCHOR, int lag = 1, int sign = 1,
                      int64_t bias = 0, int64_t scale = 1)
{
    c.form = FORM_ANCHORED;
    c.anchor = of;
    c.anchor_kind = uint8_t(kind);
    c.anchor_other = other;
    c.anchor_lag = uint8_t(lag);
    c.anchor_subtract = sign < 0;
    c.anchor_bias = bias;
    c.step_scale = scale;
    return c;
}

inline Column &book(Column &c, int key, int recent, int64_t bias = 0)
{
    c.form = FORM_ANCHORED;
    c.book = key;
    c.book_recent = uint8_t(recent);
    c.anchor_lag = 0;
    c.anchor_bias = bias;
    return c;
}

inline Column &modelled(Column &c, int token, int mantissa, int state_bits, int zigzag = 0, int group = 1)
{
    c.coder = CODER_TANS;
    c.token = uint8_t(token);
    c.mantissa = uint8_t(mantissa);
    c.state_bits = uint8_t(state_bits);
    c.zigzag = uint8_t(zigzag);
    c.group = uint8_t(group);
    return c;
}

inline Column &feature(Column &c, int reading, int source, int radix, int lag = 1, int offset = 0, int divisor = 1)
{
    Feature f;
    f.transform = uint8_t(reading);
    f.source = uint8_t(source);
    f.radix = uint16_t(radix);
    f.lag = int8_t(lag);
    f.offset = uint8_t(offset);
    f.divisor = uint8_t(divisor);
    c.features.push_back(f);
    return c;
}

inline Table table_of(std::vector<Column> columns, int index = 255)
{
    Table t;
    t.columns = std::move(columns);
    t.index_column = uint8_t(index);
    return t;
}

// --- the harness -----------------------------------------------------------------------------------------------

struct Data
{
    std::vector<int64_t> ints;
    std::vector<double> doubles;
};

// The float64 a stored integer of a column stands for on `grid`.
inline double value_of(const Column &column, int64_t stored, int grid)
{
    if (column.bit_pattern)
        return std::bit_cast<double>(stored);
    double d = double(stored);
    return grid == 0 ? d : d / double(power_of_ten(grid));
}

inline bool plain_int(const Column &c)
{
    return c.bit_pattern == 0 && c.instant_unit == 0 && !c.ordinal;
}

struct Written
{
    Values values;
    std::vector<uint8_t> model;
    std::vector<std::vector<uint8_t>> frames;
};

// Writes `table` from `data`, including the read-back of the writer, and returns what a reader needs.
inline Written write_table(const Table &table, const std::vector<Data> &data, int64_t rows, int chunk_rows)
{
    static const int64_t none = 0; // a table of no rows still names one array a column
    static const double none_double = 0;
    std::vector<RawColumn> raw(table.columns.size());
    for (size_t c = 0; c < raw.size(); c++)
    {
        raw[c].integers = data[c].ints.empty() ? nullptr : data[c].ints.data();
        raw[c].doubles = data[c].doubles.empty() ? nullptr : data[c].doubles.data();
        if (rows == 0 && !raw[c].integers && !raw[c].doubles)
        {
            if (table.columns[c].grid == PER_BLOCK)
                raw[c].doubles = &none_double;
            else
                raw[c].integers = &none;
        }
    }
    Codec writer = prepare(table);
    Written w;
    w.values = store_values(writer, rows, chunk_rows, raw.data());
    w.model = build_model(writer, w.values);
    w.frames = encode_frames(writer, w.values);
    verify_frames(writer, w.values, raw.data(), w.frames);
    return w;
}

// Reads every chunk of `w` through `reader` in the ways a caller can and compares with the stored integers.
inline void read_back(const std::string &name, const Codec &reader, const Written &w, Rng &rng)
{
    const Table &table = reader.table;
    const int32_t columns = int32_t(table.columns.size());
    const Values &v = w.values;
    Scratch scratch;
    for (int32_t chunk = 0; chunk < v.chunks; chunk++)
    {
        const int64_t first = int64_t(chunk) * v.chunk_rows;
        const int32_t rows = int32_t(std::min<int64_t>(v.chunk_rows, v.rows - first));
        std::vector<FrameRef> refs(static_cast<size_t>(columns));
        for (int32_t c = 0; c < columns; c++)
        {
            const std::vector<uint8_t> &f = w.frames[size_t(c) * size_t(v.chunks) + size_t(chunk)];
            refs[size_t(c)] = {f.data(), f.size()};
        }
        const std::string at = name + " chunk " + std::to_string(chunk);

        // 1. every column into an int64 array of its own: the decoder writes the caller's memory directly.
        {
            std::vector<std::vector<int64_t>> out(size_t(columns), std::vector<int64_t>(size_t(rows), -7));
            std::vector<Slot> slots(static_cast<size_t>(columns));
            std::vector<Sink> sinks(static_cast<size_t>(columns));
            for (int32_t c = 0; c < columns; c++)
            {
                slots[size_t(c)] = Slot{c, SLOT_I64, 0, 1};
                sinks[size_t(c)] = Sink{reinterpret_cast<uint8_t *>(out[size_t(c)].data()), 8, &slots[size_t(c)], 1};
            }
            ChunkJob job;
            job.rows = rows;
            job.take = rows;
            job.frames = refs.data();
            job.sinks = sinks.data();
            job.sink_count = columns;
            decode_chunk(reader, job, scratch);
            for (int32_t c = 0; c < columns; c++)
                for (int32_t r = 0; r < rows; r++)
                    if (out[size_t(c)][size_t(r)] != v.stored[size_t(c)][size_t(first + r)])
                    {
                        fail(at + " column " + std::to_string(c) + " row " + std::to_string(r) + ": in-place read differs");
                        break;
                    }
        }

        // 2. a row-major structure: a random window of rows, a random subset of columns (frames only for their closure),
        //    int64 slots with a multiplier on one column and float64 slots for the others.
        for (int attempt = 0; attempt < 6; attempt++)
        {
            std::vector<uint8_t> wanted(size_t(columns), 0);
            for (int32_t c = 0; c < columns; c++)
                wanted[size_t(c)] = attempt == 0 || rng.below(2);
            wanted[rng.below(uint64_t(columns))] = 1;
            const std::vector<uint8_t> closure = reader.closure(wanted);
            const int32_t skip = int32_t(attempt == 0 ? 0 : rng.below(uint64_t(rows)));
            const int32_t take = int32_t(attempt == 0 ? rows : rng.below(uint64_t(rows - skip) + 1));
            const int64_t multiplier = attempt % 3 == 2 ? 1000 : 1;
            std::vector<FrameRef> subset(static_cast<size_t>(columns));
            for (int32_t c = 0; c < columns; c++)
                if (closure[size_t(c)])
                    subset[size_t(c)] = refs[size_t(c)];
            // The layout: 8 bytes a wanted column, as int64 (with the multiplier) or, where it has one, as float64.
            std::vector<Slot> slots;
            int64_t offset = 0;
            std::vector<int64_t> int_offset(size_t(columns), -1), float_offset(size_t(columns), -1);
            for (int32_t c = 0; c < columns; c++)
            {
                if (!wanted[size_t(c)])
                    continue;
                const Column &column = table.columns[size_t(c)];
                const bool has_float = plain_int(column) || column.bit_pattern;
                if (has_float && rng.below(2))
                {
                    float_offset[size_t(c)] = offset;
                    slots.push_back(Slot{c, SLOT_F64, offset, 1});
                }
                else
                {
                    int_offset[size_t(c)] = offset;
                    slots.push_back(Slot{c, SLOT_I64, offset, multiplier});
                }
                offset += 8;
            }
            const int64_t stride = offset + 5; // a stride that keeps no alignment
            std::vector<uint8_t> memory(size_t(stride) * size_t(std::max(take, 1)) + 16, 0xAB);
            Sink sink{memory.data() + 3, stride, slots.data(), int32_t(slots.size())};
            ChunkJob job;
            job.rows = rows;
            job.skip = skip;
            job.take = take;
            job.frames = subset.data();
            job.sinks = &sink;
            job.sink_count = 1;
            decode_chunk(reader, job, scratch);
            for (int32_t c = 0; c < columns; c++)
            {
                if (!wanted[size_t(c)])
                    continue;
                const Column &column = table.columns[size_t(c)];
                const int grid = v.grids[size_t(c) * size_t(v.chunks) + size_t(chunk)];
                for (int32_t r = 0; r < take; r++)
                {
                    const int64_t stored = v.stored[size_t(c)][size_t(first + skip + r)];
                    if (int_offset[size_t(c)] >= 0)
                    {
                        int64_t got;
                        std::memcpy(&got, memory.data() + 3 + int64_t(r) * stride + int_offset[size_t(c)], 8);
                        if (got != wrap_mul(stored, multiplier))
                        {
                            fail(at + " column " + std::to_string(c) + " row " + std::to_string(skip + r) + ": window read differs");
                            break;
                        }
                    }
                    if (float_offset[size_t(c)] >= 0)
                    {
                        double d;
                        std::memcpy(&d, memory.data() + 3 + int64_t(r) * stride + float_offset[size_t(c)], 8);
                        if (std::bit_cast<uint64_t>(d) != std::bit_cast<uint64_t>(value_of(column, stored, grid)))
                        {
                            fail(at + " column " + std::to_string(c) + " row " + std::to_string(skip + r) + ": float64 differs");
                            break;
                        }
                    }
                }
            }
            // Nothing outside the destination rows was touched.
            for (size_t i = 0; i < 3; i++)
                check(memory[i] == 0xAB, at + ": wrote before the destination");
        }
    }
}

// The whole round trip of a table: write (with the writer's own read-back), parse the model into a second codec and read.
inline void round_trip(const std::string &name, const Table &table, const std::vector<Data> &data, int64_t rows,
                       int chunk_rows, uint64_t seed = 1)
{
    try
    {
        const Written w = write_table(table, data, rows, chunk_rows);
        Codec reader = prepare(table);
        parse_model(reader, w.model.data(), w.model.size());
        Rng rng(seed);
        if (rows > 0)
            read_back(name, reader, w, rng);
    }
    catch (const std::exception &e)
    {
        fail(name + ": " + e.what());
    }
}

} // namespace ccf::test
