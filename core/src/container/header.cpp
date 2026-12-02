// The 48-byte header and the numbers every other part of the container is checked against (spec/format.md, "Header").

#include "wire.hpp"

namespace ccf
{
namespace
{

constexpr uint8_t kMagic[4] = {'C', 'C', 'F', 0};
constexpr size_t kCrcOffset = 40;

} // namespace

std::string header_problem(const Header &h)
{
    if (h.version != kVersion)
        return "version " + std::to_string(h.version) + " is not readable (this reader reads version 1)";
    if (h.required != 0)
    {
        int bit = 0;
        while (!((h.required >> bit) & 1))
            bit++;
        return "required feature bit " + std::to_string(bit) + " is set and not understood";
    }
    if (h.chunk_rows == 0 || h.chunk_rows > kMaxChunkRows)
        return "chunk_rows " + std::to_string(h.chunk_rows) + " is outside 1 to 2^24";
    if (h.column_count == 0 || h.column_count > kMaxColumns)
        return "column_count " + std::to_string(h.column_count) + " is outside 1 to 255";
    if (const uint64_t want = chunks_of(h.rows, h.chunk_rows); h.chunk_count != want)
        return "chunk_count " + std::to_string(h.chunk_count) + " differs from ceil(rows / chunk_rows) = " +
               std::to_string(want) + " for " + std::to_string(h.rows) + " rows of " + std::to_string(h.chunk_rows);
    if (h.section_length > kMaxSectionLength)
        return "section_length " + std::to_string(h.section_length) + " is above 2^26";
    return {};
}

Header parse_header(const uint8_t *p, uint32_t &crc)
{
    if (std::memcmp(p, kMagic, sizeof kMagic) != 0)
        refuse(Kind::Format, "not a CCF file: the first four bytes are not 'CCF' and a zero byte");
    Header h;
    h.version = load<uint16_t>(p + 4);
    h.required = load<uint16_t>(p + 6);
    h.rows = load<uint64_t>(p + 8);
    h.chunk_rows = load<uint32_t>(p + 16);
    h.chunk_count = load<uint32_t>(p + 20);
    h.column_count = load<uint32_t>(p + 24);
    h.section_length = load<uint32_t>(p + 28);
    h.payload_length = load<uint64_t>(p + 32);
    crc = load<uint32_t>(p + kCrcOffset);
    if (std::string why = header_problem(h); !why.empty())
        refuse(Kind::Format, why);
    if (const uint32_t reserved = load<uint32_t>(p + 44); reserved != 0)
        refuse(Kind::Format, "reserved header field is " + std::to_string(reserved) + ", not zero");
    return h;
}

void write_header(uint8_t *p, const Header &h, uint32_t crc)
{
    std::memcpy(p, kMagic, sizeof kMagic);
    store<uint16_t>(p + 4, h.version);
    store<uint16_t>(p + 6, h.required);
    store<uint64_t>(p + 8, h.rows);
    store<uint32_t>(p + 16, h.chunk_rows);
    store<uint32_t>(p + 20, h.chunk_count);
    store<uint32_t>(p + 24, h.column_count);
    store<uint32_t>(p + 28, h.section_length);
    store<uint64_t>(p + 32, h.payload_length);
    store<uint32_t>(p + kCrcOffset, crc);
    store<uint32_t>(p + 44, 0);
}

uint32_t metadata_crc(const uint8_t *file, size_t covered)
{
    uint8_t head[kHeaderSize];
    std::memcpy(head, file, kHeaderSize);
    store<uint32_t>(head + kCrcOffset, 0);
    return crc32(file + kHeaderSize, covered - kHeaderSize, crc32(head, kHeaderSize));
}

std::string declaration_prefix_problem(const std::vector<uint8_t> &declaration, uint32_t column_count,
                                       int &index_column)
{
    if (declaration.size() < 2)
        return "declaration of " + std::to_string(declaration.size()) + " bytes has no column count and index column";
    const uint8_t b = declaration[1];
    if (b != kNoIndexColumn && b >= column_count)
        return "index_column " + std::to_string(b) + " is neither 255 nor below the column count " +
               std::to_string(column_count);
    index_column = b == kNoIndexColumn ? -1 : b;
    return {};
}

} // namespace ccf
