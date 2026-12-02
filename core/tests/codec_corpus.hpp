// The conformance corpus decoded by the codec, and hostile input made of its frames.
//
// The container and the declaration are other layers; the test uses them as they are: `open` addresses each frame,
// `parse_wire` reads the declaration, and the codec decodes what lies between.

#pragma once

#include <filesystem>
#include <fstream>
#include <regex>

#include "codec_negative.hpp"
#include "container/container.hpp"
#include "schema/schema.hpp"

namespace ccf::test
{

inline Bytes read_file(const std::filesystem::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Expected
{
    std::string name, stored_sha256, value_type, value_sha256;
};

inline std::vector<Expected> sidecar(const std::filesystem::path &path)
{
    const Bytes raw = read_file(path);
    const std::string text(raw.begin(), raw.end());
    const std::regex column(R"re("name":\s*"([^"]+)",\s*"word":\s*"[^"]+",\s*"stored_sha256":\s*"([0-9a-f]+)",\s*"value_type":\s*"(\w+)",\s*"value_sha256":\s*"([0-9a-f]+)")re");
    std::vector<Expected> out;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), column); it != std::sregex_iterator(); ++it)
        out.push_back({(*it)[1], (*it)[2], (*it)[3], (*it)[4]});
    return out;
}

struct CorpusFile
{
    Bytes bytes;
    FileView view;
    Codec codec;
    std::vector<Expected> expected;
};

inline std::unique_ptr<CorpusFile> open_corpus(const std::filesystem::path &path)
{
    auto file = std::make_unique<CorpusFile>();
    file->bytes = read_file(path);
    file->view = open(file->bytes.data(), file->bytes.size());
    file->codec = prepare(schema::parse_wire(file->view.declaration.data(), file->view.declaration.size(),
                                             file->view.header.column_count, file->view.header.chunk_rows));
    parse_model(file->codec, file->view.model.data(), file->view.model.size());
    file->expected = sidecar(std::filesystem::path(path).replace_extension(".json"));
    return file;
}

// The frames of chunk `chunk`, one a column, as a job's references.
inline std::vector<FrameRef> frames_of(const CorpusFile &f, uint32_t chunk)
{
    std::vector<FrameRef> refs;
    for (uint32_t c = 0; c < f.view.header.column_count; c++)
    {
        const auto bytes = f.view.frame_bytes(chunk, c);
        refs.push_back(FrameRef{bytes.data(), bytes.size()});
    }
    return refs;
}

inline void case_corpus(const std::string &directory)
{
    int files = 0;
    for (const auto &entry : std::filesystem::directory_iterator(directory))
    {
        if (entry.path().extension() != ".ccf")
            continue;
        const std::string name = entry.path().stem().string();
        files++;
        try
        {
            const auto file = open_corpus(entry.path());
            const Header &h = file->view.header;
            const size_t columns = h.column_count;
            check(file->expected.size() == columns, name + ": the sidecar lists " + std::to_string(file->expected.size()) + " columns");
            std::vector<std::vector<int64_t>> stored(columns, std::vector<int64_t>(size_t(h.rows)));
            std::vector<std::vector<double>> values(columns, std::vector<double>(size_t(h.rows)));
            Scratch scratch;
            for (uint32_t chunk = 0; chunk < h.chunk_count; chunk++)
            {
                const int32_t rows = int32_t(file->view.chunk_length(chunk));
                const int64_t first = int64_t(chunk) * h.chunk_rows;
                std::vector<FrameRef> refs = frames_of(*file, chunk);
                // Stored integers of every column, then the float64 values of those that have them.
                for (int pass = 0; pass < 2; pass++)
                {
                    std::vector<Slot> slots;
                    std::vector<Sink> sinks;
                    slots.reserve(columns);
                    for (size_t c = 0; c < columns; c++)
                    {
                        const Column &column = file->codec.table.columns[c];
                        const bool f64 = pass == 1 && (plain_int(column) || column.bit_pattern);
                        if (pass == 1 && !f64)
                            continue;
                        slots.push_back(Slot{int32_t(c), f64 ? SLOT_F64 : SLOT_I64, 0, 1});
                        uint8_t *base = f64 ? reinterpret_cast<uint8_t *>(values[c].data() + first)
                                            : reinterpret_cast<uint8_t *>(stored[c].data() + first);
                        sinks.push_back(Sink{base, 8, &slots.back(), 1});
                    }
                    ChunkJob job;
                    job.rows = rows;
                    job.take = rows;
                    job.frames = refs.data();
                    job.sinks = sinks.data();
                    job.sink_count = int32_t(sinks.size());
                    decode_chunk(file->codec, job, scratch);
                }
            }
            for (size_t c = 0; c < columns && c < file->expected.size(); c++)
            {
                const Expected &e = file->expected[c];
                const Column &column = file->codec.table.columns[c];
                check(column.name == e.name, name + ": column " + std::to_string(c) + " is '" + column.name + "', the sidecar says '" + e.name + "'");
                check(sha256(reinterpret_cast<const uint8_t *>(stored[c].data()), stored[c].size() * 8) == e.stored_sha256,
                      name + ": stored integers of column '" + e.name + "' differ from the digest");
                if (e.value_type == "f8")
                    check(sha256(reinterpret_cast<const uint8_t *>(values[c].data()), values[c].size() * 8) == e.value_sha256,
                          name + ": values of column '" + e.name + "' differ from the digest");
            }
        }
        catch (const std::exception &e)
        {
            fail(name + ": " + e.what());
        }
    }
    check(files > 0, "no corpus file found in " + directory);
}

