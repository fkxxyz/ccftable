// The metadata blob: an ordered map from key to bytes that the format never interprets (spec/format.md, "Metadata").

#include <algorithm>

#include "wire.hpp"

namespace ccf
{

std::string metadata_key_problem(const std::string &key)
{
    if (key.size() < kMetadataKeyMin || key.size() > kMaxMetadataKey)
        return "metadata key of " + std::to_string(key.size()) + " bytes is outside 1 to 64";
    for (unsigned char c : key)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return "metadata key '" + key + "' has a byte outside [a-z0-9._-]";
    return {};
}

std::vector<MetadataEntry> parse_metadata(const uint8_t *blob, size_t size)
{
    if (size < 4)
        refuse(Kind::Format, "metadata blob of " + std::to_string(size) + " bytes has no entry count");
    const uint32_t count = load<uint32_t>(blob);
    if (count > kMaxMetadataEntries)
        refuse(Kind::Format, "metadata holds " + std::to_string(count) + " entries, at most 255");
    std::vector<MetadataEntry> out;
    out.reserve(count);
    size_t pos = 4;
    for (uint32_t i = 0; i < count; i++)
    {
        if (size - pos < 1)
            refuse(Kind::Format, "metadata entry " + std::to_string(i) + " is cut off before its key length");
        const size_t key_len = blob[pos++];
        if (size - pos < key_len + 4)
            refuse(Kind::Format, "metadata entry " + std::to_string(i) + " is cut off inside its key");
        MetadataEntry e;
        e.key.assign(reinterpret_cast<const char *>(blob + pos), key_len);
        pos += key_len;
        if (std::string why = metadata_key_problem(e.key); !why.empty())
            refuse(Kind::Format, why);
        if (!out.empty() && !(out.back().key < e.key))
            refuse(Kind::Format, "metadata key '" + e.key + "' does not ascend after '" + out.back().key + "'");
        const uint32_t value_len = load<uint32_t>(blob + pos);
        pos += 4;
        if (value_len > kMaxMetadataValue)
            refuse(Kind::Format, "metadata value of '" + e.key + "' is " + std::to_string(value_len) +
                                     " bytes, at most 2^24");
        if (size - pos < value_len)
            refuse(Kind::Format, "metadata value of '" + e.key + "' overruns the blob");
        e.value.assign(blob + pos, blob + pos + value_len);
        pos += value_len;
        out.push_back(std::move(e));
    }
    if (pos != size)
        refuse(Kind::Format, "metadata blob has " + std::to_string(size - pos) + " bytes after its last entry");
    return out;
}

const std::vector<uint8_t> *FileView::find_metadata(std::string_view key) const
{
    const auto it = std::lower_bound(metadata.begin(), metadata.end(), key,
                                     [](const MetadataEntry &e, std::string_view k) { return e.key < k; });
    return it != metadata.end() && it->key == key ? &it->value : nullptr;
}

std::vector<uint8_t> serialize_metadata(const std::vector<MetadataEntry> &entries)
{
    if (entries.size() > kMaxMetadataEntries)
        refuse(Kind::Argument, "metadata holds " + std::to_string(entries.size()) + " entries, at most 255");
    std::vector<uint8_t> out(4);
    store<uint32_t>(out.data(), static_cast<uint32_t>(entries.size()));
    for (size_t i = 0; i < entries.size(); i++)
    {
        const MetadataEntry &e = entries[i];
        if (std::string why = metadata_key_problem(e.key); !why.empty())
            refuse(Kind::Argument, why);
        if (i > 0 && !(entries[i - 1].key < e.key))
            refuse(Kind::Argument, "metadata key '" + e.key + "' does not ascend after '" + entries[i - 1].key + "'");
        if (e.value.size() > kMaxMetadataValue)
            refuse(Kind::Argument, "metadata value of '" + e.key + "' is " + std::to_string(e.value.size()) +
                                       " bytes, at most 2^24");
        out.push_back(static_cast<uint8_t>(e.key.size()));
        out.insert(out.end(), e.key.begin(), e.key.end());
        uint8_t len[4];
        store<uint32_t>(len, static_cast<uint32_t>(e.value.size()));
        out.insert(out.end(), len, len + 4);
        out.insert(out.end(), e.value.begin(), e.value.end());
    }
    return out;
}

} // namespace ccf
