// Reading a file: the checks of spec/format.md that need no decompression of a frame.

#include "blob.hpp"
#include "wire.hpp"

namespace ccf
{
namespace
{

struct Blobs
{
    const uint8_t *declaration, *model, *metadata;
    size_t declaration_size, model_size, metadata_size;
};

// The section is three blobs, each a 4-byte length and its bytes, and nothing else.
Blobs split_section(const uint8_t *section, size_t length)
{
    static const char *const names[3] = {"declaration", "model", "metadata"};
    const uint8_t *at[3];
    size_t size[3];
    size_t pos = 0;
    for (int i = 0; i < 3; i++)
    {
        if (length - pos < 4)
            refuse(Kind::Format, std::string("section ends before the length of its ") + names[i] + " blob");
        const uint32_t n = load<uint32_t>(section + pos);
        pos += 4;
        if (n > length - pos)
            refuse(Kind::Format, std::string("section's ") + names[i] + " blob of " + std::to_string(n) +
                                     " bytes overruns the section, " + std::to_string(length - pos) + " bytes left");
        at[i] = section + pos;
        size[i] = n;
        pos += n;
    }
    if (pos != length)
        refuse(Kind::Format, "section_length " + std::to_string(length) + " is not 12 plus its blob lengths (" +
                                 std::to_string(pos) + ")");
    return {at[0], at[1], at[2], size[0], size[1], size[2]};
}

} // namespace

FileView open(const uint8_t *data, size_t size)
{
    if (size < kHeaderSize)
        refuse(Kind::Format, "file of " + std::to_string(size) + " bytes is shorter than its 48-byte header");
    FileView v;
    v.data = data;
    v.size = size;
    uint32_t crc;
    const Header h = parse_header(data, crc);
    v.header = h;

    // Both products fit 64 bits: at most 2^32 * (16 + 12 * 255) and 2^26.
    const uint64_t index_length = uint64_t(h.chunk_count) * (kBoundsSize + kFrameEntrySize * h.column_count);
    const uint64_t front = kHeaderSize + uint64_t(h.section_length) + index_length;
    if (front > size || size - front != h.payload_length)
        refuse(Kind::Format, "file length " + std::to_string(size) + " differs from 48 + section_length " +
                                 std::to_string(h.section_length) + " + index " + std::to_string(index_length) +
                                 " + payload_length " + std::to_string(h.payload_length));
    if (metadata_crc(data, front) != crc)
        refuse(Kind::Format, "metadata_crc does not match the header, section and index");

    // Section.
    const Blobs b = split_section(data + kHeaderSize, h.section_length);
    v.declaration = inflate_blob(b.declaration, b.declaration_size, kMaxDeclaration, "declaration");
    if (b.model_size != 0)
        v.model = inflate_blob(b.model, b.model_size, kMaxModel, "model");
    v.metadata = parse_metadata(b.metadata, b.metadata_size);
    if (std::string why = declaration_prefix_problem(v.declaration, h.column_count, v.index_column); !why.empty())
        refuse(Kind::Format, why);

    // Index.
    const uint8_t *bounds = data + kHeaderSize + h.section_length;
    const uint8_t *frames = bounds + size_t(h.chunk_count) * kBoundsSize;
    const size_t payload = size_t(front);
    v.bounds.resize(h.chunk_count);
    for (uint32_t k = 0; k < h.chunk_count; k++)
    {
        v.bounds[k].first = load<int64_t>(bounds + size_t(k) * kBoundsSize);
        v.bounds[k].last = load<int64_t>(bounds + size_t(k) * kBoundsSize + 8);
    }
    if (std::string why = bounds_problem(v.bounds, v.index_column >= 0); !why.empty())
        refuse(Kind::Format, why);
    const size_t entries = size_t(h.column_count) * h.chunk_count;
    v.frames.resize(entries);
    for (size_t i = 0; i < entries; i++)
    {
        const uint64_t offset = load<uint64_t>(frames + i * kFrameEntrySize);
        const uint32_t length = load<uint32_t>(frames + i * kFrameEntrySize + 8);
        if (length > h.payload_length || offset > h.payload_length - length)
            refuse(Kind::Format, "frame of column " + std::to_string(i / h.chunk_count) + " chunk " +
                                     std::to_string(i % h.chunk_count) + " at offset " + std::to_string(offset) +
                                     " with length " + std::to_string(length) + " exceeds payload_length " +
                                     std::to_string(h.payload_length));
        v.frames[i] = {payload + offset, length};
    }
    return v;
}

} // namespace ccf
