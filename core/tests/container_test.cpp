// The container: every corpus file opens with the numbers its sidecar states and is written back identically; the
// mutations of the header, section, metadata and index are refused with the class the spec states; every single-bit
// flip of the checksummed bytes is refused; range selection agrees with a scan; hostile bytes never crash and never
// make `open` allocate more than the limits allow.

#include <zstd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <new>
#include <random>
#include <regex>

#include "container/container.hpp"

using namespace ccf;
using Bytes = std::vector<uint8_t>;

// ----------------------------------------------------------------------------------------- allocation watch
// The largest single request made through `operator new` since the last reset. The replacements pair `malloc` with
// `free`, which GCC cannot see through.
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
static std::atomic<size_t> g_largest{0};

void *operator new(size_t n)
{
    size_t seen = g_largest.load(std::memory_order_relaxed);
    while (n > seen && !g_largest.compare_exchange_weak(seen, n))
    {
    }
    if (void *p = std::malloc(n ? n : 1))
        return p;
    throw std::bad_alloc();
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, size_t) noexcept { std::free(p); }

// ----------------------------------------------------------------------------------------- harness
static int g_failures = 0;
static int g_checks = 0;

static void fail(const std::string &what)
{
    g_failures++;
    std::printf("FAIL %s\n", what.c_str());
}
static void check(bool ok, const std::string &what)
{
    g_checks++;
    if (!ok)
        fail(what);
}

struct Outcome
{
    bool opened = false;
    Kind kind = Kind::Format;
    std::string message;
    FileView view;
};

// `open` on `b`, with the allocation bound of the limits: a declaration, a model, and a few copies of the file's own
// index and metadata, whatever the bytes claim.
static Outcome try_open(const Bytes &b)
{
    Outcome o;
    g_largest = 0;
    try
    {
        o.view = open(b.data(), b.size());
        o.opened = true;
    }
    catch (const Error &e)
    {
        o.kind = e.kind;
        o.message = e.what();
    }
    catch (const std::exception &e)
    {
        o.kind = Kind::Argument;
        o.message = std::string("non-Error exception: ") + e.what();
    }
    const size_t bound = (5u << 20) + 2 * b.size();
    if (g_largest > bound)
        fail("open allocated " + std::to_string(g_largest.load()) + " bytes at once for a file of " +
             std::to_string(b.size()));
    return o;
}

static void refused(const std::string &name, const Bytes &b, const std::string &needle = "")
{
    const Outcome o = try_open(b);
    if (o.opened)
        fail(name + ": accepted, expected a format refusal");
    else if (o.kind != Kind::Format)
        fail(name + ": refused as class " + std::to_string(int(o.kind)) + " (" + o.message + "), expected format");
    else if (o.message.find(needle) == std::string::npos)
        fail(name + ": message '" + o.message + "' does not mention '" + needle + "'");
    g_checks++;
}
static void accepted(const std::string &name, const Bytes &b)
{
    const Outcome o = try_open(b);
    if (!o.opened)
        fail(name + ": refused (" + o.message + ")");
    g_checks++;
}

template <class T> static void put(Bytes &b, size_t at, T v)
{
    std::memcpy(b.data() + at, &v, sizeof v);
}
template <class T> static T get(const Bytes &b, size_t at)
{
    T v;
    std::memcpy(&v, b.data() + at, sizeof v);
    return v;
}

static Bytes read_file(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
    {
        std::printf("cannot read %s (run from the repository root)\n", path.c_str());
        std::exit(2);
    }
    return Bytes(std::istreambuf_iterator<char>(f), {});
}

// ----------------------------------------------------------------------------------------- container surgery
// A file taken apart at the places the format names, so a case changes one part and puts the file back together.
struct Raw
{
    Bytes head;
    std::array<Bytes, 3> blob; // declaration, model, metadata, as compressed in the file
    Bytes index, payload;
};

static Raw split(const Bytes &b)
{
    Raw r;
    r.head.assign(b.begin(), b.begin() + 48);
    const uint32_t section = get<uint32_t>(b, 28);
    const uint64_t index = uint64_t(get<uint32_t>(b, 20)) * (16 + 12 * get<uint32_t>(b, 24));
    size_t pos = 48;
    for (auto &blob : r.blob)
    {
        const uint32_t n = get<uint32_t>(b, pos);
        blob.assign(b.begin() + pos + 4, b.begin() + pos + 4 + n);
        pos += 4 + n;
    }
    r.index.assign(b.begin() + 48 + section, b.begin() + 48 + section + index);
    r.payload.assign(b.begin() + 48 + section + index, b.end());
    return r;
}

static Bytes join_section(const Raw &r)
{
    Bytes s;
    for (const auto &blob : r.blob)
    {
        const size_t at = s.size();
        s.resize(at + 4);
        put<uint32_t>(s, at, uint32_t(blob.size()));
        s.insert(s.end(), blob.begin(), blob.end());
    }
    return s;
}

// `fix` recomputes the two length fields from the parts; `resign` recomputes `metadata_crc`.
static Bytes build(const Raw &r, bool resign = true, bool fix = true, const Bytes *section = nullptr)
{
    const Bytes sec = section ? *section : join_section(r);
    Bytes head = r.head;
    if (fix)
    {
        put<uint32_t>(head, 28, uint32_t(sec.size()));
        put<uint64_t>(head, 32, r.payload.size());
    }
    Bytes out = head;
    out.insert(out.end(), sec.begin(), sec.end());
    out.insert(out.end(), r.index.begin(), r.index.end());
    const size_t front = out.size();
    put<uint32_t>(out, 40, 0);
    if (resign)
        put<uint32_t>(out, 40, crc32(out.data(), front));
    out.insert(out.end(), r.payload.begin(), r.payload.end());
    return out;
}

