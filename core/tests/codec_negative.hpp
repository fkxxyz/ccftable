// Refusals: every rule of the frame, the model and the declaration the codec checks, each with one crafted input.

#pragma once

#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

#include "codec_cases.hpp"

namespace ccf::test
{

using Bytes = std::vector<uint8_t>;

// The decompressed body of a frame, and a frame of a body.
inline Bytes body_of(const Bytes &frame)
{
    auto zstd = make_decompressor();
    Buffer<uint8_t> out;
    const size_t length = open_frame(*zstd, FrameRef{frame.data(), frame.size()}, size_t(1) << 28, out, "test");
    return Bytes(out.data(), out.data() + length);
}

inline Bytes frame_of(const Bytes &body)
{
    return compress_frame(body.data(), body.size());
}

// Decodes a chunk of `rows` rows from `frames` (one per column, empty for none) into every column as int64.
inline void decode_all(const Codec &reader, const std::vector<Bytes> &frames, int32_t rows, size_t first_sink = 0)
{
    const size_t columns = frames.size();
    std::vector<FrameRef> refs(columns);
    std::vector<std::vector<int64_t>> out(columns, std::vector<int64_t>(size_t(rows)));
    std::vector<Slot> slots(columns);
    std::vector<Sink> sinks(columns);
    for (size_t c = 0; c < columns; c++)
    {
        if (!frames[c].empty())
            refs[c] = FrameRef{frames[c].data(), frames[c].size()};
        slots[c] = Slot{int32_t(c), SLOT_I64, 0, 1};
        sinks[c] = Sink{reinterpret_cast<uint8_t *>(out[c].data()), 8, &slots[c], 1};
    }
    ChunkJob job;
    job.rows = rows;
    job.take = rows;
    job.frames = refs.data();
    job.sinks = sinks.data() + first_sink;
    job.sink_count = int32_t(columns - first_sink);
    Scratch scratch;
    decode_chunk(reader, job, scratch);
}

// A modelled column over one earlier column, written and ready to be damaged.
struct Fixture
{
    Table table;
    Written w;
    int32_t rows;
    Codec reader;
    std::vector<Bytes> frames; // chunk 0, one a column

