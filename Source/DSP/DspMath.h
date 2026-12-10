#pragma once

// The Rack Extension toolchain compiles with -fno-builtin, which turns the
// libc++ spellings of these into out-of-line calls (its sqrt is a bit-serial
// software routine there). The builtins are the same IEEE operations in line.

#include "ProtocodusDSP/Filters/OnePole.h"
#include "ProtocodusDSP/Math/Builtins.h"

#include <cstdint>

namespace respira {

using protocodus::dsp::math::Abs;
using protocodus::dsp::math::Clamp;
using protocodus::dsp::math::Max;
using protocodus::dsp::math::Min;
using protocodus::dsp::math::Sqrt;
using protocodus::dsp::filters::CascadeVariance;

// The index of a word's lowest set bit (the word is not zero).
#if defined(__GNUC__) || defined(__clang__)
inline int LowestBit(std::uint64_t bits) { return __builtin_ctzll(bits); }
#else
inline int LowestBit(std::uint64_t bits) {
    int i = 0;
    while (!(bits & 1)) { bits >>= 1; ++i; }
    return i;
}
#endif

} // namespace respira