// `metadata_crc` made right again for whatever lengths the header now states, as far as the file reaches.
static Bytes resigned(Bytes b)
{
    if (b.size() < 48)
        return b;
    const uint64_t front = 48 + uint64_t(get<uint32_t>(b, 28)) +
                           uint64_t(get<uint32_t>(b, 20)) * (16 + 12 * uint64_t(get<uint32_t>(b, 24)));
    if (front <= b.size())
    {
        put<uint32_t>(b, 40, 0);
        put<uint32_t>(b, 40, crc32(b.data(), size_t(front)));
    }
    return b;
}

static Bytes zc(const Bytes &in, bool checksum = true, bool size = true)
{
    ZSTD_CCtx *c = ZSTD_createCCtx();
    ZSTD_CCtx_setParameter(c, ZSTD_c_checksumFlag, checksum);
    ZSTD_CCtx_setParameter(c, ZSTD_c_contentSizeFlag, size);
    Bytes out(ZSTD_compressBound(in.size()));
    out.resize(ZSTD_compress2(c, out.data(), out.size(), in.data(), in.size()));
    ZSTD_freeCCtx(c);
    return out;
}
static Bytes unzc(const Bytes &in, size_t size)
{
    Bytes out(size);
    if (ZSTD_decompress(out.data(), size, in.data(), in.size()) != size)
        fail("test helper: cannot decompress a corpus blob");
    return out;
}