    Fixture(std::vector<Column> columns, std::vector<Data> data, int32_t row_count)
        : table(table_of(std::move(columns))), w(write_table(table, data, row_count, row_count)), rows(row_count),
          reader(prepare(table))
    {
        parse_model(reader, w.model.data(), w.model.size());
        for (size_t c = 0; c < table.columns.size(); c++)
            frames.push_back(w.frames[c]);
    }
};

inline Fixture small_fixture(int32_t rows, int zero_x = 0, int constant_y = 0)
{
    Rng rng{9};
    Column x = integer_column("x", 1, false), y = ordinal_column("y");
    modelled(y, TOKEN_SIZE_CLASS, 1, 4);
    feature(y, TRANSFORM_VALUE, 0, 2, 0);
    return Fixture({x, y},
                   {ints_of(rows, [&](int64_t) { return zero_x ? 0 : int64_t(rng.below(2)); }),
                    ints_of(rows, [&](int64_t) { return constant_y ? 0 : int64_t(rng.below(6)); })},
                   rows);
}

inline void refuses_frame(const std::string &name, const Fixture &f, size_t column, const Bytes &body)
{
    std::vector<Bytes> frames = f.frames;
    frames[column] = frame_of(body);
    expect_refusal(name, Kind::Format, [&] { decode_all(f.reader, frames, f.rows); });
}

inline void case_negative_tans_frames()
{
    const int32_t rows = 40;
    const Fixture f = small_fixture(rows);
    const Bytes good = body_of(f.frames[1]);
    {
        // The undamaged frame decodes: the cases below differ from it by one change.
        try
        {
            decode_all(f.reader, f.frames, rows);
        }
        catch (const std::exception &e)
        {
            fail(std::string("fixture does not decode: ") + e.what());
        }
    }
    auto lane_len = [&](const Bytes &b, int l) {
        uint32_t v;
        std::memcpy(&v, b.data() + 4 + 4 * l, 4);
        return v;
    };
    auto set_lane_len = [&](Bytes &b, int l, uint32_t v) { std::memcpy(b.data() + 4 + 4 * l, &v, 4); };
    Bytes b;
    b = good, b.resize(30);
    refuses_frame("F1 a body under 40 bytes", f, 1, b);
    b = good, b[2] = 0;
    refuses_frame("form 0 in a tans column", f, 1, b);
    b = good, b[2] = 2;
    refuses_frame("form 2 in a tans column", f, 1, b);
    b = good, b[3] = 1;
    refuses_frame("reserved byte", f, 1, b);
    b = good, b[0] = 3;
    refuses_frame("grid differs from the declaration", f, 1, b);
    b = good, set_lane_len(b, 0, lane_len(good, 0) + 1);
    refuses_frame("F3 a lane longer than the body", f, 1, b);
    b = good, set_lane_len(b, 0, 0xFFFFFFFFu), set_lane_len(b, 1, 0xFFFFFFFFu);
    refuses_frame("F3 lane lengths that wrap a 32-bit sum", f, 1, b);
    b = good, b.push_back(0);
    refuses_frame("F3 a body longer than its lanes", f, 1, b);
    {
        // One symbol in every context: the state never changes, so an initial state other than 0 ends there.
        const Fixture constant = small_fixture(rows, 0, 1);
        b = body_of(constant.frames[1]);
        b[40] ^= 0x01;
        refuses_frame("F4 an initial state that does not end at 0", constant, 1, b);
    }
    {
        // Lane 0 loses its 8 zero bytes: it consumes more than 8 * length - 64 bits.
        b = good;
        const uint32_t n0 = lane_len(good, 0);
        b.erase(b.begin() + 40 + n0 - 8, b.begin() + 40 + n0);
        set_lane_len(b, 0, n0 - 8);
        refuses_frame("F4 a lane that reads past its bits", f, 1, b);
    }
    {
        // A lane too short for its initial state.
        b = good;
        const uint32_t n0 = lane_len(good, 0);
        b.erase(b.begin() + 40 + 3, b.begin() + 40 + n0);
        set_lane_len(b, 0, 3);
        refuses_frame("F4 a lane shorter than 9 bytes", f, 1, b);
    }
    {
        // F2: a declared content size above 72 + 8 * steps is refused before decompressing.
        b = good;
        b.resize(size_t(72) + 8 * size_t(rows) + 1, 0);
        refuses_frame("F2 content size over the bound", f, 1, b);
    }
    {
        // D9: a column that reads another column with no frame for it.
        std::vector<Bytes> frames = f.frames;
        frames[0].clear();
        expect_refusal("D9 missing feature source", Kind::Format, [&] { decode_all(f.reader, frames, rows, 1); });
    }
    {
        // F6: a step lands in a context the model leaves unused. The model was built from an all-zero x, so the context
        // of x = 1 holds no symbol; a frame of ones for x leads the decode there.
        const Fixture zeros = small_fixture(rows, 1);
        Fixture ones = small_fixture(rows, 0);
        std::vector<Bytes> frames = zeros.frames;
        Bytes one_body(size_t(12 + rows), 0);
        one_body[1] = 1, one_body[2] = FRAME_PLANES;
        for (int i = 0; i < rows; i++)
            one_body[size_t(12 + i)] = 1;
        frames[0] = frame_of(one_body);
        expect_refusal("F6 a step in an unused context", Kind::Format, [&] { decode_all(zeros.reader, frames, rows); });
    }
    {
        // A lane without steps has length 0 and base 0: a one-row chunk has lanes 1 and 2 empty.
        const Fixture one = small_fixture(1);
        const Bytes ok = body_of(one.frames[1]);
        b = ok, b.push_back(0), set_lane_len(b, 1, 1);
        refuses_frame("an empty lane with a length", one, 1, b);
        b = ok;
        const int64_t base = 5;
        std::memcpy(b.data() + 16 + 8 * 2, &base, 8);
        refuses_frame("an empty lane with a base", one, 1, b);
    }
}

inline void case_negative_planes_frames()
{
    const int32_t rows = 40;
    const Fixture f = small_fixture(rows);
    const Bytes good = body_of(f.frames[0]);
    Bytes b;
    b = good, b[1] = 0;
    refuses_frame("plane width 0", f, 0, b);
    b = good, b[1] = 9;
    refuses_frame("plane width 9", f, 0, b);
    b = good, b.push_back(0);
    refuses_frame("planes longer than 12 + width * rows", f, 0, b);
    b = good, b.pop_back();
    refuses_frame("planes shorter than 12 + width * rows", f, 0, b);
    b = good, b[2] = 1;
    refuses_frame("form 1 in a planes column", f, 0, b);
    b = good, b[2] = 3;
    refuses_frame("an unknown form", f, 0, b);
    b = good, b[3] = 7;
    refuses_frame("reserved byte", f, 0, b);
    b = good, b[0] = 2;
    refuses_frame("grid differs from the declaration", f, 0, b);
    b = Bytes(21, 0), b[2] = FRAME_STEP;
    refuses_frame("a step frame of 21 bytes", f, 0, b);
    b = Bytes(19, 0), b[2] = FRAME_STEP;
    refuses_frame("a step frame of 19 bytes", f, 0, b);
    b = Bytes(8, 0);
    refuses_frame("a body under 12 bytes", f, 0, b);
    b = Bytes(2, 0);
    refuses_frame("a body under its head", f, 0, b);
    {
        // x is one unsigned byte: a stored integer of 300 does not fit it.
        b = Bytes(size_t(12 + 2 * rows), 0);
        b[1] = 2, b[2] = FRAME_PLANES;
        b[12] = 44, b[12 + rows] = 1;
        refuses_frame("a stored integer outside the declared bytes", f, 0, b);
        // A step frame of the same value.
        b = Bytes(20, 0);
        b[2] = FRAME_STEP;
        const int64_t start = -1;
        std::memcpy(b.data() + 4, &start, 8);
        refuses_frame("a step frame outside the declared bytes", f, 0, b);
    }
    {
        // A declared content size over 12 + 8n.
        b = Bytes(size_t(12 + 8 * rows) + 1, 0);
        refuses_frame("content size over the planes bound", f, 0, b);
    }
}

inline void case_negative_zstd()
{
    const int32_t rows = 40;
    const Fixture f = small_fixture(rows);
    const Bytes body = body_of(f.frames[0]);
    auto refuses = [&](const std::string &name, const Bytes &frame) {
        std::vector<Bytes> frames = f.frames;
        frames[0] = frame;
        expect_refusal(name, Kind::Format, [&] { decode_all(f.reader, frames, rows); });
    };
    auto compress = [&](const std::function<void(ZSTD_CCtx *)> &set) {
        ZSTD_CCtx *cctx = ZSTD_createCCtx();
        set(cctx);
        Bytes out(ZSTD_compressBound(body.size()));
        const size_t n = ZSTD_compress2(cctx, out.data(), out.size(), body.data(), body.size());
        out.resize(n);
        ZSTD_freeCCtx(cctx);
        return out;
    };
    refuses("no content checksum", compress([](ZSTD_CCtx *c) { ZSTD_CCtx_setParameter(c, ZSTD_c_checksumFlag, 0); }));
    {
        // Content size not declared: the stream interface with no pledged size.
        ZSTD_CCtx *cctx = ZSTD_createCCtx();
        ZSTD_CCtx_setParameter(cctx, ZSTD_c_checksumFlag, 1);
        Bytes out(ZSTD_compressBound(body.size()));
        ZSTD_outBuffer o{out.data(), out.size(), 0};
        ZSTD_inBuffer first{body.data(), body.size() / 2, 0}, rest{body.data() + body.size() / 2, body.size() - body.size() / 2, 0};
        ZSTD_compressStream2(cctx, &o, &first, ZSTD_e_continue);
        ZSTD_compressStream2(cctx, &o, &rest, ZSTD_e_end);
        out.resize(o.pos);
        ZSTD_freeCCtx(cctx);
        refuses("no declared content size", out);
    }
    {
        Bytes frame = f.frames[0];
        frame.push_back(0);
        refuses("a byte after the frame", frame);
        frame = f.frames[0];
        frame.pop_back();
        refuses("a truncated frame", frame);
        frame = f.frames[0];
        frame.back() ^= 0xff;
        refuses("a damaged checksum", frame);
        frame = f.frames[0];
        frame.insert(frame.end(), f.frames[0].begin(), f.frames[0].end());
        refuses("two frames", frame);
    }
    refuses("an empty frame", Bytes{});
    refuses("garbage", Bytes(64, 0x5a));
    {
        // A skippable frame.
        Bytes skippable = {0x50, 0x2a, 0x4d, 0x18, 0x04, 0, 0, 0, 1, 2, 3, 4};
        refuses("a skippable frame", skippable);
    }
    {
        // A frame header that asks for a window of 2^27 (descriptor 0x88), a 2-byte content size of 300 and a checksum,
        // then a raw block: the window is refused before anything is read.
        Bytes frame = {0x28, 0xb5, 0x2f, 0xfd, 0x44 /* size flag 1, checksum */, 0x88, 0x2c, 0x00};
        const uint32_t block = (300u << 3) | 1u;
        frame.push_back(uint8_t(block)), frame.push_back(uint8_t(block >> 8)), frame.push_back(uint8_t(block >> 16));
        frame.insert(frame.end(), 300, 0);
        frame.insert(frame.end(), 4, 0);
        refuses("a window over 2^23", frame);
    }
}

inline void case_negative_model()
{
    const Fixture f = small_fixture(40);
    // The fixture's column has 2 contexts, 16 slots and an alphabet of 136 symbols.
    auto model_refused = [&](const std::string &name, const Bytes &blob) {
        Codec reader = prepare(f.table);
        expect_refusal(name, Kind::Format, [&] { parse_model(reader, blob.data(), blob.size()); });
    };
    const Bytes good = {1, 0, 15, 1, 0, 15};
    {
        Codec reader = prepare(f.table);
        try
        {
            parse_model(reader, good.data(), good.size());
        }
        catch (const std::exception &e)
        {
            fail(std::string("the valid model is refused: ") + e.what());
        }
    }
    Bytes b;
    model_refused("M3 a varint cut by the end", Bytes{1, 0, 15, 1, 0});
    model_refused("M3 a varint that is not canonical", Bytes{0x81, 0x00, 1, 0, 15, 1, 0, 15});
    model_refused("M3 a varint of 2^64 or more", Bytes{1, 0, 15, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02});
    model_refused("M3 a varint over 10 bytes", Bytes{1, 0, 15, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01});
    model_refused("M2 more symbols than the alphabet", Bytes{0x89, 0x01, 0, 15, 1, 0, 15});
    model_refused("M2 a symbol past the alphabet", Bytes{2, 0, 7, 0x87, 0x01, 7, 1, 0, 15});
    model_refused("M2 a gap of the alphabet or more", Bytes{2, 0, 7, 0xC8, 0x01, 7, 1, 0, 15});
    model_refused("M5 frequencies that do not sum to the slots", Bytes{1, 0, 14, 1, 0, 15});
    model_refused("M5 a frequency over the slots", Bytes{1, 0, 16, 1, 0, 15});
    model_refused("M4 a symbol of 62 extra bits", Bytes{1, 0x87, 0x01, 15, 1, 0, 15});
    b = good, b.push_back(0);
    model_refused("M6 a byte after the model", b);
    model_refused("M7 more contexts than bytes", Bytes{0});
    model_refused("an empty model for a modelled column", Bytes{});
    {
        // M1 on a rank column.
        Column y = ordinal_column("y");
        modelled(y, TOKEN_RANK, 1, 4);
        const Table t = table_of({y});
        for (const Bytes &blob : {Bytes{0, 0, 0, 0}, Bytes{1, 4, 0, 0}, Bytes{1, 0}})
        {
            Codec reader = prepare(t);
            expect_refusal("a dictionary of 0 or 1025 entries or cut short", Kind::Format, [&] { parse_model(reader, blob.data(), blob.size()); });
        }
    }
    {
        // A model for a table with no modelled column holds nothing.
        Table t = table_of({integer_column("p")});
        Codec reader = prepare(t);
        expect_refusal("M6 bytes in a model with no modelled column", Kind::Format, [&] {
            const Bytes one = {0};
            parse_model(reader, one.data(), one.size());
        });
        parse_model(reader, nullptr, 0);
    }
}

// What the codec refuses of a declared table (Kind::Schema), and of a write (Kind::Data).
inline void case_negative_declarations()
{
    auto refused = [](const std::string &name, std::vector<Column> columns) {
        expect_refusal(name, Kind::Schema, [&] { prepare(table_of(std::move(columns))); });
    };
    {
        Column a = integer_column("a"), b = integer_column("b");
        anchor(b, 1, ANCHOR_MAX, 1, 0); // an `other` that is the column itself
        refused("anchor other naming the column itself", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        anchor(b, 1, ANCHOR_VALUE, NO_ANCHOR, 0); // lag 0 on itself
        refused("anchor on itself at lag 0", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        anchor(b, 1, ANCHOR_MAX, 0, 1); // a self anchor that is not by value
        refused("self anchor by max", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        anchor(a, 1);
        refused("anchor on a later column", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        modelled(b, TOKEN_SIZE_CLASS, 4, 10);
        refused("mantissa 4", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        modelled(b, TOKEN_SIZE_CLASS, 1, 13);
        refused("state_bits 13", {a, b});
        modelled(b, TOKEN_SIZE_CLASS, 1, 0);
        refused("state_bits 0", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        modelled(b, TOKEN_SIZE_CLASS, 1, 10);
        feature(b, TRANSFORM_VALUE, 0, 300, 1);
        refused("external value feature of radix 300", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        modelled(b, TOKEN_SIZE_CLASS, 1, 10);
        feature(b, TRANSFORM_VALUE, 0, 256, 1);
        feature(b, TRANSFORM_VALUE, 0, 256, 0);
        feature(b, TRANSFORM_CLASS, 0, 2, 0);
        refused("contexts over 65,536", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        modelled(b, TOKEN_SIZE_CLASS, 1, 12);
        for (int i = 0; i < 4; i++)
            feature(b, TRANSFORM_VALUE, 0, 256, 1);
        refused("cells over 2^28", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        modelled(b, TOKEN_SIZE_CLASS, 1, 10);
        feature(b, TRANSFORM_SAME, 1, 2, 1);
        refused("a same reading of the column itself", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        modelled(b, TOKEN_SIZE_CLASS, 1, 10);
        feature(b, TRANSFORM_VALUE, 1, 4, 0);
        refused("a feature on the column itself at lag 0", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        modelled(b, TOKEN_DIRECT, 1, 10, 1, 4);
        refused("direct with zigzag", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        book(b, 1, 2);
        modelled(b, TOKEN_SIZE_CLASS, 1, 10);
        refused("book keyed by itself", {a, b});
        book(b, 0, 3);
        refused("book recent 3", {a, b});
        book(b, 0, 2);
        b.coder = CODER_PLANES;
        refused("book on planes", {a, b});
    }
    {
        Column a = integer_column("a"), b = integer_column("b");
        b.features.push_back(Feature{});
        refused("planes with a feature", {a, b});
    }
    // A write the codec refuses by value.
    {
        // More symbols than slots in one context: raise state_bits.
        Rng rng{5};
        Column y = ordinal_column("y");
        modelled(y, TOKEN_SIZE_CLASS, 1, 1);
        expect_refusal("normalise with more symbols than slots", Kind::Data, [&] {
            write_table(table_of({y}), {ints_of(30, [&](int64_t i) { return i % 3; })}, 30, 30);
        });
        // A magnitude of 60 bits in a modelled column.
        Column z = ordinal_column("z");
        modelled(z, TOKEN_SIZE_CLASS, 3, 10);
        expect_refusal("a step wider than 57 bits", Kind::Data, [&] {
            write_table(table_of({z}), {ints_of(30, [&](int64_t i) { return i % 2 ? int64_t(1) << 62 : 3; })}, 30, 30);
        });
    }
}

// A multiplier on a column other columns read must not reach what they read (the caller's memory is never an input).
inline void case_multiplier_isolated()
{
    Rng rng{21};
    const int64_t rows = 500;
    Column x = integer_column("x"), y = integer_column("y"), z = ordinal_column("z");
    anchor(y, 0, ANCHOR_VALUE, NO_ANCHOR, 0);
    modelled(z, TOKEN_SIZE_CLASS, 1, 10);
    feature(z, TRANSFORM_VALUE, 0, 8, 1);
    feature(z, TRANSFORM_CLASS, 0, 12, 0);
    Data xd = ints_of(rows, [&](int64_t) { return rng.between(-5, 9000); });
    Data yd = ints_of(rows, [&](int64_t i) { return xd.ints[size_t(i)] + rng.between(0, 200); });
    Data zd = ints_of(rows, [&](int64_t) { return int64_t(rng.below(7)); });
    const Table table = table_of({x, y, z});
    try
    {
        const Written w = write_table(table, {xd, yd, zd}, rows, 500);
        Codec reader = prepare(table);
        parse_model(reader, w.model.data(), w.model.size());
        std::vector<int64_t> out(size_t(rows) * 3);
        // x is multiplied and sits in a stride-8 array of its own: the in-place path must not be taken for it.
        std::vector<int64_t> xs(static_cast<size_t>(rows));
        Slot sx{0, SLOT_I64, 0, 1000}, sy{1, SLOT_I64, 0, 1}, sz{2, SLOT_I64, 0, 1};
        Sink sinks[3] = {{reinterpret_cast<uint8_t *>(xs.data()), 8, &sx, 1},
                         {reinterpret_cast<uint8_t *>(out.data()), 8, &sy, 1},
                         {reinterpret_cast<uint8_t *>(out.data() + rows), 8, &sz, 1}};
        FrameRef refs[3] = {{w.frames[0].data(), w.frames[0].size()},
                            {w.frames[1].data(), w.frames[1].size()},
                            {w.frames[2].data(), w.frames[2].size()}};
        ChunkJob job;
        job.rows = int32_t(rows);
        job.take = int32_t(rows);
        job.frames = refs;
        job.sinks = sinks;
        job.sink_count = 3;
        Scratch scratch;
        decode_chunk(reader, job, scratch);
        for (int64_t i = 0; i < rows; i++)
        {
            check(xs[size_t(i)] == xd.ints[size_t(i)] * 1000, "multiplied column");
            check(out[size_t(i)] == yd.ints[size_t(i)], "a column anchored on a multiplied column");
            check(out[size_t(rows + i)] == zd.ints[size_t(i)], "a column with features on a multiplied column");
        }
        // Slot errors are the caller's: Kind::Argument.
        Slot bad{0, SLOT_U8, 0, 1};
        Sink s0{reinterpret_cast<uint8_t *>(xs.data()), 1, &bad, 1};
        job.sinks = &s0;
        job.sink_count = 1;
        expect_refusal("a slot narrower than the column", Kind::Argument, [&] { decode_chunk(reader, job, scratch); });
    }
    catch (const std::exception &e)
    {
        fail(std::string("multiplier: ") + e.what());
    }
}

// Values that need wrapping arithmetic: the smallest int64 in a class feature, steps between far-apart patterns, a
// dictionary whose differences wrap.
inline void case_wrapping()
{
    const int64_t rows = 600;
    Rng rng{31};
    Column x = integer_column("x"), y = ordinal_column("y"), r = integer_column("r");
    modelled(y, TOKEN_SIZE_CLASS, 1, 9);
    feature(y, TRANSFORM_CLASS, 0, 66, 1);
    feature(y, TRANSFORM_SAME, 0, 2, 0);
    modelled(r, TOKEN_RANK, 3, 11);
    const int64_t special[] = {INT64_MIN, INT64_MAX, -1, 0, 1, INT64_MIN + 1};
    Data xd = ints_of(rows, [&](int64_t) { return special[rng.below(6)]; });
    Data yd = ints_of(rows, [&](int64_t) { return int64_t(rng.below(5)); });
    // A column whose steps are the extremes, all in a rank dictionary: its differences wrap.
    Data rd = ints_of(rows, [&](int64_t) { return special[rng.below(6)]; });
    round_trip("wrapping", table_of({x, y, r}), {xd, yd, rd}, rows, 200);
}

} // namespace ccf::test
