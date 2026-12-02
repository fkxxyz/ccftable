// The chunk bounds of the index, and what is read off them: the rows of a chunk and the chunks of a range.

#include <algorithm>

#include "wire.hpp"

namespace ccf
{

std::string bounds_problem(const std::vector<Bounds> &bounds, bool has_index)
{
    for (size_t k = 0; k < bounds.size(); k++)
    {
        const Bounds &b = bounds[k];
        const std::string chunk = "chunk " + std::to_string(k);
        if (!has_index)
        {
            if (b.first != 0 || b.last != 0)
                return chunk + " has bounds " + std::to_string(b.first) + " and " + std::to_string(b.last) +
                       " but the declaration has no index column, so they must be zero";
            continue;
        }
        if (b.first > b.last)
            return chunk + " has first bound " + std::to_string(b.first) + " above its last bound " +
                   std::to_string(b.last);
        if (k > 0 && b.first < bounds[k - 1].last)
            return chunk + " starts at " + std::to_string(b.first) + ", below the last bound " +
                   std::to_string(bounds[k - 1].last) + " of the chunk before";
    }
    return {};
}

uint32_t FileView::chunk_length(uint32_t chunk) const
{
    if (chunk + 1 < header.chunk_count)
        return header.chunk_rows;
    return static_cast<uint32_t>(header.rows - uint64_t(header.chunk_rows) * (header.chunk_count - 1));
}

ChunkRange select_chunks(const FileView &file, int64_t start, int64_t stop)
{
    if (file.index_column < 0)
        refuse(Kind::Argument, "a range read needs an index column and this file has none");
    if (start >= stop)
        return {};
    // Bounds ascend (`first` of a chunk is at least the `last` of the one before), so the chunks that end at or after
    // `start` are a suffix and the chunks that begin before `stop` are a prefix; the chunks wanted are their overlap.
    const auto &b = file.bounds;
    const auto begin = std::partition_point(b.begin(), b.end(), [&](const Bounds &x) { return x.last < start; });
    const auto end = std::partition_point(b.begin(), b.end(), [&](const Bounds &x) { return x.first < stop; });
    if (begin >= end)
        return {};
    return {static_cast<uint32_t>(begin - b.begin()), static_cast<uint32_t>(end - b.begin())};
}

} // namespace ccf
