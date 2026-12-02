// Any text as a schema: it is refused, or it normalises to a text that normalises to itself.
#include <string>
#include <vector>

#include "common.hpp"

static std::string normalize(const char *json, int64_t length, int32_t &status)
{
    const int64_t need = ccf_schema_normalize(json, length, nullptr, 0);
    status = expect_no_internal(need);
    if (need < 0)
        return {};
    std::vector<char> out(static_cast<size_t>(need) + 1);
    status = expect_no_internal(ccf_schema_normalize(json, length, out.data(), static_cast<int64_t>(out.size())));
    return std::string(out.data(), static_cast<size_t>(need));
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    int32_t status = 0;
    const std::string once = normalize(reinterpret_cast<const char *>(data), static_cast<int64_t>(size), status);
    if (status < 0)
        return 0;
    const std::string twice = normalize(once.data(), static_cast<int64_t>(once.size()), status);
    if (status < 0 || twice != once)
        __builtin_trap();
    return 0;
}
