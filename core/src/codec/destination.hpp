// Where a decoded column goes: the caller's memory, described by plain structures the C header mirrors.
//
// A destination is a base pointer, a row stride and slots. A slot names the column it receives, the byte offset inside a
// row, the type the rows are written as and, for `SLOT_I64`, an integer multiplier (a unit conversion). A binding derives
// a destination from a numpy structured dtype; a flat array is a destination with one slot.

#pragma once

#include <cstdint>

namespace ccf
{

enum SlotType : int32_t
{
    SLOT_I8 = 0,
    SLOT_U8 = 1,
    SLOT_I16 = 2,
    SLOT_U16 = 3,
    SLOT_I32 = 4,
    SLOT_U32 = 5,
    // The stored integer, wrapping on multiplication by `multiplier`.
    SLOT_I64 = 6,
    // The column's value as float64: an `int` column's stored integer divided by 10^grid, a `bits` column's pattern.
    // A column whose value is an integer (`instant`, `ordinal`) has no float64 form.
    SLOT_F64 = 7,
};

struct Slot
{
    int32_t column = 0;
    int32_t type = SLOT_I64;
    int64_t offset = 0;
    // Only for `SLOT_I64`; every other type requires 1.
    int64_t multiplier = 1;
};

struct Sink
{
    // The row that receives the first delivered row of the chunk; rows follow `stride` bytes apart.
    uint8_t *base = nullptr;
    int64_t stride = 0;
    const Slot *slots = nullptr;
    int32_t slot_count = 0;
};

} // namespace ccf
