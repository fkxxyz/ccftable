// A schema and a table: input = u16 schema length (little endian), the schema text, then the stored integers of the
// columns one after another (the rows are what remains divided by the columns). A table the schema cannot hold is refused;
// one it can hold is written, read back by the writer, and must open and verify.
#include <cstring>
#include <string>
#include <vector>

#include "common.hpp"

static std::vector<std::string> column_names(const std::string &schema)
{
    // A column is the only object with a "name" key (a word's object has "word").
    std::vector<std::string> names;
    size_t at = 0;
    while (names.size() <= 16 && (at = schema.find("\"name\"", at)) != std::string::npos)
    {
        at += 6;
        const size_t colon = schema.find(':', at);
        const size_t open = colon == std::string::npos ? colon : schema.find('"', colon + 1);
        const size_t close = open == std::string::npos ? open : schema.find('"', open + 1);
        if (close == std::string::npos)
            break;
        names.push_back(schema.substr(open + 1, close - open - 1));
        at = close + 1;
    }
    return names;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 3)
        return 0;
    const size_t schema_length = data[0] | (data[1] << 8);
    if (size < 2 + schema_length + 1)
        return 0;
    const std::string schema(reinterpret_cast<const char *>(data) + 2, schema_length);
    const std::vector<std::string> names = column_names(schema);
    if (names.empty() || names.size() > 16)
        return 0;
    const uint8_t *body = data + 2 + schema_length;
    const size_t left = size - 2 - schema_length;
    static const int32_t CHUNK_ROWS[4] = {0, 16, 64, 1000};
    const int32_t chunk_rows = CHUNK_ROWS[body[0] & 3];
    const size_t rows = (left - 1) / (8 * names.size());
    std::vector<std::vector<int64_t>> columns(names.size(), std::vector<int64_t>(rows));
    for (size_t c = 0; c < names.size(); c++)
        if (rows)
            std::memcpy(columns[c].data(), body + 1 + c * rows * 8, rows * 8);
    std::vector<ccf_input> inputs(names.size());
    for (size_t c = 0; c < names.size(); c++)
        inputs[c] = ccf_input{names[c].c_str(), columns[c].data(), 8, CCF_I64, 0};
    uint8_t *out = nullptr;
    int64_t out_size = 0;
    if (expect_no_internal(ccf_encode(schema.data(), static_cast<int64_t>(schema.size()), inputs.data(),
                                      static_cast<int32_t>(inputs.size()), static_cast<int64_t>(rows), chunk_rows, nullptr,
                                      0, 2, &out, &out_size)) < 0)
        return 0;
    ccf_file *file = nullptr;
    if (ccf_open(out, out_size, &file) < 0 || ccf_verify(file, 2) < 0)
        __builtin_trap(); // what the writer wrote must be a valid file
    ccf_close(file);
    ccf_free(out);
    return 0;
}
