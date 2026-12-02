// The decoders on hostile frame bodies. A file's frames are zstd frames with a checksum, so a mutated file dies in zstd long
// before a coder sees a byte. This target takes the *decompressed* body of one frame as the input, compresses it into a
// valid frame, puts it into a conformance file in place of a column's chunk (the frame is appended, the index entry and
// the checksum of the metadata repaired), and has the library open, verify and read the result: every coder, every
// declaration of the corpus, any bytes.
//
// Input: u8 file, u8 column, u8 chunk (each taken modulo what exists), then the frame body. `tools/fuzz_seeds.py` writes
// the bodies of the corpus frames as seeds. The corpus directory is $CCF_CORPUS (default spec/conformance).
#include <zstd.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "common.hpp"

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

static const std::vector<Bytes> &corpus()
{
    static const std::vector<Bytes> files = []
    {
        const char *env = std::getenv("CCF_CORPUS");
        std::vector<fs::path> paths;
        for (const auto &entry : fs::directory_iterator(env ? env : "spec/conformance"))
            if (entry.path().extension() == ".ccf")
                paths.push_back(entry.path());
        std::sort(paths.begin(), paths.end());
        std::vector<Bytes> out;
        for (const fs::path &path : paths)
        {
            std::ifstream in(path, std::ios::binary);
            Bytes bytes(std::istreambuf_iterator<char>(in), {});
            uint32_t chunks, columns;
            std::memcpy(&chunks, bytes.data() + 20, 4);
            std::memcpy(&columns, bytes.data() + 24, 4);
            if (chunks && columns) // a file without rows has no frame to replace
                out.push_back(std::move(bytes));
        }
        if (out.empty())
            __builtin_trap();
        return out;
    }();
    return files;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 3)
        return 0;
    Bytes file = corpus()[data[0] % corpus().size()];
    uint32_t section, chunks, columns;
    std::memcpy(&section, file.data() + 28, 4);
    std::memcpy(&chunks, file.data() + 20, 4);
    std::memcpy(&columns, file.data() + 24, 4);
    const size_t frames = 48 + section + size_t{chunks} * 16;
    const size_t entry = frames + (size_t{data[1] % columns} * chunks + data[2] % chunks) * 12;

    Bytes frame(ZSTD_compressBound(size - 3));
    ZSTD_CCtx *context = ZSTD_createCCtx();
    ZSTD_CCtx_setParameter(context, ZSTD_c_checksumFlag, 1);
    ZSTD_CCtx_setParameter(context, ZSTD_c_contentSizeFlag, 1);
    ZSTD_CCtx_setPledgedSrcSize(context, size - 3);
    const size_t packed = ZSTD_compress2(context, frame.data(), frame.size(), data + 3, size - 3);
    ZSTD_freeCCtx(context);
    if (ZSTD_isError(packed))
        return 0;
    frame.resize(packed);

    uint64_t payload;
    std::memcpy(&payload, file.data() + 32, 8);
    const uint64_t offset = payload;
    const uint32_t length = static_cast<uint32_t>(packed);
    std::memcpy(file.data() + entry, &offset, 8);
    std::memcpy(file.data() + entry + 8, &length, 4);
    file.insert(file.end(), frame.begin(), frame.end());
    payload += packed;
    std::memcpy(file.data() + 32, &payload, 8);
    std::memset(file.data() + 40, 0, 4);
    const size_t prefix = frames + size_t{columns} * chunks * 12;
    const uint32_t crc = crc32(file.data(), prefix);
    std::memcpy(file.data() + 40, &crc, 4);

    ccf_file *handle = nullptr;
    if (expect_no_internal(ccf_open(file.data(), static_cast<int64_t>(file.size()), &handle)) < 0)
        return 0;
    expect_no_internal(ccf_verify(handle, 2));
    ccf_close(handle);
    return 0;
}
