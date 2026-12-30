//===- ZlibFeed.hpp - Feeding zlib input of any size in slices ------------===//
//
// An input buffer can be larger than zlib can be told about, and this header lets a caller feed all of one to zlib,
// piece by piece.
//
// A zlib stream (`z_stream`) is given input as a pointer, `next_in`, and a byte count, `avail_in`. The count is a
// `uInt`, which is 32 bits wide, while a buffer's size is a `size_t`. Casting a size of 4 GiB or more to `uInt`
// keeps only the size modulo 2^32, so zlib would silently miss the rest of the input.
//
// The input is therefore handed over in slices: consecutive pieces, each small enough for `avail_in`. `zlibRefill`
// hands over the next slice once zlib has consumed the one before, and is called in the loop that calls `deflate`
// or `inflate`. A caller that keeps track of its position in the input itself can instead limit each piece to
// `zlibSlice()` bytes.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_STREAM_ZLIB_FEED_HPP
#define ECO_SYSTEM_STREAM_ZLIB_FEED_HPP

#include "platform/TestHooks.hpp"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cstddef>

namespace Eco::System {

/// The largest number of input bytes in one slice, unless a test has set another. It is well below the 4 GiB at which
/// a 32-bit `uInt` overflows.
inline constexpr size_t kZlibMaxSlice = size_t{1} << 30;

#if ECO_TEST_HOOKS
/// Returns the slice size that a test has set, in bytes, for the test to read or change. 0, the initial value, means
/// that `kZlibMaxSlice` is used.
///
/// A tiny size makes ordinary inputs take the paths for many slices. A size must fit in a `uInt`; nothing checks
/// this. The setting is shared by the whole process and lasts until it is changed, so a test must set it back to 0.
/// The reference stays valid until the process ends.
inline std::atomic<size_t>& zlibSliceForTest() {
    static std::atomic<size_t> v{0};
    return v;
}
/// Returns the largest number of input bytes to give zlib at once: `kZlibMaxSlice`, unless a test has set another
/// size.
inline size_t zlibSlice() {
    const size_t v = zlibSliceForTest().load(std::memory_order_relaxed);
    return v != 0 ? v : kZlibMaxSlice;
}
#else
/// Returns the largest number of input bytes to give zlib at once.
inline constexpr size_t zlibSlice() { return kZlibMaxSlice; }
#endif

/// Gives `s` its next slice of input, if it has consumed the one before.
///
/// `p` and `left` are the part of the input not yet handed over. `p` may be null if `left` is 0. When `s.avail_in` is
/// 0 and `left` is not, this points `s.next_in` at the first `zlibSlice()` bytes at `p`, or at all `left` bytes if
/// there are fewer, and sets `s.avail_in` to their number. It then moves `p` past them and takes their number from
/// `left`. Otherwise it changes nothing. `s.avail_in` must therefore be 0 before the first call for a new input.
///
/// The bytes are not copied, so they must stay valid until zlib has consumed them. `left == 0` means only that
/// nothing remains to be handed over. zlib has consumed the whole input once `s.avail_in` is 0 as well, and it may
/// still have output to write then.
///
/// When compressing, pass `Z_FINISH` to `deflate` only if `left` is 0 after this call. Finishing on an earlier slice
/// would end the compressed stream before the rest of the input.
inline void zlibRefill(z_stream& s, const char*& p, size_t& left) {
    if (s.avail_in != 0 || left == 0) return;
    const size_t n = std::min(left, zlibSlice());
    s.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(p));
    s.avail_in = static_cast<uInt>(n);
    p += n;
    left -= n;
}

} // namespace Eco::System

#endif // ECO_SYSTEM_STREAM_ZLIB_FEED_HPP
