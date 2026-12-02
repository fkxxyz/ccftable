// The engine through the C ABI: a read gives the same bytes at every worker count, in a batch, in a window and from several
// threads at once, and a wrong call is refused instead of crashing. Run under ThreadSanitizer for the pool.

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <thread>
#include <vector>

#include "ccf.h"

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

static int g_failures = 0;
static int g_checks = 0;
#define CHECK(cond)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        g_checks++;                                                                                                    \
        if (!(cond))                                                                                                   \
        {                                                                                                              \
            g_failures++;                                                                                              \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);                              \
        }                                                                                                              \
    } while (0)

struct Corpus
{
    std::string name;
    Bytes bytes;
    ccf_file *file = nullptr;
    ccf_info info{};
    std::vector<int32_t> types; // CCF_F64 or CCF_I64 for every column
};

// Every column of rows [first, first + rows) into one 8-byte array each.
struct Window
{
    std::vector<std::vector<int64_t>> columns;
    std::vector<ccf_slot> slots;
    std::vector<ccf_sink> sinks;
    ccf_read_item item{};

    Window(const Corpus &c, int64_t first, int64_t rows)
        : columns(static_cast<size_t>(c.info.columns), std::vector<int64_t>(static_cast<size_t>(rows))),
          slots(columns.size()), sinks(columns.size())
    {
        for (size_t k = 0; k < columns.size(); k++)
        {
            slots[k] = ccf_slot{static_cast<int32_t>(k), c.types[k], 0, 1};
            sinks[k] = ccf_sink{reinterpret_cast<uint8_t *>(columns[k].data()), 8, &slots[k], 1, 0};
        }
        item = ccf_read_item{c.file, first, rows, sinks.data(), static_cast<int32_t>(sinks.size()), 0};
    }
};

static bool same(const Window &a, const Window &b)
{
    for (size_t k = 0; k < a.columns.size(); k++)
        if (a.columns[k].size() != b.columns[k].size() ||
            (!a.columns[k].empty() &&
             std::memcmp(a.columns[k].data(), b.columns[k].data(), a.columns[k].size() * 8) != 0))
            return false;
    return true;
}

