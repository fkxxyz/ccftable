// Writing a file: the parts of a table become the bytes of spec/format.md, checked against the rules the reader applies.

#include "blob.hpp"
#include "wire.hpp"

namespace ccf
{
namespace
{

void append_blob(std::vector<uint8_t> &out, const uint8_t *bytes, size_t size)
{
    const size_t at = out.size();
    out.resize(at + 4 + size);
    store<uint32_t>(out.data() + at, static_cast<uint32_t>(size));
    if (size)
        std::memcpy(out.data() + at + 4, bytes, size);
}

} // namespace

std::vector<uint8_t> assemble(const WriteParts &p)
{
    Header h;
    h.rows = p.rows;
    h.chunk_rows = p.chunk_rows;
    h.column_count = p.column_count;
    const uint64_t chunks = p.chunk_rows ? chunks_of(p.rows, p.chunk_rows) : 0;
    if (chunks > UINT32_MAX)
        refuse(Kind::Argument, std::to_string(p.rows) + " rows in chunks of " + std::to_string(p.chunk_rows) +
                                   " make " + std::to_string(chunks) + " chunks, more than 2^32 - 1");
    h.chunk_count = static_cast<uint32_t>(chunks);
    h.section_length = 0; // known once the blobs are compressed
    if (std::string why = header_problem(h); !why.empty())
        refuse(Kind::Argument, why);

    if (p.declaration.size() > kMaxDeclaration)
        refuse(Kind::Argument, "declaration of " + std::to_string(p.declaration.size()) + " bytes is above 65536");
    if (p.model.size() > kMaxModel)
        refuse(Kind::Argument, "model of " + std::to_string(p.model.size()) + " bytes is above 4 MiB");
    int index_column;
    if (std::string why = declaration_prefix_problem(p.declaration, p.column_count, index_column); !why.empty())
        refuse(Kind::Argument, why);
    if (p.bounds.size() != h.chunk_count)
        refuse(Kind::Argument, std::to_string(p.bounds.size()) + " bounds for " + std::to_string(h.chunk_count) +
                                   " chunks");
    if (std::string why = bounds_problem(p.bounds, index_column >= 0); !why.empty())
        refuse(Kind::Argument, why);
    const uint64_t entries = uint64_t(h.column_count) * h.chunk_count;
    if (p.frames.size() != entries)
        refuse(Kind::Argument, std::to_string(p.frames.size()) + " frames for " + std::to_string(h.column_count) +
                                   " columns of " + std::to_string(h.chunk_count) + " chunks");
    uint64_t payload = 0;
    for (const auto &f : p.frames)
    {
        if (f.size() > UINT32_MAX)
            refuse(Kind::Argument, "a frame of " + std::to_string(f.size()) + " bytes does not fit a 32-bit length");
        if (payload > UINT64_MAX - f.size())
            refuse(Kind::Argument, "the frames together exceed 2^64 bytes");
        payload += f.size();
    }

    // Section.
    std::vector<uint8_t> section;
    const std::vector<uint8_t> declaration = deflate_blob(p.declaration.data(), p.declaration.size());
    append_blob(section, declaration.data(), declaration.size());
    if (p.model.empty())
        append_blob(section, nullptr, 0);
    else
    {
        const std::vector<uint8_t> model = deflate_blob(p.model.data(), p.model.size());
        append_blob(section, model.data(), model.size());
    }
    const std::vector<uint8_t> metadata = serialize_metadata(p.metadata);
    append_blob(section, metadata.data(), metadata.size());
    if (section.size() > kMaxSectionLength)
        refuse(Kind::Argument, "section of " + std::to_string(section.size()) + " bytes is above 2^26");
    h.section_length = static_cast<uint32_t>(section.size());
    h.payload_length = payload;

    const size_t index_length = size_t(h.chunk_count) * kBoundsSize + size_t(entries) * kFrameEntrySize;
    const size_t front = kHeaderSize + section.size() + index_length;
    std::vector<uint8_t> out;
    out.reserve(front + payload);
    out.resize(front);
    std::memcpy(out.data() + kHeaderSize, section.data(), section.size());
    uint8_t *bounds = out.data() + kHeaderSize + section.size();
    for (size_t k = 0; k < p.bounds.size(); k++)
    {
        store<int64_t>(bounds + k * kBoundsSize, p.bounds[k].first);
        store<int64_t>(bounds + k * kBoundsSize + 8, p.bounds[k].last);
    }
    uint8_t *frames = bounds + size_t(h.chunk_count) * kBoundsSize;
    uint64_t offset = 0;
    for (size_t i = 0; i < p.frames.size(); i++)
    {
        store<uint64_t>(frames + i * kFrameEntrySize, offset);
        store<uint32_t>(frames + i * kFrameEntrySize + 8, static_cast<uint32_t>(p.frames[i].size()));
        offset += p.frames[i].size();
    }
    write_header(out.data(), h, 0);
    write_header(out.data(), h, metadata_crc(out.data(), front));
    for (const auto &f : p.frames)
        out.insert(out.end(), f.begin(), f.end());
    return out;
}

} // namespace ccf
