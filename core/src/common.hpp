// What every part of the core shares: the refusal type, the compiler macros, and the arithmetic the format defines.
//
// A refusal is a thrown `ccf::Error` with the class of spec/format.md ("Errors") and a message that names the cause.
// Row loops never throw; a chunk or a call does. `api.cpp` catches everything at the C boundary.

#pragma once

#include <bit>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>

static_assert(std::endian::native == std::endian::little, "the format is little-endian and the core reads it in place");

#if defined(__GNUC__) || defined(__clang__)
#define CCF_INLINE inline __attribute__((always_inline))
#define CCF_NOINLINE __attribute__((noinline))
#define CCF_LIKELY(x) __builtin_expect(!!(x), 1)
#define CCF_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define CCF_UNROLL(n) _Pragma(#n)
#define CCF_INLINE_LAMBDA __attribute__((always_inline))
#else
#define CCF_INLINE inline
#define CCF_NOINLINE
#define CCF_LIKELY(x) (x)
#define CCF_UNLIKELY(x) (x)
#define CCF_UNROLL(n)
#define CCF_INLINE_LAMBDA
#endif

namespace ccf
{

enum class Kind : int32_t
{
    Format = 1, // the bytes are not a readable file
    Schema = 2, // a well-formed declaration that breaks a combination rule
    Data = 3,   // a writer cannot store the values it was given
    Argument = 4, // the caller's call is wrong (not a property of any file)
};

struct Error : std::runtime_error
{
    Kind kind;
    Error(Kind k, const std::string &message) : std::runtime_error(message), kind(k) {}
};

[[noreturn]] inline void refuse(Kind kind, const std::string &message)
{
    throw Error(kind, message);
}

// Stored integers wrap: the difference of two float bit patterns need not fit an int64, and signed overflow is undefined.
CCF_INLINE int64_t wrap_add(int64_t a, int64_t b)
{
    return static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b));
}
CCF_INLINE int64_t wrap_sub(int64_t a, int64_t b)
{
    return static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b));
}
CCF_INLINE int64_t wrap_mul(int64_t a, int64_t b)
{
    return static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
}
CCF_INLINE uint64_t zigzag(int64_t v)
{
    return (static_cast<uint64_t>(v) << 1) ^ static_cast<uint64_t>(v >> 63);
}
CCF_INLINE int64_t unzigzag(uint64_t v)
{
    return static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1);
}
CCF_INLINE int32_t bit_length(uint64_t v)
{
    return v ? 64 - std::countl_zero(v) : 0;
}

} // namespace ccf
