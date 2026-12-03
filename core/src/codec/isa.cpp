#include "codec/isa.hpp"

#include <cstdlib>
#include <cstring>

namespace ccf
{

namespace
{

// 0 baseline, 1 v3, 2 v4: the most the environment allows.
int cap()
{
    static const int chosen = [] {
        const char *forced = std::getenv("CCF_ISA");
        if (forced != nullptr && std::strcmp(forced, "baseline") == 0)
            return 0;
        if (forced != nullptr && std::strcmp(forced, "v3") == 0)
            return 1;
        return 2;
    }();
    return chosen;
}

} // namespace

bool use_v3()
{
#if CCF_HAVE_V3
    static const bool chosen = [] {
        if (cap() < 1)
            return false;
        __builtin_cpu_init();
        // The features of x86-64-v3, all of them: the copy is compiled for that level.
        return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("bmi") && __builtin_cpu_supports("bmi2") &&
               __builtin_cpu_supports("fma") && __builtin_cpu_supports("movbe") && __builtin_cpu_supports("f16c");
    }();
    return chosen;
#else
    return false;
#endif
}

bool use_v4()
{
#if CCF_HAVE_V4
    static const bool chosen = [] {
        if (cap() < 2)
            return false;
        __builtin_cpu_init();
        // The features of x86-64-v4, and AVX512_VBMI2 to leave out the CPUs that slow down under AVX-512.
        return __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw") &&
               __builtin_cpu_supports("avx512cd") && __builtin_cpu_supports("avx512dq") &&
               __builtin_cpu_supports("avx512vl") && __builtin_cpu_supports("avx512vbmi2");
    }();
    return chosen;
#else
    return false;
#endif
}

} // namespace ccf
