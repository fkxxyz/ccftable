#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

#include <memory>
#include <string>

#include "blob.hpp"
#include "common.hpp"

namespace ccf
{
namespace
{

constexpr unsigned long long kMaxWindow = 1ull << 23;

// Level 19 is the highest whose window is at most 2^23 bytes; the section's frames are written once per file and are small.
constexpr int kLevel = 19;

struct DCtxDeleter
{
    void operator()(ZSTD_DCtx *p) const { ZSTD_freeDCtx(p); }
};
struct CCtxDeleter
{
    void operator()(ZSTD_CCtx *p) const { ZSTD_freeCCtx(p); }
};

} // namespace

std::vector<uint8_t> inflate_blob(const uint8_t *blob, size_t size, uint32_t limit, const char *what)
{
    const std::string name(what);
    ZSTD_FrameHeader zfh;
    size_t r = ZSTD_getFrameHeader(&zfh, blob, size);
    if (ZSTD_isError(r))
        refuse(Kind::Format, name + " is not a zstd frame: " + ZSTD_getErrorName(r));
    if (r > 0)
        refuse(Kind::Format, name + " frame is truncated inside its header");
    if (zfh.frameType != ZSTD_frame)
        refuse(Kind::Format, name + " is a skippable frame, not a standard one");
    if (zfh.dictID != 0)
        refuse(Kind::Format, name + " frame names dictionary " + std::to_string(zfh.dictID));
    if (zfh.frameContentSize == ZSTD_CONTENTSIZE_UNKNOWN)
        refuse(Kind::Format, name + " frame does not declare its content size");
    if (zfh.frameContentSize == 0 || zfh.frameContentSize > limit)
        refuse(Kind::Format, name + " frame declares content size " + std::to_string(zfh.frameContentSize) +
                                 ", outside 1 to " + std::to_string(limit));
    if (zfh.windowSize > kMaxWindow)
        refuse(Kind::Format, name + " frame window " + std::to_string(zfh.windowSize) + " exceeds 2^23");
    r = ZSTD_findFrameCompressedSize(blob, size);
    if (ZSTD_isError(r))
        refuse(Kind::Format, name + " frame is damaged: " + ZSTD_getErrorName(r));
    if (r != size)
        refuse(Kind::Format, name + " frame ends at byte " + std::to_string(r) + " of " + std::to_string(size));

    std::vector<uint8_t> out(static_cast<size_t>(zfh.frameContentSize));
    std::unique_ptr<ZSTD_DCtx, DCtxDeleter> dctx(ZSTD_createDCtx());
    if (!dctx)
        refuse(Kind::Format, "out of memory for the " + name + " frame");
    r = ZSTD_decompressDCtx(dctx.get(), out.data(), out.size(), blob, size);
    if (ZSTD_isError(r))
        refuse(Kind::Format, name + " frame does not decompress to its declared " + std::to_string(out.size()) +
                                 " bytes: " + ZSTD_getErrorName(r));
    if (r != out.size())
        refuse(Kind::Format, name + " frame declares " + std::to_string(out.size()) + " bytes and yields " +
                                 std::to_string(r));
    return out;
}

std::vector<uint8_t> deflate_blob(const uint8_t *content, size_t size)
{
    std::unique_ptr<ZSTD_CCtx, CCtxDeleter> cctx(ZSTD_createCCtx());
    if (!cctx)
        refuse(Kind::Argument, "out of memory for a zstd frame");
    ZSTD_CCtx_setParameter(cctx.get(), ZSTD_c_compressionLevel, kLevel);
    ZSTD_CCtx_setParameter(cctx.get(), ZSTD_c_checksumFlag, 1);
    ZSTD_CCtx_setParameter(cctx.get(), ZSTD_c_contentSizeFlag, 1);
    ZSTD_CCtx_setParameter(cctx.get(), ZSTD_c_dictIDFlag, 0);
    std::vector<uint8_t> out(ZSTD_compressBound(size));
    size_t r = ZSTD_compress2(cctx.get(), out.data(), out.size(), content, size);
    if (ZSTD_isError(r))
        refuse(Kind::Argument, std::string("zstd compression failed: ") + ZSTD_getErrorName(r));
    out.resize(r);
    return out;
}

} // namespace ccf
