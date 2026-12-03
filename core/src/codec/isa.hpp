// Copies of the hot decode loops for newer instruction sets, and the one choice between them.
//
// The library is compiled for the baseline of its platform (x86-64-v2 on x86-64) so that one binary runs everywhere. The
// two loops that carry nearly all decode time are compiled again for newer CPUs, and `use_v3()` / `use_v4()` say which
// copy to run. A copy is the same source as the baseline and gives the same bits; only the instructions differ.
//
//   v3  the modelled-column loop (`tans_decode.cpp`) and the byte-plane pass (`planes_decode.cpp`), for x86-64-v3
//       (AVX2, BMI, BMI2, FMA, MOVBE: CPUs from 2013).
//   v4  the byte-plane pass only, for x86-64-v4 (AVX-512). It runs where the CPU also has AVX512_VBMI2, which Ice Lake,
//       Sapphire Rapids and Zen 4 have and the Skylake-SP and Cascade Lake servers, whose clocks drop under AVX-512 load,
//       do not.
//
// `CCF_ISA=baseline|v3|v4` in the environment caps the choice, which is how a test runs every copy on one machine.

#pragma once

#include "common.hpp"

// A copy exists where the compiler can name a target for a stretch of source and the baseline does not already include
// it (a build with -march=native has nothing to dispatch to).
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__)) && !defined(CCF_NO_ISA_DISPATCH)
#define CCF_PRAGMA_(text) _Pragma(#text)
#define CCF_PRAGMA(text) CCF_PRAGMA_(text)
#if defined(__clang__)
#define CCF_TARGET_BEGIN(spec) CCF_PRAGMA(clang attribute push(__attribute__((target(spec))), apply_to = function))
#define CCF_TARGET_END CCF_PRAGMA(clang attribute pop)
#else
#define CCF_TARGET_BEGIN(spec)                                                                                         \
    CCF_PRAGMA(GCC push_options) CCF_PRAGMA(GCC target(spec)) CCF_PRAGMA(GCC optimize("unroll-loops"))
#define CCF_TARGET_END CCF_PRAGMA(GCC pop_options)
#endif
#if !defined(__AVX2__)
#define CCF_HAVE_V3 1
#define CCF_V3_BEGIN CCF_TARGET_BEGIN("arch=x86-64-v3")
#define CCF_V3_END CCF_TARGET_END
#endif
#if !defined(__AVX512F__)
#define CCF_HAVE_V4 1
#define CCF_V4_BEGIN CCF_TARGET_BEGIN("arch=x86-64-v4")
#define CCF_V4_END CCF_TARGET_END
#endif
#endif
#ifndef CCF_HAVE_V3
#define CCF_HAVE_V3 0
#endif
#ifndef CCF_HAVE_V4
#define CCF_HAVE_V4 0
#endif

namespace ccf
{

// True when the v3 copy exists, the CPU and the operating system support its instructions, and the environment does not
// cap the choice below v3. Decided once.
bool use_v3();

// The same for the v4 copy of the byte-plane pass.
bool use_v4();

} // namespace ccf