static Bytes cat(Bytes a, const Bytes &b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
static Bytes le32(uint32_t v)
{
    Bytes b(4);
    put<uint32_t>(b, 0, v);
    return b;
}

// ----------------------------------------------------------------------------------------- corpus
static const std::string kCorpus = "spec/conformance/";

static std::vector<std::string> corpus_names()
{
    std::vector<std::string> names;
    for (const auto &e : std::filesystem::directory_iterator(kCorpus))
        if (e.path().extension() == ".ccf")
            names.push_back(e.path().stem().string());
    std::sort(names.begin(), names.end());
    return names;
}

static int64_t sidecar_number(const std::string &json, const std::string &key)
{
    std::smatch m;
    if (!std::regex_search(json, m, std::regex("\"" + key + "\":\\s*(\\d+)")))
    {
        fail("sidecar has no " + key);
        return -1;
    }
    return std::stoll(m[1]);
}

static WriteParts parts_of(const FileView &v)
{
    WriteParts p;
    p.rows = v.header.rows;
    p.chunk_rows = v.header.chunk_rows;
    p.column_count = v.header.column_count;
    p.declaration = v.declaration;
    p.model = v.model;
    p.metadata = v.metadata;
    p.bounds = v.bounds;
    for (uint32_t c = 0; c < v.header.column_count; c++)
        for (uint32_t k = 0; k < v.header.chunk_count; k++)
            p.frames.push_back(v.frame_bytes(k, c));
    return p;
}

static bool same_view(const FileView &a, const FileView &b)
{
    const Header &x = a.header, &y = b.header;
    if (x.version != y.version || x.required != y.required || x.rows != y.rows || x.chunk_rows != y.chunk_rows ||
        x.chunk_count != y.chunk_count || x.column_count != y.column_count || a.index_column != b.index_column ||
        a.declaration != b.declaration || a.model != b.model || a.metadata.size() != b.metadata.size())
        return false;
    for (size_t i = 0; i < a.metadata.size(); i++)
        if (a.metadata[i].key != b.metadata[i].key || a.metadata[i].value != b.metadata[i].value)
            return false;
    for (size_t k = 0; k < a.bounds.size(); k++)
        if (a.bounds[k].first != b.bounds[k].first || a.bounds[k].last != b.bounds[k].last)
            return false;
    for (uint32_t c = 0; c < x.column_count; c++)
        for (uint32_t k = 0; k < x.chunk_count; k++)
        {
            const auto fa = a.frame_bytes(k, c), fb = b.frame_bytes(k, c);
            if (!std::equal(fa.begin(), fa.end(), fb.begin(), fb.end()))
                return false;
        }
    return true;
}

static void test_corpus_round_trip()
{
    for (const std::string &name : corpus_names())
    {
        const Bytes file = read_file(kCorpus + name + ".ccf");
        const Bytes side = read_file(kCorpus + name + ".json");
        const std::string json(side.begin(), side.end());
        const Outcome o = try_open(file);
        if (!o.opened)
        {
            fail(name + ": does not open (" + o.message + ")");
            continue;
        }
        const FileView &v = o.view;
        check(int64_t(v.header.rows) == sidecar_number(json, "rows"), name + ": rows");
        check(int64_t(v.header.chunk_rows) == sidecar_number(json, "chunk_rows"), name + ": chunk_rows");
        check(int64_t(v.header.chunk_count) == sidecar_number(json, "chunks"), name + ": chunks");
        check(v.header.version == 1 && v.header.required == 0, name + ": version and required");
        check(v.size == file.size(), name + ": size");
        const bool has_index = json.find("\"index_column\": null") == std::string::npos;
        check(has_index == (v.index_column >= 0), name + ": index column presence");

        // Chunk lengths add up to the rows.
        uint64_t total = 0;
        for (uint32_t k = 0; k < v.header.chunk_count; k++)
            total += v.chunk_length(k);
        check(total == v.header.rows, name + ": chunk lengths add up to rows");

        // Writing the parts back: the section is compressed afresh, so it may differ from the corpus file's; the
        // header numbers, the index and the payload, which do not depend on the compressor, must not.
        const Bytes again = assemble(parts_of(v));
        const Outcome o2 = try_open(again);
        if (!o2.opened)
        {
            fail(name + ": assembled file does not open (" + o2.message + ")");
            continue;
        }
        check(same_view(v, o2.view), name + ": assemble(open(file)) gives back the parts");
        const Raw r0 = split(file), r1 = split(again);
        check(r0.index == r1.index, name + ": index bytes are reproduced");
        check(r0.payload == r1.payload, name + ": payload bytes are reproduced");
        check(assemble(parts_of(o2.view)) == again, name + ": assemble is deterministic and idempotent");

        // Metadata lookup agrees with the entries.
        for (const MetadataEntry &e : v.metadata)
        {
            const auto *found = v.find_metadata(e.key);
            check(found && *found == e.value, name + ": find_metadata " + e.key);
        }
        check(v.find_metadata("no.such.key") == nullptr && v.find_metadata("") == nullptr, name + ": absent key");
    }
}

// ----------------------------------------------------------------------------------------- mutations
static void test_header_mutations(const Bytes &base)
{
    const Raw r0 = split(base);
    auto with_head = [&](auto fn, bool resign = true, bool fix = false)
    {
        Raw r = r0;
        fn(r.head);
        return build(r, resign, fix);
    };
    refused("magic flipped (resigned)", with_head([](Bytes &h) { h[2] = 'G'; }), "not a CCF file");
    refused("magic flipped (not resigned)", with_head([](Bytes &h) { h[2] = 'G'; }, false), "not a CCF file");
    refused("version 2 (resigned)", with_head([](Bytes &h) { put<uint16_t>(h, 4, 2); }), "version 2");
    refused("version 2 (not resigned)", with_head([](Bytes &h) { put<uint16_t>(h, 4, 2); }, false), "version 2");
    refused("version 0", with_head([](Bytes &h) { put<uint16_t>(h, 4, 0); }), "version 0");
    refused("required bit 0", with_head([](Bytes &h) { put<uint16_t>(h, 6, 1); }), "bit 0");
    refused("required bit 15 (resigned)", with_head([](Bytes &h) { put<uint16_t>(h, 6, 0x8000); }), "bit 15");
    refused("required bit 3 (not resigned)", with_head([](Bytes &h) { put<uint16_t>(h, 6, 8); }, false), "bit 3");
    refused("reserved nonzero (resigned)", with_head([](Bytes &h) { put<uint32_t>(h, 44, 1); }), "reserved");
    refused("reserved nonzero (not resigned)", with_head([](Bytes &h) { put<uint32_t>(h, 44, 1); }, false),
            "reserved");
    refused("chunk_rows 0", with_head([](Bytes &h) { put<uint32_t>(h, 16, 0); }), "chunk_rows 0");
    refused("chunk_rows 2^24+1", with_head([](Bytes &h) { put<uint32_t>(h, 16, (1u << 24) + 1); }), "chunk_rows");
    refused("column_count 0", with_head([](Bytes &h) { put<uint32_t>(h, 24, 0); }), "column_count 0");
    refused("column_count 256", with_head([](Bytes &h) { put<uint32_t>(h, 24, 256); }), "column_count 256");
    refused("column_count 2^32-1", with_head([](Bytes &h) { put<uint32_t>(h, 24, 0xFFFFFFFFu); }), "column_count");
    refused("chunk_count wrong", with_head([&](Bytes &h) { put<uint32_t>(h, 20, get<uint32_t>(h, 20) + 1); }),
            "chunk_count");
    refused("chunk_count 2^32-1", with_head([](Bytes &h) { put<uint32_t>(h, 20, 0xFFFFFFFFu); }), "chunk_count");
    refused("rows 0 but chunks present", with_head([](Bytes &h) { put<uint64_t>(h, 8, 0); }), "chunk_count");
    refused("rows 2^64-1", with_head([](Bytes &h) { put<uint64_t>(h, 8, ~uint64_t(0)); }), "chunk_count");
    refused("section_length 2^26+1", with_head([](Bytes &h) { put<uint32_t>(h, 28, (1u << 26) + 1); }),
            "section_length");
    refused("section_length 2^32-1 (a 4 GiB section)", with_head([](Bytes &h) { put<uint32_t>(h, 28, 0xFFFFFFFFu); }),
            "section_length");
    refused("payload_length 2^62", with_head([](Bytes &h) { put<uint64_t>(h, 32, 1ull << 62); }), "file length");
    refused("payload_length 2^64-1", with_head([](Bytes &h) { put<uint64_t>(h, 32, ~uint64_t(0)); }), "file length");
    refused("column_count 11 in the header", with_head([](Bytes &h) { put<uint32_t>(h, 24, 11); }), "");
    refused("metadata_crc zero", with_head([](Bytes &h) { put<uint32_t>(h, 40, 0); }, false), "metadata_crc");

    // Lengths.
    refused("file longer by 1", cat(base, Bytes{0}), "file length");
    refused("file shorter by 1", Bytes(base.begin(), base.end() - 1), "file length");
    refused("file shorter than the header", Bytes(base.begin(), base.begin() + 20), "48-byte header");
    refused("empty file", Bytes{}, "48-byte header");
    refused("section_length +1 only (resigned)", with_head([&](Bytes &h) { put<uint32_t>(h, 28, get<uint32_t>(h, 28) + 1); }),
            "file length");
    // Both lengths move together and the checksum is right for the new range: only the blob sum can refuse it.
    for (int delta : {1, -1})
    {
        Raw r = r0;
        put<uint32_t>(r.head, 28, uint32_t(int64_t(get<uint32_t>(r.head, 28)) + delta));
        put<uint64_t>(r.head, 32, uint64_t(int64_t(get<uint64_t>(r.head, 32)) - delta));
        Bytes b = cat(cat(r.head, join_section(r0)), cat(r0.index, r0.payload));
        refused(std::string("section_length ") + (delta > 0 ? "+1" : "-1") + ", payload_length " +
                    (delta > 0 ? "-1" : "+1") + " (checksum valid)",
                resigned(b));
    }
    // A section with bytes after the third blob.
    {
        const Bytes longer = cat(join_section(r0), le32(0)), shorter(8, 0);
        refused("section with 4 bytes after the metadata blob", build(r0, true, true, &longer), "12 plus");
        refused("section shorter than its three lengths", build(r0, true, true, &shorter), "section");
    }
}

static void test_blob_mutations(const Bytes &base, const Bytes &tans, const Bytes &meta)
{
    const Raw rb = split(base), rt = split(tans);
    const Bytes decl = unzc(rb.blob[0], size_t(ZSTD_getFrameContentSize(rb.blob[0].data(), rb.blob[0].size())));
    auto with_blob = [](Raw r, int i, const Bytes &blob) {
        r.blob[i] = blob;
        return build(r);
    };
    refused("declaration content size 65537", with_blob(rb, 0, zc(Bytes(65537, 0))), "declaration");
    refused("declaration without content size", with_blob(rb, 0, zc(decl, true, false)), "content size");
    refused("declaration frame truncated", with_blob(rb, 0, Bytes(rb.blob[0].begin(), rb.blob[0].end() - 3)), "declaration");
    refused("declaration frame plus a trailing byte", with_blob(rb, 0, cat(rb.blob[0], Bytes{0})), "declaration");
    refused("declaration empty blob", with_blob(rb, 0, Bytes{}), "declaration");
    refused("declaration is a skippable frame", with_blob(rb, 0, cat(le32(0x184D2A50), cat(le32(4), Bytes(4, 'a')))),
            "skippable");
    refused("declaration is not zstd", with_blob(rb, 0, Bytes(30, 7)), "declaration");
    {
        Bytes f = zc(decl, true, true);
        f.back() ^= 1; // the content checksum
        refused("declaration content checksum wrong", with_blob(rb, 0, f), "declaration");
    }
    refused("declaration of one byte", with_blob(rb, 0, zc(Bytes{12})), "declaration");
    {
        Bytes d = decl;
        d[1] = uint8_t(get<uint32_t>(rb.head, 24)); // index_column == column_count
        refused("index_column equal to column_count", with_blob(rb, 0, zc(d)), "index_column");
        d[1] = 254;
        refused("index_column 254", with_blob(rb, 0, zc(d)), "index_column");
        d[1] = 255; // the bounds are not zero
        refused("no index column but bounds not zero (resigned)", with_blob(rb, 0, zc(d)), "no index column");
    }
    refused("model content size 4 MiB + 1", with_blob(rt, 1, zc(Bytes((4u << 20) + 1, 'x'))), "model");
    refused("model without content size", with_blob(rt, 1, zc(Bytes{'a', 'b', 'c'}, true, false)), "content size");
    refused("model is a truncated frame", with_blob(rt, 1, Bytes(rt.blob[1].begin(), rt.blob[1].end() - 2)), "model");
    {
        // What the container does not decide: whether a model is wanted. A file with a model and no modelled column
        // opens here and is refused by the layer that parses the declaration.
        accepted("model blob on a file with no modelled column (a later layer refuses it)", with_blob(rb, 1, zc(Bytes{1, 2, 3})));
        accepted("empty model blob (a later layer refuses it on a file with a modelled column)", with_blob(rt, 1, Bytes{}));
    }

    // Metadata.
    const Raw rm = split(meta);
    const Bytes &mb = rm.blob[2];
    std::vector<Bytes> entries;
    const uint32_t count = get<uint32_t>(mb, 0);
    for (size_t i = 4, n = 0; n < count; n++)
    {
        const size_t len = 1 + mb[i] + 4 + get<uint32_t>(mb, i + 1 + mb[i]);
        entries.emplace_back(mb.begin() + i, mb.begin() + i + len);
        i += len;
    }
    check(count >= 2, "the metadata corpus file has at least two entries");
    auto meta_with = [&](const Bytes &m) { return with_blob(rm, 2, m); };
    auto join_entries = [&](uint32_t n, const std::vector<Bytes> &es)
    {
        Bytes m = le32(n);
        for (const auto &e : es)
            m = cat(m, e);
        return m;
    };
    auto rest = std::vector<Bytes>(entries.begin() + 2, entries.end());
    auto two = [&](const Bytes &a, const Bytes &b)
    {
        std::vector<Bytes> es{a, b};
        es.insert(es.end(), rest.begin(), rest.end());
        return es;
    };
    accepted("metadata as written", meta_with(mb));
    refused("metadata keys swapped", meta_with(join_entries(count, two(entries[1], entries[0]))), "ascend");
    refused("metadata duplicate key", meta_with(join_entries(count, two(entries[0], entries[0]))), "ascend");
    refused("metadata trailing byte", meta_with(cat(mb, Bytes{0})), "after its last entry");
    {
        Bytes m = mb;
        put<uint32_t>(m, 0, 256);
        refused("metadata count 256", meta_with(m), "256 entries");
        put<uint32_t>(m, 0, count + 1);
        refused("metadata count one too many", meta_with(m), "");
    }
    {
        Bytes m = mb;
        const std::string upper = "test.coverage";
        auto it = std::search(m.begin(), m.end(), upper.begin(), upper.end());
        if (it == m.end())
            fail("metadata corpus has no test.coverage key");
        else
        {
            *it = 'T';
            refused("metadata key uppercase", meta_with(m), "outside [a-z0-9._-]");
        }
    }
    refused("metadata key length 0", meta_with(cat(cat(le32(1), Bytes{0}), le32(0))), "key");
    refused("metadata key length 65", meta_with(cat(cat(le32(1), cat(Bytes{65}, Bytes(65, 'a'))), le32(0))), "65 bytes");
    refused("metadata key with a space", meta_with(cat(cat(le32(1), Bytes{3, 'a', ' ', 'b'}), le32(0))), "outside");
    refused("metadata value_len overruns", meta_with(cat(cat(le32(1), Bytes{1, 'a'}), le32(1000))), "overruns");
    refused("metadata value_len 2^32-1", meta_with(cat(cat(le32(1), Bytes{1, 'a'}), le32(0xFFFFFFFFu))), "at most 2^24");
    refused("metadata value_len 2^24+1",
            meta_with(cat(cat(cat(le32(1), Bytes{1, 'a'}), le32((1u << 24) + 1)), Bytes((1u << 24) + 1, 0))),
            "at most 2^24");
    refused("metadata key cut off", meta_with(cat(cat(le32(1), Bytes{9}), Bytes{'a'})), "cut off");
    refused("metadata shorter than its count", meta_with(Bytes{1, 0}), "entry count");
    refused("metadata empty blob", meta_with(Bytes{}), "entry count");
    accepted("metadata count 0", meta_with(le32(0)));
    {
        std::vector<Bytes> many;
        Bytes m = le32(255);
        for (int i = 0; i < 255; i++)
        {
            char key[8];
            std::snprintf(key, sizeof key, "k%03d", i);
            m = cat(m, Bytes{4, uint8_t(key[0]), uint8_t(key[1]), uint8_t(key[2]), uint8_t(key[3])});
            m = cat(m, le32(0));
        }
        accepted("metadata 255 entries", meta_with(m));
    }
}

static void test_index_mutations(const Bytes &base)
{
    const Raw r0 = split(base);
    const uint32_t chunks = get<uint32_t>(r0.head, 20);
    const uint64_t payload = r0.payload.size();
    auto with_index = [&](auto fn)
    {
        Raw r = r0;
        fn(r.index);
        return build(r);
    };
    const size_t frames_at = 16 * size_t(chunks); // the frames of column 0 start here; column 1 chunk 0 after `chunks`
    const size_t entry = frames_at + 12 * chunks;
    refused("frame length beyond the payload",
            with_index([&](Bytes &ix) { put<uint32_t>(ix, entry + 8, uint32_t(payload + 1)); }), "exceeds payload_length");
    refused("frame offset 2^63", with_index([&](Bytes &ix) { put<uint64_t>(ix, entry, 1ull << 63); }), "exceeds");
    refused("frame offset 2^64-1, length 1",
            with_index([&](Bytes &ix)
                       {
                           put<uint64_t>(ix, entry, ~uint64_t(0));
                           put<uint32_t>(ix, entry + 8, 1);
                       }),
            "exceeds");
    refused("frame offset 2^64-1, length 2^32-1",
            with_index([&](Bytes &ix)
                       {
                           put<uint64_t>(ix, entry, ~uint64_t(0));
                           put<uint32_t>(ix, entry + 8, 0xFFFFFFFFu);
                       }),
            "exceeds");
    refused("frame length 2^32-1 at offset 0", with_index([&](Bytes &ix) { put<uint32_t>(ix, entry + 8, 0xFFFFFFFFu); }),
            "exceeds");
    accepted("frame ending exactly at the payload end",
             with_index([&](Bytes &ix)
                        {
                            put<uint64_t>(ix, entry, payload - 1);
                            put<uint32_t>(ix, entry + 8, 1);
                        }));
    accepted("frame of length 0 at the payload end",
             with_index([&](Bytes &ix)
                        {
                            put<uint64_t>(ix, entry, payload);
                            put<uint32_t>(ix, entry + 8, 0);
                        }));
    refused("frame of length 0 past the payload end",
            with_index([&](Bytes &ix)
                       {
                           put<uint64_t>(ix, entry, payload + 1);
                           put<uint32_t>(ix, entry + 8, 0);
                       }),
            "exceeds");

    // Frames may overlap and come in any order; the reader depends on none of it.
    {
        Raw r = r0;
        Bytes a(r.index.begin() + frames_at, r.index.begin() + frames_at + 12);
        std::copy(r.index.begin() + entry, r.index.begin() + entry + 12, r.index.begin() + frames_at);
        std::copy(a.begin(), a.end(), r.index.begin() + entry);
        const Bytes swapped_file = build(r); // the view points into it
        const Outcome o = try_open(swapped_file);
        check(o.opened, "swapped frame entries open");
        if (o.opened)
        {
            const FileView orig = open(base.data(), base.size());
            const auto swapped = o.view.frame_bytes(0, 0), original = orig.frame_bytes(0, 1);
            check(std::equal(swapped.begin(), swapped.end(), original.begin(), original.end()),
                  "swapped frame entries address the other frame");
        }
    }

    // Bounds.
    std::vector<std::pair<int64_t, int64_t>> b(chunks);
    for (uint32_t k = 0; k < chunks; k++)
        b[k] = {get<int64_t>(r0.index, 16 * k), get<int64_t>(r0.index, 16 * k + 8)};
    auto setb = [&](uint32_t k, int64_t f, int64_t l)
    {
        return with_index([&](Bytes &ix)
                          {
                              put<int64_t>(ix, 16 * k, f);
                              put<int64_t>(ix, 16 * k + 8, l);
                          });
    };
    refused("index first above last", setb(2, b[2].second, b[2].first), "above its last bound");
    refused("index chunk first below the previous last", setb(2, b[1].second - 1, b[2].second), "below the last bound");
    refused("index first INT64_MAX last INT64_MIN", setb(2, INT64_MAX, INT64_MIN), "above its last bound");
    accepted("index chunk first equal to the previous last", setb(2, b[1].second, b[2].second));
    accepted("index bounds that are not the column's values (the codec checks them)", setb(2, b[2].first + 1, b[2].second));
    accepted("index bounds first = last", setb(2, b[2].first, b[2].first));
}

// A file with no index column: every bound must be zero.
static void test_no_index_bounds(const Bytes &noindex)
{
    const Raw r0 = split(noindex);
    check(get<uint32_t>(r0.head, 20) >= 1, "no-index corpus file has a chunk");
    for (int field = 0; field < 2; field++)
    {
        Raw r = r0;
        put<int64_t>(r.index, 8 * field, 1);
        refused(std::string("no index column, bound ") + (field ? "last" : "first") + " not zero", build(r), "no index column");
    }
}

// Every bit of every checksummed byte: the header, the section and the index.
static void test_bit_flips()
{
    for (const std::string &name : corpus_names())
    {
        const Bytes file = read_file(kCorpus + name + ".ccf");
        const uint64_t front = 48 + get<uint32_t>(file, 28) + uint64_t(get<uint32_t>(file, 20)) * (16 + 12 * get<uint32_t>(file, 24));
        size_t accepted_flips = 0;
        for (size_t i = 0; i < front; i++)
            for (int bit = 0; bit < 8; bit++)
            {
                Bytes b = file;
                b[i] ^= uint8_t(1u << bit);
                const Outcome o = try_open(b);
                if (o.opened || o.kind != Kind::Format)
                {
                    accepted_flips++;
                    if (accepted_flips < 4)
                        fail(name + ": bit " + std::to_string(bit) + " of byte " + std::to_string(i) +
                             " flipped and not refused as format");
                }
                g_checks++;
            }
    }
}

// ----------------------------------------------------------------------------------------- range selection
struct RangeCase
{
    const char *name;
    std::vector<Bounds> bounds;
    int64_t start, stop;
    uint32_t begin, end;
};

static FileView synthetic_view(const std::vector<Bounds> &bounds, int index_column = 0)
{
    FileView v;
    v.header.chunk_count = uint32_t(bounds.size());
    v.header.chunk_rows = 10;
    v.header.rows = uint64_t(bounds.size()) * 10;
    v.bounds = bounds;
    v.index_column = index_column;
    return v;
}

// The definition of the selection: a chunk is wanted when some value of its closed interval is in `[start, stop)`.
static ChunkRange scan_chunks(const std::vector<Bounds> &bounds, int64_t start, int64_t stop)
{
    ChunkRange r{0, 0};
    bool any = false;
    for (uint32_t k = 0; k < bounds.size(); k++)
        if (start < stop && bounds[k].last >= start && bounds[k].first < stop)
        {
            if (!any)
                r.begin = k;
            r.end = k + 1;
            any = true;
        }
    return any ? r : ChunkRange{0, 0};
}

static void test_ranges()
{
    const std::vector<Bounds> dense{{0, 9}, {10, 19}, {20, 29}};
    const std::vector<Bounds> gaps{{0, 4}, {100, 104}, {200, 204}};
    const std::vector<Bounds> dup{{0, 5}, {5, 5}, {5, 9}, {9, 9}};
    const std::vector<Bounds> one{{7, 7}};
    const std::vector<Bounds> none;
    const std::vector<RangeCase> cases{
        {"dense: first value", dense, 0, 1, 0, 1},
        {"dense: last value of a chunk, exclusive next", dense, 9, 10, 0, 1},
        {"dense: first value of the next chunk", dense, 10, 11, 1, 2},
        {"dense: across an edge", dense, 9, 11, 0, 2},
        {"dense: everything", dense, 0, 30, 0, 3},
        {"dense: INT64 extremes", dense, INT64_MIN, INT64_MAX, 0, 3},
        {"dense: last value", dense, 29, 30, 2, 3},
        {"dense: beyond the end", dense, 30, 40, 0, 0},
        {"dense: stop at the first value is exclusive", dense, -5, 0, 0, 0},
        {"dense: stop just after the first value", dense, -5, 1, 0, 1},
        {"dense: start == stop", dense, 5, 5, 0, 0},
        {"dense: start > stop", dense, 7, 3, 0, 0},
        {"dense: start == stop on a chunk edge", dense, 20, 20, 0, 0},
        {"dense: middle chunk", dense, 19, 20, 1, 2},
        {"dense: INT64_MAX - 1", dense, INT64_MAX - 1, INT64_MAX, 0, 0},
        {"gaps: inside a gap", gaps, 5, 100, 0, 0},
        {"gaps: reaching into the next chunk", gaps, 5, 101, 1, 2},
        {"gaps: last value of the first chunk", gaps, 4, 5, 0, 1},
        {"gaps: from the end of one to the start of another", gaps, 104, 200, 1, 2},
        {"gaps: stop one past the next chunk's first value", gaps, 104, 201, 1, 3},
        {"gaps: spanning all", gaps, 3, 201, 0, 3},
        {"duplicates: the repeated value selects every chunk holding it", dup, 5, 6, 0, 3},
        {"duplicates: below the repeated value", dup, 4, 5, 0, 1},
        {"duplicates: above the repeated value", dup, 6, 9, 2, 3},
        {"duplicates: the second repeated value", dup, 9, 10, 2, 4},
        {"duplicates: empty at the repeated value", dup, 5, 5, 0, 0},
        {"single chunk of one value", one, 7, 8, 0, 1},
        {"single chunk: stop at the value", one, 6, 7, 0, 0},
        {"single chunk: start above the value", one, 8, 9, 0, 0},
        {"no chunks", none, 0, 10, 0, 0},
    };
    for (const RangeCase &c : cases)
    {
        const ChunkRange r = select_chunks(synthetic_view(c.bounds), c.start, c.stop);
        const bool empty = c.begin >= c.end;
        const bool ok = empty ? r.empty() : (r.begin == c.begin && r.end == c.end);
        check(ok, std::string(c.name) + ": got [" + std::to_string(r.begin) + "," + std::to_string(r.end) + ")");
    }
    try
    {
        select_chunks(synthetic_view(dense, -1), 0, 10);
        fail("a range read of a file with no index column was not refused");
    }
    catch (const Error &e)
    {
        check(e.kind == Kind::Argument, "a range read without an index column is an argument refusal");
    }
    try
    {
        select_chunks(synthetic_view(dense, -1), 5, 5);
        fail("an empty range on a file with no index column was not refused");
    }
    catch (const Error &)
    {
    }

    // Against the definition, on random ascending bounds with repeats and on the bounds of every corpus file.
    std::mt19937_64 rng(20261202);
    for (int round = 0; round < 3000; round++)
    {
        std::vector<Bounds> b;
        int64_t at = int64_t(rng() % 20) - 10;
        for (size_t k = rng() % 7; k > 0; k--)
        {
            const int64_t first = at + int64_t(rng() % 3);
            const int64_t last = first + int64_t(rng() % 4);
            b.push_back({first, last});
            at = last;
        }
        for (int64_t start = -12; start < 30; start += 1 + int64_t(rng() % 3))
            for (int64_t stop = start - 2; stop < start + 12; stop += 1 + int64_t(rng() % 4))
            {
                const ChunkRange got = select_chunks(synthetic_view(b), start, stop), want = scan_chunks(b, start, stop);
                if (got.empty() != want.empty() || (!got.empty() && (got.begin != want.begin || got.end != want.end)))
                {
                    fail("random bounds disagree with the scan for [" + std::to_string(start) + "," + std::to_string(stop) + ")");
                    return;
                }
            }
        g_checks++;
    }
    for (const std::string &name : corpus_names())
    {
        const Bytes file = read_file(kCorpus + name + ".ccf");
        const Outcome o = try_open(file);
        if (!o.opened)
            continue;
        if (o.view.index_column < 0)
        {
            try
            {
                select_chunks(o.view, 0, 1);
                fail(name + ": range on a file with no index column was not refused");
            }
            catch (const Error &)
            {
            }
            continue;
        }
        std::vector<int64_t> edges;
        for (const Bounds &b : o.view.bounds)
            for (int64_t d : {-1, 0, 1})
            {
                edges.push_back(b.first + d);
                edges.push_back(b.last + d);
            }
        edges.push_back(INT64_MIN);
        edges.push_back(INT64_MAX);
        for (int64_t s : edges)
            for (int64_t e : edges)
            {
                const ChunkRange got = select_chunks(o.view, s, e), want = scan_chunks(o.view.bounds, s, e);
                check(got.empty() == want.empty() && (got.empty() || (got.begin == want.begin && got.end == want.end)),
                      name + ": corpus bounds range [" + std::to_string(s) + "," + std::to_string(e) + ")");
            }
    }
}

// ----------------------------------------------------------------------------------------- writer
static WriteParts small_parts()
{
    static const Bytes frame_a{1, 2, 3}, frame_b{4, 5};
    WriteParts p;
    p.rows = 25;
    p.chunk_rows = 10;
    p.column_count = 2;
    p.declaration = {2, 0, 'x'}; // opaque here: column count 2, index column 0
    p.bounds = {{0, 9}, {10, 19}, {20, 24}};
    for (int i = 0; i < 6; i++)
        p.frames.push_back(i % 2 ? frame_b : frame_a);
    return p;
}

static void writer_refuses(const std::string &name, const std::function<void(WriteParts &)> &mutate)
{
    WriteParts p = small_parts();
    mutate(p);
    try
    {
        assemble(p);
        fail(name + ": assemble accepted it");
    }
    catch (const Error &e)
    {
        check(e.kind == Kind::Argument, name + ": refused with the wrong class: " + e.what());
    }
}

static void test_writer()
{
    {
        const WriteParts p = small_parts();
        const Bytes b = assemble(p);
        const Outcome o = try_open(b);
        check(o.opened, "a small synthetic file opens: " + o.message);
        if (o.opened)
        {
            check(o.view.header.chunk_count == 3 && o.view.chunk_length(2) == 5 && o.view.chunk_length(1) == 10,
                  "synthetic chunk geometry");
            check(o.view.index_column == 0 && o.view.model.empty() && o.view.metadata.empty(), "synthetic section");
            for (uint32_t c = 0; c < 2; c++)
                for (uint32_t k = 0; k < 3; k++)
                {
                    const auto f = o.view.frame_bytes(k, c), want = p.frames[c * 3 + k];
                    check(std::equal(f.begin(), f.end(), want.begin(), want.end()), "synthetic frame bytes");
                }
        }
    }
    {
        // No rows: no chunk, no index entry, no payload.
        WriteParts p = small_parts();
        p.rows = 0;
        p.bounds.clear();
        p.frames.clear();
        const Bytes file = assemble(p);
        const Outcome o = try_open(file);
        check(o.opened && o.view.header.chunk_count == 0 && o.view.frames.empty(), "empty table opens");
    }
    {
        // No index column: bounds zero. Metadata and a model.
        WriteParts p = small_parts();
        p.declaration[1] = 255;
        p.bounds.assign(3, Bounds{});
        p.model = {9, 9, 9};
        p.metadata = {{"a.b", {1}}, {"a.c", {}}, {"z", {2, 3}}};
        const Bytes file = assemble(p);
        const Outcome o = try_open(file);
        check(o.opened && o.view.index_column == -1 && o.view.model == p.model && o.view.metadata.size() == 3,
              "no-index table with model and metadata opens");
        if (o.opened)
        {
            const auto *v = o.view.find_metadata("z");
            check(v && *v == Bytes({2, 3}), "metadata lookup after a round trip");
            check(o.view.find_metadata("a.c") && o.view.find_metadata("a.c")->empty(), "empty metadata value");
        }
    }
    writer_refuses("chunk_rows 0", [](WriteParts &p) { p.chunk_rows = 0; });
    writer_refuses("chunk_rows 2^24+1", [](WriteParts &p) { p.chunk_rows = (1u << 24) + 1; });
    writer_refuses("0 columns", [](WriteParts &p) { p.column_count = 0; });
    writer_refuses("256 columns", [](WriteParts &p) { p.column_count = 256; });
    writer_refuses("more than 2^32 - 1 chunks", [](WriteParts &p) { p.rows = 1ull << 40; p.chunk_rows = 1; });
    writer_refuses("bounds of the wrong count", [](WriteParts &p) { p.bounds.pop_back(); });
    writer_refuses("frames of the wrong count", [](WriteParts &p) { p.frames.pop_back(); });
    writer_refuses("bounds first above last", [](WriteParts &p) { p.bounds[1] = {19, 10}; });
    writer_refuses("bounds going back", [](WriteParts &p) { p.bounds[2] = {5, 24}; });
    writer_refuses("bounds not zero without an index column", [](WriteParts &p) { p.declaration[1] = 255; });
    writer_refuses("index column out of range", [](WriteParts &p) { p.declaration[1] = 2; });
    writer_refuses("declaration without its prefix", [](WriteParts &p) { p.declaration = {2}; });
    writer_refuses("declaration above 65536", [](WriteParts &p) { p.declaration.assign(65537, 0); });
    writer_refuses("model above 4 MiB", [](WriteParts &p) { p.model.assign((4u << 20) + 1, 0); });
    writer_refuses("metadata key uppercase", [](WriteParts &p) { p.metadata = {{"A", {}}}; });
    writer_refuses("metadata key empty", [](WriteParts &p) { p.metadata = {{"", {}}}; });
    writer_refuses("metadata keys out of order", [](WriteParts &p) { p.metadata = {{"b", {}}, {"a", {}}}; });
    writer_refuses("metadata duplicate key", [](WriteParts &p) { p.metadata = {{"a", {}}, {"a", {}}}; });
    writer_refuses("metadata 256 entries", [](WriteParts &p)
                   {
                       for (int i = 0; i < 256; i++)
                           p.metadata.push_back({std::string("k") + std::to_string(1000 + i), {}});
                   });
    writer_refuses("metadata value above 2^24", [](WriteParts &p) { p.metadata = {{"a", Bytes((1u << 24) + 1)}}; });
}

// ----------------------------------------------------------------------------------------- hostile bytes
static void test_hostile()
{
    std::mt19937_64 rng(0x43434601);
    const std::vector<std::string> names = corpus_names();
    std::vector<Bytes> files;
    for (const auto &n : names)
        files.push_back(read_file(kCorpus + n + ".ccf"));

    // Truncated at every length: refused, never read past the end.
    size_t truncations = 0;
    for (size_t i = 0; i < files.size(); i++)
        for (size_t n = 0; n < files[i].size(); n++)
        {
            const Bytes cut(files[i].begin(), files[i].begin() + n);
            const Outcome o = try_open(cut);
            if (o.opened || o.kind != Kind::Format)
                fail(names[i] + " truncated to " + std::to_string(n) + " bytes was not refused as format");
            truncations++;
        }
    check(truncations > 0, "truncations ran");

    // Random strings, with and without a valid magic.
    for (int i = 0; i < 100000; i++)
    {
        Bytes b(rng() % 160);
        for (auto &x : b)
            x = uint8_t(rng());
        if (b.size() >= 4 && i % 2)
        {
            b[0] = 'C';
            b[1] = 'C';
            b[2] = 'F';
            b[3] = 0;
            if (b.size() >= 6 && i % 4 == 1)
                put<uint16_t>(b, 4, 1);
        }
        const Outcome o = try_open(b);
        if (o.opened)
            fail("a random string was accepted");
        g_checks++;
    }

    // Mutated corpus files: a few random bytes changed in the header, section or index, usually with the checksum made
    // right again so the rules behind it run. What opens must be self-consistent.
    size_t opened = 0;
    for (int i = 0; i < 100000; i++)
    {
        Bytes b = files[rng() % files.size()];
        const size_t front = std::min<size_t>(b.size(), 48 + get<uint32_t>(b, 28) + size_t(get<uint32_t>(b, 20)) * (16 + 12 * get<uint32_t>(b, 24)));
        const size_t region = i % 3 == 0 ? 48 : front; // a third of the rounds attack the header alone
        for (size_t m = 1 + rng() % 4; m > 0; m--)
        {
            const size_t at = rng() % region;
            if (rng() % 2)
                b[at] = uint8_t(rng());
            else
                b[at] ^= uint8_t(1u << (rng() % 8));
        }
        if (rng() % 4)
            b = resigned(b);
        const Outcome o = try_open(b);
        if (!o.opened)
        {
            if (o.kind != Kind::Format)
                fail("a mutated file was refused with the wrong class: " + o.message);
            continue;
        }
        opened++;
        const FileView &v = o.view;
        bool sound = v.frames.size() == size_t(v.header.column_count) * v.header.chunk_count &&
                     v.bounds.size() == v.header.chunk_count;
        for (const Frame &f : v.frames)
            sound = sound && f.offset <= b.size() && f.length <= b.size() - f.offset;
        if (!sound)
            fail("an opened mutated file has a frame outside the file");
        g_checks++;
    }
    std::printf("hostile: %zu truncations refused, 100000 random strings, 100000 mutated files (%zu still opened)\n",
                truncations, opened);
}

int main()
{
    const Bytes anchors = read_file(kCorpus + "anchors.ccf");
    test_corpus_round_trip();
    test_header_mutations(anchors);
    test_blob_mutations(anchors, read_file(kCorpus + "tans-size-class.ccf"), read_file(kCorpus + "metadata.ccf"));
    test_index_mutations(anchors);
    test_no_index_bounds(read_file(kCorpus + "no-index.ccf"));
    test_bit_flips();
    test_ranges();
    test_writer();
    test_hostile();
    std::printf("container_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
