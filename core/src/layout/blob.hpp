// The zstd frames of the section: the declaration and the model.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ccf
{

// Decompresses `blob`, which must be exactly one standard zstd frame without dictionary, with a window of at most 2^23
// bytes and a declared content size in `[1, limit]`, and no byte after the frame. The frame's content checksum is
// verified when it has one. The output buffer is the declared size and never larger. `what` names the blob in the
// message of a refusal (Kind::Format).
std::vector<uint8_t> inflate_blob(const uint8_t *blob, size_t size, uint32_t limit, const char *what);

// One frame that `inflate_blob` accepts: declared content size, content checksum, no dictionary.
std::vector<uint8_t> deflate_blob(const uint8_t *content, size_t size);

} // namespace ccf
