// Two builds of the hot decode loops, one choice between them.
//
// The library is compiled for the baseline of its platform (x86-64-v2 on x86-64) so that one binary runs everywhere. The
// two loops that carry nearly all decode time (`tans_decode.cpp`, `planes_decode.cpp`) are compiled a second time with
// the instructions of a 2013-or-later x86-64 CPU (x86-64-v3: AVX2, BMI, BMI2, FMA, LZCNT, MOVBE), and `use_v3()` says which copy to run. Both
// copies are the same source and give the same bits; only the instructions differ.
//
// `CCF_ISA=baseline` in the environment forces the baseline copy, which is how a test runs both on one machine.

#pragma once

#include "common.hpp"

// The second copy exists where the compiler can name a target for a stretch of source, and the baseline does not
// already include it (a build with -march=native or -march=x86-64-v3 has nothing to dispatch to).
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__)) && !defined(__AVX2__) && !defined(CCF_NO_ISA_DISPATCH)
#define CCF_HAVE_V3 1
#if defined(__clang__)
#define CCF_V3_BEGIN _Pragma("clang attribute push(__attribute__((target(\"arch=x86-64-v3\"))), apply_to=function)")
#define CCF_V3_END _Pragma("clang attribute pop")
#else
#define CCF_V3_BEGIN _Pragma("GCC push_options") _Pragma("GCC target(\"arch=x86-64-v3\")") _Pragma("GCC optimize(\"unroll-loops\")")
#define CCF_V3_END _Pragma("GCC pop_options")
#endif
#else
#define CCF_HAVE_V3 0
#endif

namespace ccf
{

// True when the second copy exists, the CPU and the operating system support its instructions, and the environment does
// not force the baseline. Decided once.
bool use_v3();

} // namespace ccf
