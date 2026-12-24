//===- BitmapExports.cpp - C-linkage exports for eco/system's Bitmap ------===//
//
// eco/system's `Bitmap.index` and `Bitmap.popCount32` are each defined in Elm as a kernel function, one
// written outside Elm. This file holds the C++ definitions of those two kernel functions, for native
// code that refers to them by symbol.
//
// A bitmap here is the low 32 bits of an Int. It can describe a compressed array: one that has 32 possible
// positions but stores only the elements that are present, in order, with one set bit for each. Counting
// the set bits below a position's bit then gives the place of that position's element in the array.
//
// In native output, a direct call whose arguments are known to be Ints becomes the operation
// `eco.int.bitmap_index` or `eco.int.popcount32`, which is lowered to a population count instruction or its
// equivalent. The functions here must give the same results as those operations. They must also agree with
// the JavaScript kernel, `src/Eco/Kernel/Bitmap.js`.
//
//===----------------------------------------------------------------------===//

#include <bit>
#include <cstdint>

/// Returns the number of set bits in `bitmap` below bit `i`. When `bitmap` describes a compressed array and
/// bit `i` is set, this is the place in the array of the element whose bit is `i`.
///
/// Only the low 32 bits of `bitmap` are read, and `i` is taken modulo 32, so a negative or larger `i` is
/// accepted. Bit `i` itself is not counted and need not be set.
extern "C" int64_t Eco_Kernel_Bitmap_index(int64_t bitmap, int64_t i) {
    uint32_t mask = (1u << (static_cast<uint32_t>(i) & 31u)) - 1u;
    return std::popcount(static_cast<uint32_t>(bitmap) & mask);
}

/// Returns the number of set bits among the low 32 bits of `x`. The higher bits are ignored, so -1 gives 32.
extern "C" int64_t Eco_Kernel_Bitmap_popCount32(int64_t x) {
    return std::popcount(static_cast<uint32_t>(x));
}