int main()
{
    std::vector<Corpus> corpus;
    for (const auto &entry : fs::directory_iterator("spec/conformance"))
    {
        if (entry.path().extension() != ".ccf")
            continue;
        std::ifstream in(entry.path(), std::ios::binary);
        Corpus c;
        c.name = entry.path().stem().string();
        c.bytes.assign(std::istreambuf_iterator<char>(in), {});
        corpus.push_back(std::move(c));
    }
    std::sort(corpus.begin(), corpus.end(), [](const Corpus &a, const Corpus &b) { return a.name < b.name; });
    CHECK(corpus.size() >= 17);
    for (Corpus &c : corpus)
    {
        CHECK(ccf_open(c.bytes.data(), static_cast<int64_t>(c.bytes.size()), &c.file) == CCF_OK);
        CHECK(ccf_file_info(c.file, &c.info) == CCF_OK);
        for (int32_t k = 0; k < c.info.columns; k++)
        {
            ccf_column_info column{};
            CHECK(ccf_file_column(c.file, k, &column) == CCF_OK);
            c.types.push_back(column.value_type);
        }
    }

    std::mt19937_64 random(7);
    std::vector<Window> whole; // the reference of every file, read at one worker
    for (Corpus &c : corpus)
    {
        whole.emplace_back(c, 0, c.info.rows);
        CHECK(ccf_read(&whole.back().item, 1, 1) == (c.info.rows == 0 ? 0 : c.info.chunks));
        for (int32_t workers : {0, 2, 3, 8, 64})
        {
            Window again(c, 0, c.info.rows);
            CHECK(ccf_read(&again.item, 1, workers) >= 0);
            CHECK(same(whole.back(), again));
        }
        CHECK(ccf_verify(c.file, 1) == CCF_OK);
        CHECK(ccf_verify(c.file, 8) == CCF_OK);

        // Windows: every one is the slice of the whole read.
        for (int trial = 0; trial < 12 && c.info.rows > 0; trial++)
        {
            const int64_t first = static_cast<int64_t>(random() % static_cast<uint64_t>(c.info.rows));
            const int64_t rows = static_cast<int64_t>(random() % static_cast<uint64_t>(c.info.rows - first + 1));
            Window part(c, first, rows);
            const int64_t chunk_rows = c.info.chunk_rows;
            const int64_t touched = rows == 0 ? 0 : (first + rows - 1) / chunk_rows - first / chunk_rows + 1;
            CHECK(ccf_read(&part.item, 1, 1 + trial % 4) == touched); // a window decodes the chunks it touches and no other
            for (size_t k = 0; k < part.columns.size(); k++)
                CHECK(rows == 0 || std::memcmp(part.columns[k].data(), whole.back().columns[k].data() + first, static_cast<size_t>(rows) * 8) == 0);
        }
    }

    // A range of the index column selects the rows a scan of the whole column selects, whether or not an edge is decoded.
    for (size_t i = 0; i < corpus.size(); i++)
    {
        Corpus &c = corpus[i];
        if (c.info.index_column < 0 || c.info.rows == 0)
            continue;
        const std::vector<int64_t> &index = whole[i].columns[static_cast<size_t>(c.info.index_column)];
        int64_t first_value = 0, last_value = 0;
        CHECK(ccf_file_index_range(c.file, &first_value, &last_value) == 1);
        CHECK(first_value == index.front() && last_value == index.back());
        std::vector<int64_t> keys = {index.front() - 1, index.front(), index.back(), index.back() + 1, index.back() + 100};
        for (int trial = 0; trial < 40; trial++)
            keys.push_back(index[random() % index.size()] + static_cast<int64_t>(random() % 3) - 1);
        for (int64_t lo : keys)
            for (int64_t hi : keys)
            {
                const int64_t before = std::lower_bound(index.begin(), index.end(), lo) - index.begin();
                const int64_t until = std::lower_bound(index.begin(), index.end(), hi) - index.begin();
                int64_t first = -1, rows = -1;
                CHECK(ccf_range_rows(c.file, lo, hi, &first, &rows) == CCF_OK);
                const int64_t want = std::max<int64_t>(0, until - before);
                CHECK(rows == want && (want == 0 || first == before));
            }
    }

    // One batch over every file, with the files repeated, at once.
    {
        std::vector<Window> windows;
        windows.reserve(corpus.size() * 2);
        for (int repeat = 0; repeat < 2; repeat++)
            for (Corpus &c : corpus)
                windows.emplace_back(c, 0, c.info.rows);
        std::vector<ccf_read_item> items;
        for (Window &w : windows)
            items.push_back(w.item);
        CHECK(ccf_read(items.data(), static_cast<int32_t>(items.size()), 8) >= 0);
        for (size_t i = 0; i < windows.size(); i++)
            CHECK(same(windows[i], whole[i % corpus.size()]));
    }

    // Several threads on the same handles, each with its own pool.
    {
        std::atomic_int bad{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; t++)
            threads.emplace_back(
                [&, t]
                {
                    for (int round = 0; round < 6; round++)
                        for (size_t i = 0; i < corpus.size(); i++)
                        {
                            Window w(corpus[i], 0, corpus[i].info.rows);
                            if (ccf_read(&w.item, 1, 1 + (t + round) % 3) < 0 || !same(w, whole[i]))
                                bad++;
                        }
                });
        for (std::thread &t : threads)
            t.join();
        CHECK(bad == 0);
    }

    // A write does not depend on the worker count, and writing what a file holds gives the file back.
    for (Corpus &c : corpus)
    {
        if (c.info.rows == 0)
            continue;
        std::vector<ccf_slot> slots(static_cast<size_t>(c.info.columns));
        std::vector<ccf_sink> sinks(slots.size());
        std::vector<std::vector<int64_t>> stored(slots.size(), std::vector<int64_t>(static_cast<size_t>(c.info.rows)));
        std::vector<std::string> names;
        std::vector<int32_t> types;
        for (size_t k = 0; k < slots.size(); k++)
        {
            ccf_column_info column{};
            ccf_file_column(c.file, static_cast<int32_t>(k), &column);
            names.push_back(column.name);
            // A column whose grid is found per chunk is read and written as doubles; any other as stored integers.
            types.push_back(column.grid == 255 ? CCF_F64 : CCF_I64);
            slots[k] = ccf_slot{static_cast<int32_t>(k), types[k], 0, 1};
            sinks[k] = ccf_sink{reinterpret_cast<uint8_t *>(stored[k].data()), 8, &slots[k], 1, 0};
        }
        ccf_read_item item{c.file, 0, c.info.rows, sinks.data(), static_cast<int32_t>(sinks.size()), 0};
        CHECK(ccf_read(&item, 1, 1) >= 0);
        std::vector<ccf_input> inputs;
        for (size_t k = 0; k < slots.size(); k++)
            inputs.push_back(ccf_input{names[k].c_str(), stored[k].data(), 8, types[k], 0});
        std::vector<char> schema(static_cast<size_t>(ccf_file_schema(c.file, nullptr, 0)) + 1);
        const int64_t schema_length = ccf_file_schema(c.file, schema.data(), static_cast<int64_t>(schema.size()));
        std::vector<ccf_entry> entries(static_cast<size_t>(ccf_file_metadata_count(c.file)));
        for (size_t k = 0; k < entries.size(); k++)
            ccf_file_metadata(c.file, static_cast<int32_t>(k), &entries[k]);
        Bytes first;
        for (int32_t workers : {1, 2, 8})
        {
            uint8_t *out = nullptr;
            int64_t size = 0;
            CHECK(ccf_encode(schema.data(), schema_length, inputs.data(), static_cast<int32_t>(inputs.size()), c.info.rows,
                             c.info.chunk_rows, entries.data(), static_cast<int32_t>(entries.size()), workers, &out,
                             &size) == CCF_OK);
            Bytes got(out, out + size);
            ccf_free(out);
            if (first.empty())
                first = got;
            CHECK(got == first);
            CHECK(got == c.bytes);
        }
    }

    // A wrong call is refused with its class and never crashes.
    {
        Corpus &c = corpus.front();
        Window past(c, 0, c.info.rows + 1);
        CHECK(ccf_read(&past.item, 1, 1) == CCF_ARGUMENT);
        Window negative(c, -1, 1);
        CHECK(ccf_read(&negative.item, 1, 1) == CCF_ARGUMENT);
        CHECK(ccf_read(nullptr, 1, 1) == CCF_ARGUMENT);
        CHECK(ccf_open(nullptr, 10, &c.file) < 0);
        ccf_file *none = nullptr;
        CHECK(ccf_open(c.bytes.data(), 5, &none) == CCF_FORMAT);
        CHECK(none == nullptr);
        ccf_column_info column{};
        CHECK(ccf_file_column(corpus.back().file, 9999, &column) == CCF_ARGUMENT);
    }

    for (Corpus &c : corpus)
        ccf_close(c.file);
    std::printf("engine_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