// Every frame of the corpus, truncated at every length, with bytes flipped in it and in its decompressed body, then
// decoded: each outcome is a refusal or a decode, never a crash (the sanitizers watch).
inline void case_hostile(const std::string &directory)
{
    Rng rng{2024};
    int64_t decodes = 0, refusals = 0;
    for (const auto &entry : std::filesystem::directory_iterator(directory))
    {
        if (entry.path().extension() != ".ccf")
            continue;
        const auto file = open_corpus(entry.path());
        const Header &h = file->view.header;
        if (h.chunk_count == 0)
            continue;
        const size_t columns = h.column_count;
        const int32_t rows = int32_t(file->view.chunk_length(0));
        std::vector<Bytes> original(columns);
        for (uint32_t c = 0; c < columns; c++)
        {
            const auto bytes = file->view.frame_bytes(0, c);
            original[c] = Bytes(bytes.begin(), bytes.end());
        }
        auto attempt = [&](size_t column, const Bytes &frame) {
            std::vector<Bytes> frames = original;
            frames[column] = frame;
            try
            {
                decode_all(file->codec, frames, rows);
                decodes++;
            }
            catch (const Error &)
            {
                refusals++;
            }
        };
        for (size_t c = 0; c < columns; c++)
        {
            const Bytes &frame = original[c];
            // Truncation at every length (every 7th for a long frame).
            for (size_t n = 0; n < frame.size(); n += frame.size() > 600 ? 7 : 1)
                attempt(c, Bytes(frame.begin(), frame.begin() + n));
            for (int i = 0; i < 60; i++)
            {
                Bytes damaged = frame;
                damaged[rng.below(damaged.size())] ^= uint8_t(1 + rng.below(255));
                attempt(c, damaged);
            }
            // The body damaged and framed again, so the decoder sees it: head fields and lane bytes alike.
            const Bytes body = body_of(frame);
            for (int i = 0; i < 400; i++)
            {
                Bytes damaged = body;
                const int flips = 1 + int(rng.below(4));
                for (int k = 0; k < flips; k++)
                {
                    const size_t at = rng.below(i % 4 == 0 ? std::min<size_t>(damaged.size(), 48) : damaged.size());
                    damaged[at] = rng.below(3) == 0 ? uint8_t(rng.below(256)) : uint8_t(damaged[at] ^ (1u << rng.below(8)));
                }
                if (i % 5 == 0 && damaged.size() > 1)
                    damaged.resize(1 + rng.below(damaged.size()));
                attempt(c, frame_of(damaged));
            }
        }
    }
    std::printf("hostile frames: %lld refused, %lld decoded\n", static_cast<long long>(refusals), static_cast<long long>(decodes));
}

} // namespace ccf::test
