// Containers through the C ABI (spec/container.md): the head, a slot, the walk, the writer's plan and verification, on
// containers made from the conformance corpus and then damaged byte by byte. The list of malformed containers with the
// class each must give is tools/second_reader/mutations_container.py, which the Python tests run against the library;
// here the same rules run under the sanitizers, with sweeps no list could hold: every flipped bit of the head and of the
// slots, every length the file could have been cut to, every damaged byte of the segments.

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "ccf.h"
#include "layout/layout.hpp"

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

namespace
{

Bytes read(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}

Bytes corpus(const std::string &name)
{
    return read("spec/conformance/" + name + ".ccf");
}

int32_t slots_of(const Bytes &c)
{
    return ccf_container_slots(c.data(), int64_t(c.size()));
}

struct Read
{
    int32_t status;
    uint64_t offset;
    uint32_t length;
};

Read slot(const Bytes &c, int32_t k)
{
    Read r{0, 0, 0};
    r.status = ccf_container_slot(c.data(), int64_t(c.size()), k, &r.offset, &r.length);
    return r;
}

int32_t verify(const Bytes &c, ccf_container_report *report = nullptr)
{
    ccf_container_report ignored{};
    return ccf_container_verify(c.data(), int64_t(c.size()), 1, report ? report : &ignored);
}

int32_t plan(const Bytes &c, int32_t k, const Bytes &segment, ccf_container_put *out)
{
    return ccf_container_plan_put(c.data(), int64_t(c.size()), k, segment.data(), int64_t(segment.size()), out);
}

// The three steps of "Writing", on bytes: cut, append the zeros and the segment, then write the slot in place.
Bytes apply(Bytes c, const ccf_container_put &p, const Bytes &segment)
{
    c.resize(p.cut);
    c.resize(p.offset);
    c.insert(c.end(), segment.begin(), segment.end());
    std::memcpy(c.data() + p.slot_at, p.slot, 16);
    return c;
}

Bytes put(const Bytes &c, int32_t k, const std::string &name)
{
    const Bytes segment = corpus(name);
    ccf_container_put p{};
    if (plan(c, k, segment, &p) != CCF_OK)
        return {};
    return apply(c, p, segment);
}

Bytes create(int32_t slots)
{
    Bytes head(size_t(ccf_container_create(slots, nullptr, 0)));
    ccf_container_create(slots, head.data(), int64_t(head.size()));
    return head;
}

Bytes make(int32_t slots, std::initializer_list<std::pair<int32_t, const char *>> files)
{
    Bytes c = create(slots);
    for (const auto &[k, name] : files)
        c = put(c, k, name);
    return c;
}

// A slot's 16 bytes with a valid checksum, written over slot `k`.
Bytes with_slot(Bytes c, int32_t k, uint64_t offset, uint32_t length)
{
    uint8_t raw[16] = {};
    std::memcpy(raw, &offset, 8);
    std::memcpy(raw + 8, &length, 4);
    const uint32_t crc = ccf::crc32(raw, 12);
    std::memcpy(raw + 12, &crc, 4);
    std::memcpy(c.data() + 16 + 16 * size_t(k), raw, 16);
    return c;
}

Bytes with_slots_header(Bytes c, uint32_t slots)
{
    std::memcpy(c.data() + 8, &slots, 4);
    const uint32_t crc = ccf::crc32(c.data(), 12);
    std::memcpy(c.data() + 12, &crc, 4);
    return c;
}

bool refusal(int32_t status)
{
    return status == CCF_FORMAT || status == CCF_SCHEMA;
}

void test_create()
{
    CHECK(ccf_container_create(6, nullptr, 0) == 16 + 16 * 6);
    Bytes small(16 + 16 * 6, 0xAA);
    CHECK(ccf_container_create(6, small.data(), 10) == 16 + 16 * 6 && small[0] == 0xAA); // too small: nothing written
    const Bytes c = create(6);
    CHECK(c.size() == 112 && std::memcmp(c.data(), "CCFC", 4) == 0 && slots_of(c) == 6);
    CHECK(slot(c, 0).status == CCF_SLOT_EMPTY && slot(c, 5).status == CCF_SLOT_EMPTY);
    CHECK(slot(c, 6).status == CCF_ARGUMENT && slot(c, -1).status == CCF_ARGUMENT);
    CHECK(slots_of(create(65536)) == 65536);
    for (int32_t bad : {0, -1, 65537, 1 << 30})
        CHECK(ccf_container_create(bad, nullptr, 0) == CCF_ARGUMENT);
    CHECK(ccf_container_slots(nullptr, 0) == CCF_ARGUMENT);
    CHECK(ccf_container_slots(c.data(), -1) == CCF_ARGUMENT);
}

void test_head_and_slot_rules(const Bytes &base)
{
    CHECK(slots_of(Bytes(15, 0)) == CCF_FORMAT && slots_of(Bytes(1, 'C')) == CCF_FORMAT);
    CHECK(slots_of(Bytes(base.begin(), base.begin() + 111)) == CCF_FORMAT); // ends one byte inside the table
    CHECK(slots_of(Bytes(base.begin(), base.begin() + 112)) == 6);
    CHECK(slots_of(with_slots_header(base, 0)) == CCF_FORMAT && slots_of(with_slots_header(base, 65537)) == CCF_FORMAT);
    CHECK(slots_of(with_slots_header(base, 7)) == 7); // a longer table over the first segment: only slot 6 is garbage
    CHECK(slot(with_slots_header(base, 7), 6).status == CCF_FORMAT);
    Bytes v2 = base;
    v2[4] = 2;
    CHECK(slots_of(v2) == CCF_FORMAT); // refused by its version, though its checksum is also wrong
    const Read s3 = slot(base, 3);
    CHECK(s3.status == CCF_SLOT_FILLED && s3.offset % 8 == 0 && s3.offset >= 112 && s3.length == corpus("metadata").size());
    CHECK(slot(with_slot(base, 3, s3.offset + 4, s3.length), 3).status == CCF_FORMAT);
    CHECK(slot(with_slot(base, 3, 104, s3.length), 3).status == CCF_FORMAT);
    CHECK(slot(with_slot(base, 3, s3.offset, 0), 3).status == CCF_FORMAT);
    CHECK(slot(with_slot(base, 3, UINT64_MAX - 7, 16), 3).status == CCF_FORMAT);
    CHECK(slot(with_slot(base, 3, uint64_t{1} << 63, 16), 3).status == CCF_SLOT_ABSENT);
    CHECK(slot(with_slot(base, 3, s3.offset + 4, s3.length), 5).status == CCF_SLOT_FILLED); // the others stay readable
    Bytes torn = base;
    torn[16 + 16 * 2 + 15] = 1;
    CHECK(slot(torn, 2).status == CCF_FORMAT && slot(torn, 3).status == CCF_SLOT_FILLED);
    ccf_container_report report{};
    CHECK(ccf_container_verify(base.data(), int64_t(base.size()), 1, nullptr) == CCF_ARGUMENT);
    CHECK(ccf_container_verify(nullptr, 0, 1, &report) == CCF_ARGUMENT);
}

void test_verify(const Bytes &base)
{
    ccf_container_report r{};
    CHECK(verify(base, &r) == CCF_OK && r.filled == 4 && r.dead == 0 && r.dead_bytes == 0 && r.tail_bytes == 0);
    CHECK(verify(create(3), &r) == CCF_OK && r.filled == 0);
    const Read s1 = slot(base, 1), s3 = slot(base, 3);
    const uint64_t end = slot(base, 5).offset + slot(base, 5).length;

    Bytes dead = put(base, 3, "metadata"); // replaced: the old segment is dead
    CHECK(verify(dead, &r) == CCF_OK && r.filled == 4 && r.dead == 1 && r.dead_bytes == s3.length);
    Bytes flipped = dead; // a dead segment is not decoded
    flipped[s3.offset + s3.length - 1] ^= 0xFF;
    CHECK(verify(flipped, &r) == CCF_OK && r.dead == 1);
    flipped = dead;
    flipped[s3.offset] = 'X'; // but its magic ends the walk, and the slots after it are then in the tail
    CHECK(verify(flipped) == CCF_FORMAT);

    Bytes tail = base;
    tail.resize(end + 5);
    CHECK(verify(tail, &r) == CCF_OK && r.tail_bytes == 5);
    const Bytes partial = corpus("bars-gaps");
    tail.insert(tail.end(), partial.begin(), partial.begin() + 47);
    CHECK(verify(tail, &r) == CCF_OK && r.tail_bytes == 52);
    tail.resize(end + (8 - end % 8) % 8);
    tail.insert(tail.end(), partial.begin(), partial.begin() + 100);
    CHECK(verify(tail, &r) == CCF_OK && r.tail_bytes == int64_t(tail.size() - end) && r.dead == 0);
    CHECK(verify(with_slot(tail, 2, (end + 7) & ~uint64_t{7}, 100)) == CCF_FORMAT); // a slot in the tail
    Bytes wraps = base; // a header whose length wraps ends the walk
    wraps.resize(end + (8 - end % 8) % 8);
    Bytes huge(48, 0);
    std::memcpy(huge.data(), "CCF", 4);
    std::memset(huge.data() + 16, 0xFF, 16);
    wraps.insert(wraps.end(), huge.begin(), huge.end());
    CHECK(verify(wraps, &r) == CCF_OK && r.tail_bytes == int64_t(wraps.size() - end));

    Bytes padding = base; // five zero bytes follow the segment of slot 1; one that is not zero ends the walk there
    padding[s1.offset + s1.length + 4] = 1;
    CHECK(s1.length % 8 == 3 && verify(padding) == CCF_FORMAT);
    CHECK(verify(with_slot(base, 2, s3.offset, s3.length)) == CCF_FORMAT);           // two slots, one segment
    CHECK(verify(with_slot(base, 3, s3.offset + 8, s3.length - 8)) == CCF_FORMAT);  // in the middle of a segment
    CHECK(verify(with_slot(base, 3, s3.offset, s3.length - 8)) == CCF_FORMAT);      // shorter than its segment
    Bytes bad_frame = base; // a live segment's own refusal, named by its slot
    bad_frame[s3.offset + s3.length - 1] ^= 1;
    CHECK(verify(bad_frame) == CCF_FORMAT && std::string(ccf_last_error()).find("slot 3: ") == 0);
    Bytes version = base;
    version[s3.offset + 4] = 2;
    CHECK(verify(version) == CCF_FORMAT);
    CHECK(verify(with_slot(base, 4, 112, 40)) == CCF_FORMAT); // 40 bytes at the first segment: a length that is not its

    // The frozen containers of the corpus.
    struct Expect { const char *name; bool ok; int64_t filled, dead, dead_bytes; };
    for (const Expect &e : {Expect{"basic", true, 4, 0, 0}, Expect{"dead", true, 4, 1, 405}, Expect{"unfinished", true, 4, 0, 0},
                            Expect{"absent", false, 0, 0, 0}, Expect{"wide", true, 2, 0, 0}})
    {
        const Bytes c = read(std::string("spec/conformance/container/") + e.name + ".ccfc");
        CHECK(!c.empty());
        const int32_t status = verify(c, &r);
        CHECK(e.ok ? status == CCF_OK && r.filled == e.filled && r.dead == e.dead && r.dead_bytes == e.dead_bytes
                   : status == CCF_FORMAT);
    }
}

void test_plan(const Bytes &base)
{
    ccf_container_put p{};
    const Bytes metadata = corpus("metadata");
    const uint64_t end = slot(base, 5).offset + slot(base, 5).length;
    CHECK(plan(base, 4, metadata, &p) == CCF_OK && p.cut == end && p.offset == ((end + 7) & ~uint64_t{7}) && p.slot_at == 16 + 16 * 4);
    CHECK(verify(apply(base, p, metadata)) == CCF_OK && slot(apply(base, p, metadata), 4).offset == p.offset);
    Bytes junk = base; // an unfinished append is cut
    junk.insert(junk.end(), 77, 0x5A);
    CHECK(plan(junk, 4, metadata, &p) == CCF_OK && p.cut == end);
    CHECK(verify(apply(junk, p, metadata)) == CCF_OK);
    CHECK(plan(create(2), 0, metadata, &p) == CCF_OK && p.cut == 48 && p.offset == 48);

    CHECK(plan(base, 6, metadata, &p) == CCF_ARGUMENT && plan(base, -1, metadata, &p) == CCF_ARGUMENT);
    CHECK(plan(base, 4, Bytes{}, &p) == CCF_ARGUMENT);
    CHECK(refusal(plan(base, 4, Bytes(100, 7), &p)));
    Bytes other = metadata;
    other[4] = 2;
    CHECK(refusal(plan(base, 4, other, &p)));
    Bytes torn = base; // a slot other than the one written that is torn, or beyond the file, leaves the end unknown
    torn[16 + 16 * 3 + 15] ^= 1;
    CHECK(plan(torn, 4, metadata, &p) == CCF_FORMAT);
    CHECK(plan(torn, 3, metadata, &p) == CCF_OK && p.cut == end); // the torn slot is written again
    CHECK(verify(apply(torn, p, metadata)) == CCF_OK);
    const Bytes shorter(base.begin(), base.end() - 1);
    CHECK(plan(shorter, 4, metadata, &p) == CCF_FORMAT);
    CHECK(plan(shorter, 5, metadata, &p) == CCF_OK && p.cut == slot(base, 3).offset + slot(base, 3).length);
    CHECK(plan(Bytes(20, 0), 0, metadata, &p) == CCF_FORMAT);
    CHECK(ccf_container_plan_put(base.data(), int64_t(base.size()), 4, nullptr, 0, &p) == CCF_ARGUMENT);
    CHECK(ccf_container_plan_put(base.data(), int64_t(base.size()), 4, metadata.data(), int64_t(metadata.size()), nullptr) == CCF_ARGUMENT);
}

// A container written whole: each segment placed by plan_add from the end of the one before, the head rewritten at the end.
void test_plan_add(const Bytes &base)
{
    const std::pair<int32_t, const char *> files[] = {{0, "bars-contiguous"}, {1, "bars-chunks"}, {3, "metadata"}, {5, "ordinal-index"}};
    Bytes whole = create(6);
    uint64_t end = 0;
    ccf_container_put p{};
    for (const auto &[k, name] : files)
    {
        const Bytes segment = corpus(name);
        CHECK(ccf_container_plan_add(6, k, end, segment.data(), int64_t(segment.size()), &p) == CCF_OK);
        CHECK(p.cut == (end ? end : 112) && p.offset % 8 == 0 && p.slot_at == 16 + 16 * uint64_t(k));
        whole.resize(p.offset);
        whole.insert(whole.end(), segment.begin(), segment.end());
        std::memcpy(whole.data() + p.slot_at, p.slot, 16);
        end = p.offset + segment.size();
    }
    CHECK(whole == base && verify(whole) == CCF_OK); // the same bytes as put one by one

    const Bytes metadata = corpus("metadata");
    const int64_t n = int64_t(metadata.size());
    CHECK(ccf_container_plan_add(6, 4, 0, metadata.data(), n, &p) == CCF_OK && p.cut == 112 && p.offset == 112);
    CHECK(ccf_container_plan_add(6, 4, 50, metadata.data(), n, &p) == CCF_OK && p.cut == 112); // before the segments: from the table's end
    CHECK(ccf_container_plan_add(6, 4, 1001, metadata.data(), n, &p) == CCF_OK && p.cut == 1001 && p.offset == 1008);
    CHECK(ccf_container_plan_add(1, 0, 0, metadata.data(), n, &p) == CCF_OK && p.offset == 32);
    CHECK(ccf_container_plan_add(65536, 65535, 0, metadata.data(), n, &p) == CCF_OK && p.slot_at == 16 + 16 * 65535u);
    CHECK(ccf_container_plan_add(6, 6, 0, metadata.data(), n, &p) == CCF_ARGUMENT);
    CHECK(ccf_container_plan_add(6, -1, 0, metadata.data(), n, &p) == CCF_ARGUMENT);
    for (int32_t slots : {0, -1, 65537})
        CHECK(ccf_container_plan_add(slots, 0, 0, metadata.data(), n, &p) == CCF_ARGUMENT);
    CHECK(ccf_container_plan_add(6, 4, 0, metadata.data(), 0, &p) == CCF_ARGUMENT);
    CHECK(ccf_container_plan_add(6, 4, 0, nullptr, n, &p) == CCF_ARGUMENT);
    CHECK(ccf_container_plan_add(6, 4, 0, metadata.data(), n, nullptr) == CCF_ARGUMENT);
    const Bytes junk(100, 7);
    CHECK(refusal(ccf_container_plan_add(6, 4, 0, junk.data(), int64_t(junk.size()), &p)));
    CHECK(ccf_container_plan_add(6, 4, uint64_t{1} << 63, metadata.data(), n, &p) == CCF_ARGUMENT);
    CHECK(ccf_container_plan_add(6, 4, UINT64_MAX - 3, metadata.data(), n, &p) == CCF_ARGUMENT);
    CHECK(ccf_container_plan_add(6, 4, (uint64_t{1} << 63) - 1 - n, metadata.data(), n, &p) == CCF_ARGUMENT); // rounds up past the limit
}

void test_sweeps(const Bytes &base)
{
    const size_t head = 112;
    // Every flipped bit of the header is refused and of a slot refuses that slot alone: CRC-32 sees every one-bit change.
    for (size_t byte = 0; byte < head; byte++)
        for (int bit = 0; bit < 8; bit++)
        {
            Bytes c = base;
            c[byte] ^= uint8_t(1 << bit);
            if (byte < 16)
            {
                CHECK(slots_of(c) == CCF_FORMAT);
                continue;
            }
            const int32_t hit = int32_t((byte - 16) / 16);
            CHECK(slots_of(c) == 6);
            for (int32_t k = 0; k < 6; k++)
                CHECK(k == hit ? slot(c, k).status == CCF_FORMAT : slot(c, k).status == slot(base, k).status);
        }
    // Every length the file could have been cut to: the slots whose segment is whole are filled, the others absent, and
    // verification passes at the full length alone.
    for (size_t size = 1; size <= base.size(); size++)
    {
        const Bytes c(base.begin(), base.begin() + long(size));
        if (size < head)
        {
            CHECK(slots_of(c) == CCF_FORMAT && verify(c) == CCF_FORMAT);
            continue;
        }
        for (int32_t k : {0, 1, 3, 5})
        {
            const Read s = slot(base, k);
            CHECK(slot(c, k).status == (s.offset + s.length <= size ? CCF_SLOT_FILLED : CCF_SLOT_ABSENT));
        }
        CHECK((verify(c) == CCF_OK) == (size == base.size()));
    }
    // Every damaged byte: a refusal of the format or the schema, or a container that still verifies; never a crash and
    // never the library's internal status. (A stride keeps the test short: each verification decodes four files.)
    for (size_t at = head; at < base.size(); at += 11)
    {
        Bytes c = base;
        c[at] ^= 0xFF;
        const int32_t status = verify(c);
        CHECK(status == CCF_OK || refusal(status));
        c[at] = base[at] ^ 0x01;
        const int32_t one = verify(c);
        CHECK(one == CCF_OK || refusal(one));
    }
}

} // namespace

int main()
{
    if (!std::filesystem::exists("spec/conformance/bars-chunks.ccf"))
    {
        std::fprintf(stderr, "container_test: run it from the repository root\n");
        return 1;
    }
    const Bytes base = make(6, {{0, "bars-contiguous"}, {1, "bars-chunks"}, {3, "metadata"}, {5, "ordinal-index"}});
    CHECK(!base.empty() && base.size() == 10719);
    test_create();
    test_head_and_slot_rules(base);
    test_verify(base);
    test_plan(base);
    test_plan_add(base);
    test_sweeps(base);
    std::printf("container_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
