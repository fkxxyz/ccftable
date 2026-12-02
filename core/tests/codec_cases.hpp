// Round-trip cases: every value word, predict word, code word and feature reading, written and read back exactly.

#pragma once

#include <map>

#include "codec_support.hpp"

namespace ccf::test
{

inline Data ints_of(int64_t rows, const std::function<int64_t(int64_t)> &f)
{
    Data d;
    for (int64_t i = 0; i < rows; i++)
        d.ints.push_back(f(i));
    return d;
}

inline Data doubles_of(int64_t rows, const std::function<double(int64_t)> &f)
{
    Data d;
    for (int64_t i = 0; i < rows; i++)
        d.doubles.push_back(f(i));
    return d;
}

// --- value words and planes ------------------------------------------------------------------------------------

inline void case_values()
{
    const int64_t rows = 1000;
    Rng rng(11);
    std::vector<Column> columns;
    std::vector<Data> data;
    auto add = [&](Column c, Data d) {
        columns.push_back(std::move(c));
        data.push_back(std::move(d));
    };
    add(instant_column("t"), ints_of(rows, [&](int64_t i) { return 1600000000000 + i * 1000 + (i / 7) * 5000 + (i / 100) * 777; }));
    add(ordinal_column("ord"), ints_of(rows, [&](int64_t i) { return i / 3; }));
    add(integer_column("u8", 1, false), ints_of(rows, [&](int64_t) { return int64_t(rng.below(256)); }));
    add(integer_column("i8", 1, true), ints_of(rows, [&](int64_t) { return rng.between(-128, 127); }));
    add(integer_column("u16", 2, false), ints_of(rows, [&](int64_t) { return int64_t(rng.below(65536)); }));
    add(integer_column("i16", 2, true), ints_of(rows, [&](int64_t) { return rng.between(-32768, 32767); }));
    add(integer_column("u32", 4, false), ints_of(rows, [&](int64_t) { return int64_t(rng.below(uint64_t(1) << 32)); }));
    add(integer_column("i32", 4, true), ints_of(rows, [&](int64_t) { return rng.between(INT32_MIN, INT32_MAX); }));
    add(integer_column("i64"), ints_of(rows, [&](int64_t) { return int64_t(rng.next()); }));
    add(integer_column("steps"), ints_of(rows, [&](int64_t i) { return 40 + 3 * i; })); // an arithmetic progression
    add(integer_column("g0", 8, true, 0), doubles_of(rows, [&](int64_t) { return double(rng.between(-1000000, 1000000)); }));
    add(integer_column("g2", 8, true, 2), doubles_of(rows, [&](int64_t) { return double(rng.between(-99999, 99999)) / 100; }));
    add(integer_column("g8", 8, true, 8), doubles_of(rows, [&](int64_t) { return double(rng.between(-10000000, 10000000)) / 1e8; }));
    // Grid 12 above the 53 bits of a double: stored integers near 3.9e18, given as integers.
    add(integer_column("g12", 8, true, 12), ints_of(rows, [&](int64_t) { return rng.between(-3900000000000000000, 3900000000000000000); }));
    // A grid found for each chunk: 2 decimals, 5, none, 12 (chunks of 300 rows).
    add(integer_column("block", 8, true, PER_BLOCK), doubles_of(rows, [&](int64_t i) {
            const int64_t k = i / 300;
            const double scale[] = {1e2, 1e5, 1.0, 1e12};
            return double(rng.between(-5000, 5000)) / scale[k];
        }));
    // Zeros of both signs, infinities, a NaN with a payload, a subnormal, the largest double, and random patterns.
    add(bits_column("bits"), doubles_of(rows, [&](int64_t i) {
            const uint64_t special[] = {0x0, 0x8000000000000000ULL, 0x7ff0000000000000ULL, 0xfff0000000000000ULL,
                                        0x7ff8000000000123ULL, 0x1, 0x7fefffffffffffffULL};
            return std::bit_cast<double>(i < 7 ? special[i] : rng.next());
        }));
    Table table = table_of(columns, 0);
    round_trip("values", table, data, rows, 300);
    round_trip("values one chunk", table, data, rows, 1000);
    round_trip("values one row chunks", table, data, 33, 1);
    // A table of one row and a table of no rows.
    std::vector<Data> one;
    for (const Data &d : data)
    {
        Data x;
        if (!d.ints.empty())
            x.ints.push_back(d.ints[0]);
        else
            x.doubles.push_back(d.doubles[0]);
        one.push_back(x);
    }
    round_trip("values one row", table, one, 1, 7);
    round_trip("values no rows", table, std::vector<Data>(columns.size()), 0, 7);

    // A column whose value is outside its bytes, a decreasing index, a value on no grid: the writer refuses.
    {
        std::vector<Data> bad = one;
        bad[2].ints[0] = 256;
        expect_refusal("u8 holds 256", Kind::Data, [&] { write_table(table, bad, 1, 7); });
        bad = one;
        bad[10].doubles[0] = 0.1 + 0.2;
        expect_refusal("0.30000000000000004 on grid 0", Kind::Data, [&] { write_table(table, bad, 1, 7); });
        bad = one;
        bad[11].doubles[0] = std::nan("");
        expect_refusal("NaN in an int column", Kind::Data, [&] { write_table(table, bad, 1, 7); });
        bad = one;
        bad[11].doubles[0] = -0.0;
        expect_refusal("-0.0 in an int column", Kind::Data, [&] { write_table(table, bad, 1, 7); });
        bad = data;
        bad[0].ints[500] = 5;
        expect_refusal("decreasing index", Kind::Data, [&] { write_table(table, bad, rows, 300); });
        bad = one;
        bad[14].doubles[0] = 1.0 / 3;
        expect_refusal("no grid up to 12", Kind::Data, [&] { write_table(table, bad, 1, 7); });
    }
}

// The grids of one group of per-chunk columns that meet agree, chunk by chunk.
inline void case_grid_groups()
{
    const int64_t rows = 600;
    Rng rng(3);
    Column o = integer_column("o", 8, true, PER_BLOCK), c = integer_column("c", 8, true, PER_BLOCK),
           h = integer_column("h", 8, true, PER_BLOCK), l = integer_column("l", 8, true, PER_BLOCK);
    anchor(o, 0);
    anchor(c, 0, ANCHOR_VALUE, NO_ANCHOR, 0);
    anchor(h, 0, ANCHOR_MAX, 1, 0);
    anchor(l, 0, ANCHOR_MIN, 1, 0);
    o.zigzag = c.zigzag = h.zigzag = l.zigzag = 1;
    Data od, cd, hd, ld;
    int64_t price = 1000000;
    for (int64_t i = 0; i < rows; i++)
    {
        price += rng.between(-50, 50);
        const int digits = i < 200 ? 2 : (i < 400 ? 3 : 1); // the finest grid of the chunk
        const double scale = double(power_of_ten(digits));
        od.doubles.push_back(double(price) / scale);
        cd.doubles.push_back(double(price + rng.between(-30, 30)) / scale);
        hd.doubles.push_back(std::max(od.doubles.back(), cd.doubles.back()));
        ld.doubles.push_back(std::min(od.doubles.back(), cd.doubles.back()));
    }
    Table table = table_of({o, c, h, l});
    std::vector<Data> data{od, cd, hd, ld};
    round_trip("grid group", table, data, rows, 200);
    try
    {
        std::vector<RawColumn> raw;
        for (const Data &d : data)
            raw.push_back(RawColumn{nullptr, d.doubles.data()});
        Codec codec = prepare(table);
        const Values v = store_values(codec, rows, 200, raw.data());
        for (int chunk = 0; chunk < v.chunks; chunk++)
            for (int col = 1; col < 4; col++)
                check(v.grids[size_t(col) * size_t(v.chunks) + size_t(chunk)] == v.grids[size_t(chunk)],
                      "the grids of columns that meet differ in chunk " + std::to_string(chunk));
    }
    catch (const std::exception &e)
    {
        fail(std::string("grid group: ") + e.what());
    }
}

// Every anchor shape: kind, lag, sign, scale, bias, zigzag, on planes.
inline void case_anchors()
{
    const int64_t rows = 700;
    for (int kind = 0; kind < 3; kind++)
        for (int lag = 0; lag < 2; lag++)
            for (int sign : {1, -1})
                for (int64_t scale : {int64_t(1), int64_t(7)})
                    for (int64_t bias : {int64_t(0), int64_t(3)})
                        for (int zigzag = 0; zigzag < 2; zigzag++)
                        {
                            if (lag == 0 && (bias != 0 || scale != 1))
                                continue;
                            Rng rng{uint64_t(kind * 1000 + lag * 100 + zigzag * 10) + 5};
                            Column x = integer_column("x"), z = integer_column("z"), y = integer_column("y");
                            anchor(y, 0, kind, kind == ANCHOR_VALUE ? NO_ANCHOR : 1, lag, sign, bias, scale);
                            y.zigzag = uint8_t(zigzag);
                            Data xd, zd, yd;
                            // The anchors range over the whole int64 range, so the sum wraps; the steps stay small.
                            for (int64_t i = 0; i < rows; i++)
                            {
                                xd.ints.push_back(i % 50 == 0 ? INT64_MAX - rng.between(0, 20) : int64_t(rng.next()) >> (i % 3 * 20));
                                zd.ints.push_back(i % 70 == 0 ? INT64_MIN + rng.between(0, 20) : int64_t(rng.next()) >> (i % 5 * 11));
                            }
                            for (int64_t i = 0; i < rows; i++)
                            {
                                const int64_t j = i - lag;
                                int64_t anchor_value = j >= 0 ? xd.ints[size_t(j)] : xd.ints[0];
                                if (kind != ANCHOR_VALUE)
                                {
                                    const int64_t other = j >= 0 ? zd.ints[size_t(j)] : zd.ints[0];
                                    anchor_value = kind == ANCHOR_MAX ? std::max(anchor_value, other) : std::min(anchor_value, other);
                                }
                                const int64_t step = rng.between(zigzag ? -100000 : 0, 100000);
                                yd.ints.push_back(wrap_add(wrap_add(anchor_value, bias), wrap_mul(step, sign * scale)));
                            }
                            // Row 0 of a lag-1 column steps from the anchor of row 0 itself, with a step of 0.
                            if (lag == 1)
                                yd.ints[0] = wrap_add(kind == ANCHOR_VALUE ? xd.ints[0]
                                                      : kind == ANCHOR_MAX ? std::max(xd.ints[0], zd.ints[0])
                                                                           : std::min(xd.ints[0], zd.ints[0]), bias);
                            const std::string name = "anchor kind " + std::to_string(kind) + " lag " + std::to_string(lag) +
                                                     " sign " + std::to_string(sign) + " scale " + std::to_string(scale) +
                                                     " bias " + std::to_string(bias) + " zigzag " + std::to_string(zigzag);
                            round_trip(name, table_of({x, z, y}), {xd, zd, yd}, rows, 256);
                        }
    // An own anchor, with a sign and a scale, across chunks; and chained anchors.
    {
        Rng rng(77);
        Column a = integer_column("a"), b = integer_column("b");
        anchor(a, 0, ANCHOR_VALUE, NO_ANCHOR, 1, -1, 5, 5);
        a.zigzag = 1;
        anchor(b, 0, ANCHOR_VALUE, NO_ANCHOR, 0);
        Data ad, bd;
        int64_t v = 100;
        for (int64_t i = 0; i < rows; i++)
        {
            v = i == 0 ? 100 : wrap_add(wrap_add(v, 5), wrap_mul(rng.between(-9000, 9000), -5));
            ad.ints.push_back(v);
            bd.ints.push_back(v + rng.between(-5, 5));
        }
        round_trip("own anchor", table_of({a, b}), {ad, bd}, rows, 97);
        // A scale that does not divide the step: the writer refuses.
        ad.ints[10] += 1;
        expect_refusal("scale does not divide", Kind::Data, [&] { write_table(table_of({a, b}), {ad, bd}, rows, 97); });
    }
}

// --- modelled columns ------------------------------------------------------------------------------------------

inline Data small_values(int64_t rows, int64_t domain, Rng &rng, bool outliers)
{
    return ints_of(rows, [&](int64_t) {
        if (outliers && rng.below(40) == 0)
            return int64_t(rng.below(uint64_t(1) << 30));
        return int64_t(rng.below(uint64_t(domain)));
    });
}

inline void case_size_class()
{
    // Every state_bits and mantissa with one external feature: a context for each of two values of x.
    for (int mantissa = 0; mantissa <= 3; mantissa++)
        for (int bits = 1; bits <= 12; bits++)
        {
            Rng rng{uint64_t(mantissa * 20 + bits)};
            Column x = integer_column("x", 1, false), y = ordinal_column("y");
            modelled(y, TOKEN_SIZE_CLASS, mantissa, bits);
            feature(y, TRANSFORM_VALUE, 0, 2, 0);
            const int64_t domain = std::min<int64_t>(int64_t(1) << bits, 6);
            const int64_t rows = 701;
            Data xd = ints_of(rows, [&](int64_t) { return int64_t(rng.below(2)); });
            round_trip("size-class m" + std::to_string(mantissa) + " R" + std::to_string(bits), table_of({x, y}),
                       {xd, small_values(rows, domain, rng, bits >= 9)}, rows, 300);
        }
    // Carried and external features of every reading, and an own history of two lags.
    {
        Rng rng(5);
        const int64_t rows = 1500;
        Column x = integer_column("x"), w = integer_column("w", 8, true, 2), y = ordinal_column("y");
        modelled(y, TOKEN_SIZE_CLASS, 2, 9);
        feature(y, TRANSFORM_VALUE, 0, 8, 1);                // x one row back
        feature(y, TRANSFORM_SAME, 0, 2, 0, 2);              // x two rows ahead equals the one before it
        feature(y, TRANSFORM_CLASS, 1, 6, -1, 0, 2);         // the class of w one row ahead
        feature(y, TRANSFORM_VALUE, 2, 4, 1);                // its own last symbol
        feature(y, TRANSFORM_CLASS, 2, 5, 2, 0, 1);          // the class of its symbol two back
        Data xd = ints_of(rows, [&](int64_t) { return rng.between(-3, 12); });
        Data wd = doubles_of(rows, [&](int64_t) { return double(int64_t(rng.below(uint64_t(1) << rng.below(30)))) / 100; });
        Data yd = ints_of(rows, [&](int64_t i) { return int64_t(rng.below(uint64_t(3 + (i % 9 == 0 ? 400 : 0)))); });
        round_trip("features", table_of({x, w, y}), {xd, wd, yd}, rows, 512);
        // The same table, the last chunk one row.
        round_trip("features one row last", table_of({x, w, y}), {xd, wd, yd}, rows, 749);
    }
    // Anchored steps coded by tans: other anchor with lanes, an own anchor, signs, scale, bias, the rows of a chunk not a
    // multiple of three, and one row.
    for (int64_t rows : {1, 2, 3, 4, 5, 7, 100, 101, 1000})
    {
        Rng rng{uint64_t(rows)};
        Column x = integer_column("x"), o = integer_column("o"), s = integer_column("s");
        anchor(o, 0, ANCHOR_VALUE, NO_ANCHOR, 1, -1, 1, 3);
        modelled(o, TOKEN_SIZE_CLASS, 3, 10, 1);
        anchor(s, 2);
        modelled(s, TOKEN_SIZE_CLASS, 1, 10, 1);
        feature(s, TRANSFORM_VALUE, 2, 3, 1);
        Data xd = ints_of(rows, [&](int64_t) { return rng.between(-1000000, 1000000); });
        Data od, sd;
        int64_t own = 0;
        for (int64_t i = 0; i < rows; i++)
        {
            // o steps from the previous x with sign -1, bias 1 and scale 3; s steps from its own previous row.
            const int64_t anchor_value = xd.ints[size_t(i == 0 ? 0 : i - 1)];
            od.ints.push_back(wrap_add(wrap_add(anchor_value, 1), wrap_mul(i == 0 ? 0 : rng.between(-500, 500), -3)));
            own = i == 0 ? 7 : own + rng.between(-300, 300);
            sd.ints.push_back(own);
        }
        round_trip("tans anchored rows " + std::to_string(rows), table_of({x, o, s}), {xd, od, sd}, rows, 100);
    }
    // A signed step without zigzag is a 64-bit magnitude, which a modelled column refuses.
    {
        Column x = integer_column("x"), y = integer_column("y");
        anchor(y, 0);
        modelled(y, TOKEN_SIZE_CLASS, 1, 10, 0);
        Data xd = ints_of(10, [&](int64_t i) { return 100 - i * 10; });
        Data yd = ints_of(10, [&](int64_t i) { return 100 - i * 10 + (i % 2 ? -5 : 5); });
        expect_refusal("negative step without zigzag", Kind::Data, [&] { write_table(table_of({x, y}), {xd, yd}, 10, 10); });
    }
}

inline void case_rank_and_direct()
{
    // tans.rank with dictionaries of 1, 2, 3, 16 and over 1024 distinct steps.
    for (int distinct : {1, 2, 3, 16, 100, 1500})
        for (int mantissa : {1, 3})
        {
            Rng rng{uint64_t(distinct * 7 + mantissa)};
            const int64_t rows = 3000;
            Column y = ordinal_column("y");
            modelled(y, TOKEN_RANK, mantissa, 11);
            Data yd = ints_of(rows, [&](int64_t) {
                if (rng.below(10) == 0)
                    return int64_t(rng.below(uint64_t(1) << 20));
                const uint64_t k = rng.below(uint64_t(distinct)) * (rng.below(2) ? 1 : 2);
                return int64_t(k * 1000003 + rng.below(3));
            });
            if (distinct == 1)
                for (int64_t &v : yd.ints)
                    v = 42;
            round_trip("rank distinct " + std::to_string(distinct) + " m" + std::to_string(mantissa), table_of({y}), {yd}, rows, 1000);
        }
    // A rank column with zigzag, anchored, with a carried feature of the rank.
    {
        Rng rng(8);
        const int64_t rows = 2000;
        Column x = integer_column("x"), y = integer_column("y");
        anchor(y, 0, ANCHOR_VALUE, NO_ANCHOR, 1);
        modelled(y, TOKEN_RANK, 2, 10, 1);
        feature(y, TRANSFORM_VALUE, 1, 5, 1);
        Data xd = ints_of(rows, [&](int64_t i) { return i * 10; });
        Data yd = ints_of(rows, [&](int64_t i) { return i == 0 ? 0 : xd.ints[size_t(i - 1)] + (rng.below(3) == 0 ? 3 : -2); });
        round_trip("rank anchored zigzag", table_of({x, y}), {xd, yd}, rows, 700);
    }
    // tans.direct, groups 1 to 8, with an own history and an external reading.
    for (int group = 1; group <= 8; group++)
    {
        Rng rng{uint64_t(group)};
        const int64_t rows = 997;
        Column x = integer_column("x", 1, false), f = integer_column("f", 1, false);
        modelled(f, TOKEN_DIRECT, 1, 10, 0, group);
        feature(f, TRANSFORM_VALUE, 1, 2, 1);
        feature(f, TRANSFORM_SAME, 0, 2, 0, 1);
        Data xd = ints_of(rows, [&](int64_t) { return int64_t(rng.below(2)); });
        int64_t last = 0;
        Data fd = ints_of(rows, [&](int64_t) { return last = (rng.below(8) == 0 ? 1 - last : last); });
        round_trip("direct group " + std::to_string(group), table_of({x, f}), {xd, fd}, rows, 296);
    }
    {
        Column f = integer_column("f", 1, false);
        modelled(f, TOKEN_DIRECT, 1, 10, 0, 2);
        expect_refusal("direct holds 2", Kind::Data, [&] { write_table(table_of({f}), {ints_of(4, [](int64_t) { return 2; })}, 4, 4); });
    }
}

inline void case_book()
{
    for (int recent : {1, 2, 4, 8})
        for (int64_t bias : {int64_t(0), int64_t(1)})
            for (int zigzag = 0; zigzag < 2; zigzag++)
                for (int token : {TOKEN_SIZE_CLASS, TOKEN_RANK})
                {
                    Rng rng{uint64_t(recent * 100 + bias * 10 + zigzag)};
                    const int64_t rows = 1700;
                    Column k = integer_column("price"), q = integer_column("qty", 8, true, 3);
                    book(q, 0, recent, bias);
                    modelled(q, token, 2, 11, zigzag);
                    feature(q, TRANSFORM_VALUE, 1, 4, 1);
                    // Keys in a narrow band (a dense map) and, from row 900, scattered (a hash).
                    Data kd = ints_of(rows, [&](int64_t i) {
                        return i < 900 ? 50000 + int64_t(rng.below(12)) : int64_t(rng.below(40)) * 7919 * 100000007LL - 3;
                    });
                    // What a key holds moves by a counter, repeats one of its last values, or steps. Without zigzag a
                    // step is never below the value it continues, which a modelled column could not state.
                    std::map<int64_t, std::vector<int64_t>> history;
                    Data qd;
                    for (int64_t i = 0; i < rows; i++)
                    {
                        std::vector<int64_t> &h = history[kd.ints[size_t(i)]];
                        int64_t v;
                        const uint64_t pick = rng.below(4);
                        if (h.empty())
                            v = bias + rng.between(0, 9);
                        else if (pick == 0 && zigzag)
                            v = h[h.size() - 1 - rng.below(std::min<size_t>(h.size(), 3))];
                        else if (pick == 1)
                            v = h.back() + bias;
                        else
                            v = h.back() + bias + rng.between(zigzag ? -4 : 0, 6);
                        h.push_back(v);
                        qd.ints.push_back(v);
                    }
                    round_trip("book recent " + std::to_string(recent) + " bias " + std::to_string(bias) + " zigzag " +
                                   std::to_string(zigzag) + (token == TOKEN_RANK ? " rank" : ""),
                               table_of({k, q}), {kd, qd}, rows, 600);
                }
}

} // namespace ccf::test
