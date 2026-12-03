#include "codec/isa.hpp"

#include <cstdlib>
#include <cstring>

namespace ccf
{

bool use_v3()
{
#if CCF_HAVE_V3
    static const bool chosen = [] {
        const char *forced = std::getenv("CCF_ISA");
        if (forced != nullptr && std::strcmp(forced, "baseline") == 0)
            return false;
        __builtin_cpu_init();
        // The features of x86-64-v3, all of them: the second copy is compiled for that level.
        return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("bmi") && __builtin_cpu_supports("bmi2") &&
               __builtin_cpu_supports("fma") && __builtin_cpu_supports("movbe") && __builtin_cpu_supports("f16c");
    }();
    return chosen;
#else
    return false;
#endif
}

} // namespace ccf
