#include "codec/isa.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>

#if CCF_HAVE_V3 || CCF_HAVE_V4
#include <cpuid.h>
#endif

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

#if CCF_HAVE_V3 || CCF_HAVE_V4

// The CPU's own account of itself (cpuid and xgetbv), read directly: a compiler's `__builtin_cpu_supports` knows only the
// feature names its version has been taught, and clang 18 does not know "movbe".
struct Cpu
{
    uint32_t leaf1_ecx = 0, leaf7_ebx = 0, leaf7_ecx = 0, extended_ecx = 0;
    uint64_t xcr0 = 0;

    Cpu()
    {
        unsigned a, b, c, d;
        if (__get_cpuid_max(0, nullptr) >= 7 && __get_cpuid(1, &a, &b, &c, &d))
        {
            leaf1_ecx = c;
            __cpuid_count(7, 0, a, b, c, d);
            leaf7_ebx = b;
            leaf7_ecx = c;
        }
        if (__get_cpuid(0x80000001, &a, &b, &c, &d))
            extended_ecx = c;
        if (leaf1_ecx & (1u << 27)) // OSXSAVE: the operating system says which register states it keeps
        {
            unsigned low, high;
            __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
            xcr0 = (uint64_t(high) << 32) | low;
        }
    }

    // x86-64-v3: AVX, AVX2, BMI1, BMI2, F16C, FMA, LZCNT, MOVBE, and the operating system keeps the YMM state.
    bool v3() const
    {
        const bool avx = leaf1_ecx & (1u << 28), fma = leaf1_ecx & (1u << 12), movbe = leaf1_ecx & (1u << 22),
                   f16c = leaf1_ecx & (1u << 29), lzcnt = extended_ecx & (1u << 5);
        const bool bmi1 = leaf7_ebx & (1u << 3), avx2 = leaf7_ebx & (1u << 5), bmi2 = leaf7_ebx & (1u << 8);
        return avx && fma && movbe && f16c && lzcnt && bmi1 && avx2 && bmi2 && (xcr0 & 0x6) == 0x6;
    }

    // x86-64-v4 (AVX512 F, BW, CD, DQ, VL) and AVX512_VBMI2, and the operating system keeps the ZMM state.
    bool v4() const
    {
        const bool f = leaf7_ebx & (1u << 16), dq = leaf7_ebx & (1u << 17), cd = leaf7_ebx & (1u << 28),
                   bw = leaf7_ebx & (1u << 30), vl = leaf7_ebx & (1u << 31), vbmi2 = leaf7_ecx & (1u << 6);
        return v3() && f && dq && cd && bw && vl && vbmi2 && (xcr0 & 0xe0) == 0xe0;
    }
};

const Cpu &cpu()
{
    static const Cpu detected;
    return detected;
}

#endif

} // namespace

bool use_v3()
{
#if CCF_HAVE_V3
    static const bool chosen = cap() >= 1 && cpu().v3();
    return chosen;
#else
    return false;
#endif
}

bool use_v4()
{
#if CCF_HAVE_V4
    // AVX512_VBMI2 is in the list to leave out the CPUs that slow down under AVX-512 (Skylake-SP, Cascade Lake).
    static const bool chosen = cap() >= 2 && cpu().v4();
    return chosen;
#else
    return false;
#endif
}

} // namespace ccf
