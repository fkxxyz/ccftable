// The zstd framing of a frame (spec/format.md "Payload"): one standard frame that declares its content size and carries
// the content checksum. Reading checks everything the format requires before and after decompressing.

#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

#include "codec/internal.hpp"

namespace ccf
{

struct Decompressor
{
    ZSTD_DCtx *dctx = ZSTD_createDCtx();
    ~Decompressor() { ZSTD_freeDCtx(dctx); }
};

void DecompressorDeleter::operator()(Decompressor *state) const
{
    delete state;
}

std::unique_ptr<Decompressor, DecompressorDeleter> make_decompressor()
{
    return std::unique_ptr<Decompressor, DecompressorDeleter>(new Decompressor());
}

size_t open_frame(Decompressor &state, const FrameRef &frame, size_t max_content, Buffer<uint8_t> &out,
                  const std::string &what)
{
    ZSTD_frameHeader header;
    const size_t needed = ZSTD_getFrameHeader(&header, frame.data, frame.length);
    if (ZSTD_isError(needed))
        refuse(Kind::Format, what + ": not a zstd frame");
    if (needed > 0)
        refuse(Kind::Format, what + ": truncated zstd frame header");
    if (header.frameType != ZSTD_frame)
        refuse(Kind::Format, what + ": a skippable zstd frame");
    if (header.frameContentSize == ZSTD_CONTENTSIZE_UNKNOWN)
        refuse(Kind::Format, what + ": the zstd frame does not declare its content size");
    if (header.dictID != 0)
        refuse(Kind::Format, what + ": the zstd frame uses dictionary " + std::to_string(header.dictID));
    if (!header.checksumFlag)
        refuse(Kind::Format, what + ": the zstd frame carries no content checksum");
    if (header.windowSize > (1ULL << 23))
        refuse(Kind::Format, what + ": the zstd window of " + std::to_string(header.windowSize) + " bytes is over 2^23");
    if (header.frameContentSize > max_content)
        refuse(Kind::Format, what + ": declared content size " + std::to_string(header.frameContentSize) +
                                 " is over the " + std::to_string(max_content) + " this column allows");
    const size_t compressed = ZSTD_findFrameCompressedSize(frame.data, frame.length);
    if (ZSTD_isError(compressed))
        refuse(Kind::Format, what + ": damaged zstd frame");
    if (compressed != frame.length)
        refuse(Kind::Format, what + ": bytes after the zstd frame");
    const size_t content = size_t(header.frameContentSize);
    uint8_t *plain = out.ensure(content + 8);
    const size_t got = ZSTD_decompressDCtx(state.dctx, plain, content, frame.data, frame.length);
    if (ZSTD_isError(got))
        refuse(Kind::Format, what + ": " + ZSTD_getErrorName(got));
    if (got != content)
        refuse(Kind::Format, what + ": decompressed " + std::to_string(got) + " bytes, the frame declares " +
                                 std::to_string(content));
    std::memset(plain + content, 0, 8);
    return content;
}

std::vector<uint8_t> compress_frame(const uint8_t *plain, size_t length)
{
    struct Context
    {
        ZSTD_CCtx *cctx = ZSTD_createCCtx();
        ~Context() { ZSTD_freeCCtx(cctx); }
    };
    static thread_local Context context;
    ZSTD_CCtx_setParameter(context.cctx, ZSTD_c_compressionLevel, FRAME_LEVEL);
    ZSTD_CCtx_setParameter(context.cctx, ZSTD_c_checksumFlag, 1);
    ZSTD_CCtx_setParameter(context.cctx, ZSTD_c_contentSizeFlag, 1);
    std::vector<uint8_t> out(ZSTD_compressBound(length));
    const size_t written = ZSTD_compress2(context.cctx, out.data(), out.size(), plain, length);
    if (ZSTD_isError(written))
        refuse(Kind::Data, std::string("zstd cannot compress a frame: ") + ZSTD_getErrorName(written));
    out.resize(written);
    return out;
}

} // namespace ccf
