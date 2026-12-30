// This experiment asks whether eco could hash a String from the hashes of its parts, without a loss of speed or
// quality. It is a stand-alone program that uses nothing of eco. It checks, times and tests the quality of several
// ways to hash a run of UTF-16 units.
//
// A hash is composable here when it is computed in two steps. The first gives a raw state, for which
//
//   raw(a ++ b) = combine(raw(a), raw(b), length of b)
//
// so the raw state of two Strings joined together follows from theirs, and no unit is read again. The second step, the
// finisher, turns the raw state and the length into a 32-bit hash that is never 0. The baseline is v3, a hash that is
// not composable. The runtime's String hash (`runtime/src/allocator/ValueHash.cpp`) has the same definition as the
// crc32c methods here, which all give the same values.
//
// The raw states all come from polynomials. The CRC32C and Rabin methods read the units' bits as a polynomial over
// GF(2), the field of two elements where addition is xor, and work modulo a fixed polynomial. Rabin keeps the remainder
// itself. CRC32C keeps the remainder after a multiply by x^32, with a term added that comes from its starting value.
// The poly methods read the units as the coefficients of a polynomial over the integers, and keep its value at a fixed
// point modulo a prime. In both, putting a String in front of `b` multiplies its polynomial by a power that depends
// only on the length of `b`, which is why they compose. Most of the file is fast ways to compute these few functions.
//
// The Rabin methods, and the crc32c-fold methods on all but short Strings, work by folding: a 16-byte chunk is replaced
// by a chunk that lies further on in the stream and has the same remainder, using carry-less multiplies, until one
// chunk stands for all that were folded. A carry-less multiply is a multiply of polynomials over GF(2). crc32c-1 and
// crc32c-3 read the units with the crc32 instruction instead.
//
// The methods, by the names the program prints:
//
//   v3               64 x 64 -> 128 bit multiplies in four lanes. Not composable.
//   v3-masked        v3, reading a short String or the partial last block with a masked load.
//   v3-avx2tail      v3, reading a short String or the partial last block with AVX2 masked loads.
//   crc32c-1         CRC32C, one stream of the crc32 instruction, 8 bytes per step.
//   crc32c-3         CRC32C, three streams joined with carry-less multiplies; one stream for what is left over.
//   crc32c-fold128   CRC32C, folded 64 bytes per step in four 16-byte accumulators; crc32c-3 under 64 units.
//   crc32c-fold256   CRC32C, folded 128 bytes per step in four 32-byte accumulators; crc32c-fold128 under 128 units.
//   crc32c-fold      CRC32C, folded 256 bytes per step in four 64-byte accumulators; crc32c-3 under 64 units.
//   crc32c-foldonly  crc32c-fold, but folding from 32 units.
//   rabin64          A Rabin fingerprint: the remainder modulo a random irreducible polynomial of degree 64, folded in
//                    64-byte accumulators; in one of 16 bytes up to 24 units.
//   rabin64-fold128  rabin64, folded in 16-byte accumulators.
//   poly61-scalar    The sum of u[i] * B^(n-1-i) modulo 2^61 - 1, with scalar multiplies.
//   poly61-avx2      poly61-scalar with AVX2 multiplies.
//   poly61-avx512    poly61-scalar with AVX-512 multiplies.
//   poly52-ifma      The same sum modulo the largest prime below 2^52, with AVX-512 IFMA multiply-adds.
//   read-floor       Not a hash: it xors the String's 64-byte blocks, to show what reading the units alone costs.
//   read-floor-avx2  The same idea with 32-byte loads, and smaller ones for the rest.
//   control:raw-crc  The CRC32C state with no real finisher, a deliberately poor hash for the quality tests.
//
// v3-masked, crc32c-fold, crc32c-foldonly, rabin64, poly61-avx512, poly52-ifma and read-floor need AVX-512F and
// further extensions. They are compiled where the compiler targets AVX-512F, which is all that the code tests for. The
// rest are written for AVX2, the crc32 instruction and PCLMULQDQ (`-march=x86-64-v3 -mpclmul`). crc32c-fold256 also
// needs VPCLMULQDQ, which not every CPU with AVX2 has; Skylake lacks it. crc32c-fold256 is always compiled, and the
// modes `all`, `test`, `quality` and `time` call it without checking the CPU.
//
// Each method with a raw state is checked against a slow reference that takes one bit or one unit at a time, and then
// for composition. The v3 variants are checked against v3. The read floors and the control are not checked.
//
// A function that takes units as `p` and `n` needs `n` readable units at `p`. The raw state functions that take them
// read nothing when `n` is 0, and `p` may then be null.
//
// The first argument selects the mode:
//
//   all (the default)  test, then quality, then time.
//   test               The checks above. If one fails, the program exits with status 1.
//   quality            Collisions, and the spread of the low bits, on three structured sets of keys and a random one.
//   time               Nanoseconds per hash and per `combine`.
//   avalanche          The effect of each input bit on each output bit.
//   windows            The spread of each window of 5, 8 or 12 bits of the hash, and of its top 2 bits.
//   diff [file]        How often two keys that differ in a chosen way collide: in one to three bits, or in a way built
//                      to defeat one of the methods. The file, `lll.txt` by default, holds differences for the poly
//                      methods, which `lll.py` makes from the output of `params`.
//   params             The modulus and B of each poly method.
//   v3vec              The v3 hashes of fixed Strings, which `check-v3.py` compares with a Python version.
//
// The random polynomial and the values of B come from fixed seeds, so they are the same in every run and a `lll.txt`
// stays valid. `main` calls the `init` functions, which compute the constants of the methods, before anything else.
// `run.sh` builds the program for both targets, checks both builds and writes the measurements to `results/`.
#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

// Short names for the unsigned integer types, by their width in bits. A UTF-16 unit is a `u16`.
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef unsigned __int128 u128;
/// Stops the compiler from inlining a function, so that a method is timed as a call.
#define NOINLINE __attribute__((noinline))
/// Declares a function inline and makes the compiler inline it.
#define INLINE inline __attribute__((always_inline))

/// Returns `h`, or 1 if `h` is 0.
static INLINE u32 nonZero(u32 h) { return h ? h : 1u; }
/// Mixes the bits of `h`, by MurmurHash3's 32-bit finalizer. Different arguments give different results.
static INLINE u32 fmix32(u32 h) {
    h ^= h >> 16; h *= 0x85ebca6bu; h ^= h >> 13; h *= 0xc2b2ae35u; h ^= h >> 16;
    return h;
}
/// Mixes the bits of `k`, by the 64-bit finalizer of MurmurHash3. Different arguments give different results.
static INLINE u64 fmix64(u64 k) {
    k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 33; k *= 0xc4ceb9fe1a85ec53ull; k ^= k >> 33;
    return k;
}
/// Returns the hash of a String of `n` units whose 64-bit raw state is `raw`. This is the finisher of the Rabin and
/// poly methods. Their raw states ignore zero units at the start of a String, so the length is mixed in here to tell
/// such Strings apart.
static INLINE u32 finish64(u64 raw, size_t n) {
    u64 h = fmix64(raw ^ (n * 0x9E3779B97F4A7C15ull));
    return nonZero(static_cast<u32>(h ^ (h >> 32)));
}
/// Returns `x` with its bits in the opposite order.
static INLINE u64 rev64(u64 x) { return __builtin_bitreverse64(x); }

// ============================================================================ v3
// The baseline. The units are read in blocks of 32, as eight 64-bit words that update four lanes, and the last block is
// filled up with zeros. A String of at most 8 units takes a shorter path with two words. The three hash functions here
// give the same hash, and differ only in how they read a short String or the partial last block.
namespace v3 {
/// The number xored into the first word of each pair before the pair is multiplied, and into the state before it is
/// multiplied by the length.
constexpr u64 K = 0xa0761d6478bd642full;
/// The starting values of the four lanes, which are also xored in at other steps of the hash.
constexpr u64 S[4] = {0xe7037ed1a0b428dbull, 0x8ebc6af09c88c6e3ull, 0x589965cc75374cc3ull,
                      0x1d8e4e27c47d124full};
/// Returns the two halves of the 128-bit product of `a` and `b`, xored together. If either is 0 the result is 0,
/// whatever the other is, which is the weakness that the differential test uses.
static INLINE u64 mum(u64 a, u64 b) {
    u128 r = static_cast<u128>(a) * b;
    return static_cast<u64>(r) ^ static_cast<u64>(r >> 64);
}
/// Returns the v3 hash of the `n` units at `p`. A short String or a partial last block is copied to a zeroed buffer on
/// the stack.
NOINLINE u32 hash(const u16* p, size_t n) {
    if (n <= 8) {
        u16 buf[8] = {0};
        memcpy(buf, p, n * 2);
        u64 w[2];
        memcpy(w, buf, 16);
        u64 h = mum(w[0] ^ K, w[1] ^ S[0]);
        h = mum(h ^ K, static_cast<u64>(n) ^ S[0]);
        return nonZero(static_cast<u32>(h ^ (h >> 32)));
    }
    u64 l0 = S[0], l1 = S[1], l2 = S[2], l3 = S[3];
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        u64 w[8];
        memcpy(w, p + i, 64);
        l0 = mum(w[0] ^ K, w[1] ^ l0);
        l1 = mum(w[2] ^ K, w[3] ^ l1);
        l2 = mum(w[4] ^ K, w[5] ^ l2);
        l3 = mum(w[6] ^ K, w[7] ^ l3);
    }
    if (i < n) {
        u16 buf[32] = {0};
        memcpy(buf, p + i, (n - i) * 2);
        u64 w[8];
        memcpy(w, buf, 64);
        l0 = mum(w[0] ^ K, w[1] ^ l0);
        l1 = mum(w[2] ^ K, w[3] ^ l1);
        l2 = mum(w[4] ^ K, w[5] ^ l2);
        l3 = mum(w[6] ^ K, w[7] ^ l3);
    }
    u64 h = mum(l0 ^ S[1], l1 ^ S[2]) ^ mum(l2 ^ S[3], l3 ^ S[0]);
    h = mum(h ^ K, static_cast<u64>(n) ^ S[0]);
    return nonZero(static_cast<u32>(h ^ (h >> 32)));
}
#ifdef __AVX512F__
/// Returns the v3 hash of the `n` units at `p`, reading a short String or a partial last block with one masked load.
/// This avoids the store-forwarding stall of the plain version, which copies a variable number of bytes and then reads
/// them back as 8-byte words.
NOINLINE u32 hashMasked(const u16* p, size_t n) {
    if (n <= 8) {
        __m128i x = _mm_maskz_loadu_epi16(static_cast<__mmask8>((1u << n) - 1), p);
        u64 h = mum(static_cast<u64>(_mm_cvtsi128_si64(x)) ^ K, static_cast<u64>(_mm_extract_epi64(x, 1)) ^ S[0]);
        h = mum(h ^ K, static_cast<u64>(n) ^ S[0]);
        return nonZero(static_cast<u32>(h ^ (h >> 32)));
    }
    u64 l0 = S[0], l1 = S[1], l2 = S[2], l3 = S[3];
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        u64 w[8];
        memcpy(w, p + i, 64);
        l0 = mum(w[0] ^ K, w[1] ^ l0);
        l1 = mum(w[2] ^ K, w[3] ^ l1);
        l2 = mum(w[4] ^ K, w[5] ^ l2);
        l3 = mum(w[6] ^ K, w[7] ^ l3);
    }
    if (i < n) {
        // The words are taken straight from the register, because storing it and loading 8-byte words can stall too.
        const __m512i z = _mm512_maskz_loadu_epi16(static_cast<__mmask32>((1ull << (n - i)) - 1), p + i);
        const __m128i q0 = _mm512_castsi512_si128(z), q1 = _mm512_extracti32x4_epi32(z, 1),
                      q2 = _mm512_extracti32x4_epi32(z, 2), q3 = _mm512_extracti32x4_epi32(z, 3);
        l0 = mum(static_cast<u64>(_mm_cvtsi128_si64(q0)) ^ K, static_cast<u64>(_mm_extract_epi64(q0, 1)) ^ l0);
        l1 = mum(static_cast<u64>(_mm_cvtsi128_si64(q1)) ^ K, static_cast<u64>(_mm_extract_epi64(q1, 1)) ^ l1);
        l2 = mum(static_cast<u64>(_mm_cvtsi128_si64(q2)) ^ K, static_cast<u64>(_mm_extract_epi64(q2, 1)) ^ l2);
        l3 = mum(static_cast<u64>(_mm_cvtsi128_si64(q3)) ^ K, static_cast<u64>(_mm_extract_epi64(q3, 1)) ^ l3);
    }
    u64 h = mum(l0 ^ S[1], l1 ^ S[2]) ^ mum(l2 ^ S[3], l3 ^ S[0]);
    h = mum(h ^ K, static_cast<u64>(n) ^ S[0]);
    return nonZero(static_cast<u32>(h ^ (h >> 32)));
}
#endif
/// A run of set lanes followed by a run of clear ones. Loading 32-bit lanes from `kDwordMask + 8 - d` gives a mask
/// that selects the first `d` lanes, for `d` up to 8.
alignas(64) const int32_t kDwordMask[16] = {-1, -1, -1, -1, -1, -1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0};
/// 32 set units followed by 32 clear ones. Loading from `kUnitMask + 32 - t` gives a mask that keeps the first `t`
/// units, for `t` up to 32.
alignas(64) const u16 kUnitMask[64] = {
    0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF,
    0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
/// Returns the v3 hash of the `n` units at `p`, reading a short String or a partial last block with AVX2 masked loads.
///
/// Those loads select 32-bit lanes. When `n` is odd, they also read the 2 bytes after the last unit, which must be
/// readable, and the unit read there is then cleared.
NOINLINE u32 hashAvx2Tail(const u16* p, size_t n) {
    if (n <= 8) {
        const size_t d = (n + 1) / 2;
        __m128i x = _mm_maskload_epi32(reinterpret_cast<const int*>(p), _mm_loadu_si128(reinterpret_cast<const __m128i*>(kDwordMask + 8 - d)));
        x = _mm_and_si128(x, _mm_loadu_si128(reinterpret_cast<const __m128i*>(kUnitMask + 32 - n)));
        u64 h = mum(static_cast<u64>(_mm_cvtsi128_si64(x)) ^ K, static_cast<u64>(_mm_extract_epi64(x, 1)) ^ S[0]);
        h = mum(h ^ K, static_cast<u64>(n) ^ S[0]);
        return nonZero(static_cast<u32>(h ^ (h >> 32)));
    }
    u64 l0 = S[0], l1 = S[1], l2 = S[2], l3 = S[3];
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        u64 w[8];
        memcpy(w, p + i, 64);
        l0 = mum(w[0] ^ K, w[1] ^ l0);
        l1 = mum(w[2] ^ K, w[3] ^ l1);
        l2 = mum(w[4] ^ K, w[5] ^ l2);
        l3 = mum(w[6] ^ K, w[7] ^ l3);
    }
    if (i < n) {
        const size_t t = n - i, d = (t + 1) / 2;
        const int* q = reinterpret_cast<const int*>(p + i);
        __m256i y0 = _mm256_maskload_epi32(q, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(kDwordMask + 8 - (d < 8 ? d : 8))));
        __m256i y1 = _mm256_maskload_epi32(q + 8, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(kDwordMask + 8 - (d > 8 ? d - 8 : 0))));
        y0 = _mm256_and_si256(y0, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(kUnitMask + 32 - t)));
        y1 = _mm256_and_si256(y1, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(kUnitMask + 48 - t)));
        const __m128i q0 = _mm256_castsi256_si128(y0), q1 = _mm256_extracti128_si256(y0, 1),
                      q2 = _mm256_castsi256_si128(y1), q3 = _mm256_extracti128_si256(y1, 1);
        l0 = mum(static_cast<u64>(_mm_cvtsi128_si64(q0)) ^ K, static_cast<u64>(_mm_extract_epi64(q0, 1)) ^ l0);
        l1 = mum(static_cast<u64>(_mm_cvtsi128_si64(q1)) ^ K, static_cast<u64>(_mm_extract_epi64(q1, 1)) ^ l1);
        l2 = mum(static_cast<u64>(_mm_cvtsi128_si64(q2)) ^ K, static_cast<u64>(_mm_extract_epi64(q2, 1)) ^ l2);
        l3 = mum(static_cast<u64>(_mm_cvtsi128_si64(q3)) ^ K, static_cast<u64>(_mm_extract_epi64(q3, 1)) ^ l3);
    }
    u64 h = mum(l0 ^ S[1], l1 ^ S[2]) ^ mum(l2 ^ S[3], l3 ^ S[0]);
    h = mum(h ^ K, static_cast<u64>(n) ^ S[0]);
    return nonZero(static_cast<u32>(h ^ (h >> 32)));
}
}  // namespace v3

#ifdef __AVX512F__
// ============================================================================ GF(2) folding, 64-byte vectors
// The stream is the units' bytes in order. Its bits, taken from the first byte to the last and from the least
// significant bit of each, are the coefficients of a polynomial, highest degree first. This is the bit order of
// CRC32C, called reflected: in a 16-byte chunk read as a little-endian number, bit m is the coefficient of x^(127-m),
// times x for each bit of the stream after the chunk. The degree of a bit thus depends only on its distance from the
// end, which composition needs.
//
// Folding a chunk X forward by D bits gives a chunk to xor into the one D bits further on. It is
// `X.lo64 * klo ^ X.hi64 * khi`, with carry-less multiplies and two constants that depend on D and on the modulus. The
// `init` function of each method makes them.

/// The constants that fold 64-byte vectors for one modulus. Each 16-byte lane holds `klo` in its low half and `khi` in
/// its high half. The number in a name is the distance in bits, and all four lanes of `k2048` and `k512` are alike.
/// `kred` folds lanes 0, 1 and 2 onto lane 3, so its lanes have different distances and its lane 3 is zero.
struct FoldK {
    __m512i k2048, k512, kred;
    __m128i k128;
};
/// Returns each 16-byte lane of `a`, folded by the distance of `k`, xored with the same lane of `data`.
static INLINE __m512i fold512(__m512i a, __m512i k, __m512i data) {
    return _mm512_ternarylogic_epi64(_mm512_clmulepi64_epi128(a, k, 0x00),
                                     _mm512_clmulepi64_epi128(a, k, 0x11), data, 0x96);
}
/// Returns the chunk `a`, folded by the distance of `k`, xored with `data`.
static INLINE __m128i fold128(__m128i a, __m128i k, __m128i data) {
    return _mm_ternarylogic_epi64(_mm_clmulepi64_si128(a, k, 0x00), _mm_clmulepi64_si128(a, k, 0x11),
                                  data, 0x96);
}
/// Returns a 16-byte chunk with the same remainder as the `L` bytes at `b`. `L` must not be 0. The end of the chunk is
/// the end of the stream.
///
/// The stream is read as if zero bytes came before it to make its length a multiple of 16, since leading zeros do not
/// change a polynomial. The first load masks those bytes off, and a masked load does not fault on them, so nothing
/// before `b` is read. With `INIT`, 0xFFFFFFFF is xored into the first four bytes of the stream, as CRC32C's starting
/// value requires, and `L` must then be at least 64.
template <bool INIT>
static INLINE __m128i foldStream(const u8* b, size_t L, const FoldK& K) {
    const size_t pad = (16 - (L & 15)) & 15;
    const u8* q = reinterpret_cast<const u8*>(reinterpret_cast<uintptr_t>(b) - pad);
    const size_t N = L + pad;
    size_t pos;
    __m128i x;
    if (N >= 64) {
        __m512i a = _mm512_maskz_loadu_epi8(~0ull << pad, q);
        if (INIT) a = _mm512_xor_si512(a, _mm512_maskz_set1_epi8(0xFull << pad, static_cast<char>(0xFF)));
        if (N >= 256) {
            __m512i a1 = _mm512_loadu_si512(q + 64), a2 = _mm512_loadu_si512(q + 128),
                    a3 = _mm512_loadu_si512(q + 192);
            for (pos = 256; pos + 256 <= N; pos += 256) {
                a = fold512(a, K.k2048, _mm512_loadu_si512(q + pos));
                a1 = fold512(a1, K.k2048, _mm512_loadu_si512(q + pos + 64));
                a2 = fold512(a2, K.k2048, _mm512_loadu_si512(q + pos + 128));
                a3 = fold512(a3, K.k2048, _mm512_loadu_si512(q + pos + 192));
            }
            a1 = fold512(a, K.k512, a1);
            a2 = fold512(a1, K.k512, a2);
            a = fold512(a2, K.k512, a3);
        } else {
            pos = 64;
        }
        for (; pos + 64 <= N; pos += 64) a = fold512(a, K.k512, _mm512_loadu_si512(q + pos));
        // Lanes 0 to 2 are folded onto lane 3, where `kred` is zero, and then the four lanes are xored together.
        __m512i t = _mm512_xor_si512(_mm512_clmulepi64_epi128(a, K.kred, 0x00),
                                     _mm512_clmulepi64_epi128(a, K.kred, 0x11));
        __m256i h = _mm256_xor_si256(_mm512_castsi512_si256(t), _mm512_extracti64x4_epi64(t, 1));
        x = _mm_xor_si128(_mm_xor_si128(_mm256_castsi256_si128(h), _mm256_extracti128_si256(h, 1)),
                          _mm512_extracti32x4_epi32(a, 3));
    } else {
        x = _mm_maskz_loadu_epi8(static_cast<__mmask16>(0xFFFFu << pad), q);
        pos = 16;
    }
    for (; pos + 16 <= N; pos += 16) x = fold128(x, K.k128, _mm_loadu_si128(reinterpret_cast<const __m128i*>(q + pos)));
    return x;
}

#endif

// ============================================================================ GF(2) folding, 16 and 32-byte vectors
// The same folding with 16-byte PCLMULQDQ or 32-byte VPCLMULQDQ, neither of which `-march=x86-64-v3` includes. These
// functions use no masked loads. The caller passes in the start of the stream, already loaded, and the rest is read as
// whole chunks.

/// The constants that fold 16-byte and 32-byte vectors for one modulus. Each 16-byte lane holds `klo` in its low half
/// and `khi` in its high half, and the number in a name is the distance in bits. The Rabin method leaves the 32-byte
/// ones zero.
struct Fold2K {
    __m128i k512, k128;
    __m256i k1024, k256;
};
/// Loads 16 bytes from `p`, which need not be aligned.
static INLINE __m128i ld16(const u8* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }
/// Returns the chunk `a`, folded by the distance of `k`, xored with `data`.
static INLINE __m128i fx(__m128i a, __m128i k, __m128i data) {
    return _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(a, k, 0x00), _mm_clmulepi64_si128(a, k, 0x11)), data);
}
/// Returns a chunk with the same remainder as a stream of `N` bytes, which is `x0` followed by the bytes from `q + 16`
/// to `q + N`. `N` must be a multiple of 16 and not 0. The first 16 bytes at `q` are not read, so `q` may point before
/// the String.
static INLINE __m128i fold128Core(__m128i x0, const u8* q, size_t N, const Fold2K& K) {
    size_t pos = 16;
    if (N >= 64) {
        __m128i x1 = ld16(q + 16), x2 = ld16(q + 32), x3 = ld16(q + 48);
        for (pos = 64; pos + 64 <= N; pos += 64) {
            x0 = fx(x0, K.k512, ld16(q + pos));
            x1 = fx(x1, K.k512, ld16(q + pos + 16));
            x2 = fx(x2, K.k512, ld16(q + pos + 32));
            x3 = fx(x3, K.k512, ld16(q + pos + 48));
        }
        x1 = fx(x0, K.k128, x1);
        x2 = fx(x1, K.k128, x2);
        x0 = fx(x2, K.k128, x3);
    }
    for (; pos + 16 <= N; pos += 16) x0 = fx(x0, K.k128, ld16(q + pos));
    return x0;
}
/// Lets a function use VPCLMULQDQ even if the compiler's target lacks it. Calling such a function on a CPU without the
/// instruction is an error that nothing here checks for.
#define VPCL __attribute__((target("avx2,vpclmulqdq,pclmul")))
/// Loads 32 bytes from `p`, which need not be aligned.
VPCL static INLINE __m256i ld32(const u8* p) { return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)); }
/// Returns each 16-byte lane of `a`, folded by the distance of `k`, xored with the same lane of `data`.
VPCL static INLINE __m256i fy(__m256i a, __m256i k, __m256i data) {
    return _mm256_xor_si256(_mm256_xor_si256(_mm256_clmulepi64_epi128(a, k, 0x00), _mm256_clmulepi64_epi128(a, k, 0x11)), data);
}
/// Returns a chunk with the same remainder as a stream of `N` bytes, which is `y0` followed by the bytes from `q + 32`
/// to `q + N`. `N` must be a multiple of 16 and at least 128.
VPCL static INLINE __m128i fold256Core(__m256i y0, const u8* q, size_t N, const Fold2K& K) {
    __m256i y1 = ld32(q + 32), y2 = ld32(q + 64), y3 = ld32(q + 96);
    size_t pos;
    for (pos = 128; pos + 128 <= N; pos += 128) {
        y0 = fy(y0, K.k1024, ld32(q + pos));
        y1 = fy(y1, K.k1024, ld32(q + pos + 32));
        y2 = fy(y2, K.k1024, ld32(q + pos + 64));
        y3 = fy(y3, K.k1024, ld32(q + pos + 96));
    }
    y1 = fy(y0, K.k256, y1);
    y2 = fy(y1, K.k256, y2);
    y0 = fy(y2, K.k256, y3);
    for (; pos + 32 <= N; pos += 32) y0 = fy(y0, K.k256, ld32(q + pos));
    __m128i x = fx(_mm256_castsi256_si128(y0), K.k128, _mm256_extracti128_si256(y0, 1));
    for (; pos + 16 <= N; pos += 16) x = fx(x, K.k128, ld16(q + pos));
    return x;
}

// ============================================================================ CRC32C
// The raw state is the 32-bit CRC register after the units' bytes, started from 0xFFFFFFFF and without the inversion
// that ends a standard CRC32C. P is the Castagnoli polynomial, of degree 32. A `u32` holds a polynomial in reflected
// order, so bit i is the coefficient of x^(31-i).
namespace crc {
/// P without its x^32 term.
constexpr u32 POLY = 0x82F63B78u;
/// The polynomials 1 and x.
constexpr u32 ONE = 1u << 31, X = 1u << 30;

/// Returns the CRC register `c` after the `n` bytes at `p`, one bit at a time.
u32 ref(u32 c, const u8* p, size_t n) {
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (POLY & (0u - (c & 1)));
    }
    return c;
}
/// Returns `a * b` mod P, one bit at a time.
u32 mulRef(u32 a, u32 b) {
    if (!a) return 0;
    u32 m = ONE, r = 0;
    for (;;) {
        if (a & m) {
            r ^= b;
            if ((a & (m - 1)) == 0) break;
        }
        m >>= 1;
        b = (b & 1) ? (b >> 1) ^ POLY : b >> 1;
    }
    return r;
}
/// Returns x^`e` mod P.
u32 powRef(u64 e) {
    u32 r = ONE, base = X;
    while (e) {
        if (e & 1) r = mulRef(r, base);
        base = mulRef(base, base);
        e >>= 1;
    }
    return r;
}
/// x^-1 mod P. `init` sets it.
u32 xinv;
/// Returns x^`e` mod P, where `e` may be negative. A negative `e` takes one multiply for each step below 0.
u32 powSigned(int64_t e) {
    if (e >= 0) return powRef(static_cast<u64>(e));
    u32 r = ONE;
    for (int64_t i = 0; i < -e; ++i) r = mulRef(r, xinv);
    return r;
}
/// Returns `a * b * x^33` mod P, using one carry-less multiply and the crc32 instruction to reduce the product.
///
/// The factor x^33 comes from the bit order and from the instruction. To cancel it, constants are kept as
/// `hat(v) = v * x^-33`, for which `M(a, hat(b))` is `a * b` and `M(hat(a), hat(b))` is `hat(a * b)`.
static INLINE u32 M(u32 a, u32 b) {
    __m128i r = _mm_clmulepi64_si128(_mm_cvtsi32_si128(static_cast<int>(a)), _mm_cvtsi32_si128(static_cast<int>(b)), 0);
    return static_cast<u32>(_mm_crc32_u64(0, static_cast<u64>(_mm_cvtsi128_si64(r))));
}
/// The powers x^(2^k), each as its `hat`. `init` sets them.
u32 hatPow[64];
/// Returns `v * x^-33` mod P, the form in which `M` takes a constant.
u32 hat(u32 v) { return mulRef(v, powSigned(-33)); }
/// Returns `c * x^bits` mod P, with one multiply for each bit set in `bits`.
static INLINE u32 shiftBits(u32 c, u64 bits) {
    if (!bits) return c;
    u32 h = hatPow[__builtin_ctzll(bits)];
    bits &= bits - 1;
    while (bits) {
        h = M(h, hatPow[__builtin_ctzll(bits)]);
        bits &= bits - 1;
    }
    return M(c, h);
}
/// Returns the raw state of a String followed by another of `nb` units, from their raw states `a` and `b`. The
/// starting value 0xFFFFFFFF is xored into `a` before `a` is shifted past the second String, which cancels the one
/// already in `b`.
NOINLINE u64 combine(u64 a, u64 b, size_t nb) { return shiftBits(static_cast<u32>(a) ^ 0xFFFFFFFFu, 16ull * nb) ^ static_cast<u32>(b); }
/// Returns the same as `combine`, computed with the bit-by-bit multiply.
u64 combineRef(u64 a, u64 b, size_t nb) { return mulRef(static_cast<u32>(a) ^ 0xFFFFFFFFu, powRef(16ull * nb)) ^ static_cast<u32>(b); }
/// Returns the raw state of the `n` units at `p`, computed one bit at a time. The fast functions are checked against
/// it.
u64 rawRef(const u16* p, size_t n) { return ref(0xFFFFFFFFu, reinterpret_cast<const u8*>(p), 2 * n); }
/// Returns the hash of a String of `n` units whose raw state is `raw`.
static INLINE u32 fin(u64 raw, size_t n) { return nonZero(fmix32(static_cast<u32>(raw) ^ static_cast<u32>(n))); }

/// Loads 8 bytes from `p`, which need not be aligned.
static INLINE u64 ld8(const u8* p) { u64 w; memcpy(&w, p, 8); return w; }
/// Returns the CRC register `c` after the `L` bytes at `b`. `L` must be even and less than 8.
static INLINE u64 tail(u64 c, const u8* b, size_t L) {
    if (L >= 4) { u32 w; memcpy(&w, b, 4); c = _mm_crc32_u32(static_cast<u32>(c), w); b += 4; L -= 4; }
    if (L) { u16 w; memcpy(&w, b, 2); c = _mm_crc32_u16(static_cast<u32>(c), w); }
    return c;
}
/// Returns the CRC register `c` after the `L` bytes at `b`, 8 bytes at a time. `L` must be even.
static INLINE u64 seq(u64 c, const u8* b, size_t L) {
    size_t i = 0;
    for (; i + 8 <= L; i += 8) c = _mm_crc32_u64(c, ld8(b + i));
    return tail(c, b + i, L - i);
}
/// Returns the raw state of the `n` units at `p`, using one stream of the crc32 instruction.
NOINLINE u64 raw1(const u16* p, size_t n) { return static_cast<u32>(seq(0xFFFFFFFFu, reinterpret_cast<const u8*>(p), 2 * n)); }

/// The constants that join three streams of BLK bytes: `k2` moves a state past two streams and `k1` past one. They are
/// x^(16 BLK) and x^(8 BLK), each as its `hat`.
struct Tier { u32 k2, k1; };
/// The constants for streams of 2048, 256 and 32 bytes, in that order. `init` sets them.
Tier tiers[3];
/// Returns the CRC register `c0` after as many blocks of `3 * BLK` bytes as fit in the `L` bytes at `b`, and moves `b`
/// and `L` past them. `t` must hold the constants for `BLK`, which must be a multiple of 8.
///
/// Each block is read as three streams at once, because the crc32 instruction can start again before its last result
/// is ready.
template <size_t BLK>
static INLINE u64 stride3(const u8*& b, size_t& L, u64 c0, const Tier& t) {
    while (L >= 3 * BLK) {
        u64 c1 = 0, c2 = 0;
        for (size_t i = 0; i < BLK; i += 8) {
            c0 = _mm_crc32_u64(c0, ld8(b + i));
            c1 = _mm_crc32_u64(c1, ld8(b + BLK + i));
            c2 = _mm_crc32_u64(c2, ld8(b + 2 * BLK + i));
        }
        c0 = M(static_cast<u32>(c0), t.k2) ^ M(static_cast<u32>(c1), t.k1) ^ c2;
        b += 3 * BLK;
        L -= 3 * BLK;
    }
    return c0;
}
/// Returns the raw state of the `L` bytes at `b`, using three streams while at least 96 bytes are left, and one for
/// the rest. `L` must be even.
static INLINE u64 raw3b(const u8* b, size_t L) {
    u64 c = 0xFFFFFFFFu;
    c = stride3<2048>(b, L, c, tiers[0]);
    c = stride3<256>(b, L, c, tiers[1]);
    c = stride3<32>(b, L, c, tiers[2]);
    return static_cast<u32>(seq(c, b, L));
}
/// Returns the raw state of the `n` units at `p`, computed as `raw3b` does.
NOINLINE u64 raw3(const u16* p, size_t n) { return raw3b(reinterpret_cast<const u8*>(p), 2 * n); }

/// Returns the hash of the `n` units at `p`, from `raw1`.
NOINLINE u32 hash1(const u16* p, size_t n) { return fin(raw1(p, n), n); }
/// Returns the hash of the `n` units at `p`, from `raw3`.
NOINLINE u32 hash3(const u16* p, size_t n) { return fin(raw3(p, n), n); }
#ifdef __AVX512F__
/// The constants that fold 64-byte vectors modulo P. `init` sets them.
FoldK fk;
/// Returns the raw state of the `L` bytes at `b`, using 64-byte folding. `L` must be at least 64.
static INLINE u64 foldRaw(const u8* b, size_t L) {
    __m128i x = foldStream<true>(b, L, fk);
    u64 c = _mm_crc32_u64(0, static_cast<u64>(_mm_cvtsi128_si64(x)));
    return static_cast<u32>(_mm_crc32_u64(c, static_cast<u64>(_mm_extract_epi64(x, 1))));
}
/// Returns the raw state of the `n` units at `p`, using 64-byte folding from 64 units and `raw3b` below.
NOINLINE u64 rawFold(const u16* p, size_t n) {
    const u8* b = reinterpret_cast<const u8*>(p);
    return 2 * n >= 128 ? foldRaw(b, 2 * n) : raw3b(b, 2 * n);
}
/// Returns the raw state of the `n` units at `p`, using 64-byte folding from 32 units and `raw3b` below.
NOINLINE u64 rawFoldOnly(const u16* p, size_t n) {
    const u8* b = reinterpret_cast<const u8*>(p);
    return 2 * n >= 64 ? foldRaw(b, 2 * n) : raw3b(b, 2 * n);
}
/// Returns the hash of the `n` units at `p`, from `rawFold`.
NOINLINE u32 hashFold(const u16* p, size_t n) { return fin(rawFold(p, n), n); }
/// Returns the hash of the `n` units at `p`, from `rawFoldOnly`.
NOINLINE u32 hashFoldOnly(const u16* p, size_t n) { return fin(rawFoldOnly(p, n), n); }
#endif

/// The constants that fold 16-byte and 32-byte vectors modulo P. `init` sets them.
Fold2K fk2;
/// Returns the CRC register after the 16 bytes of `x`, started from 0.
static INLINE u64 chunkCrc(__m128i x) {
    u64 c = _mm_crc32_u64(0, static_cast<u64>(_mm_cvtsi128_si64(x)));
    return _mm_crc32_u64(c, static_cast<u64>(_mm_extract_epi64(x, 1)));
}
/// Returns the raw state of the `L` bytes at `b`, using 16-byte folding. `L` must be even and at least 16.
///
/// The folding covers the whole 16-byte chunks, counted from the start. The chunk it leaves and the bytes after it go
/// through the crc32 instruction.
static INLINE u64 fold128Raw(const u8* b, size_t L) {
    const size_t N = L & ~size_t(15);
    __m128i x = fold128Core(_mm_xor_si128(ld16(b), _mm_cvtsi32_si128(-1)), b, N, fk2);
    return static_cast<u32>(seq(chunkCrc(x), b + N, L - N));
}
/// Returns the raw state of the `n` units at `p`, using 16-byte folding from 64 units and `raw3b` below.
NOINLINE u64 rawFold128(const u16* p, size_t n) {
    const u8* b = reinterpret_cast<const u8*>(p);
    return 2 * n >= 128 ? fold128Raw(b, 2 * n) : raw3b(b, 2 * n);
}
/// Returns the raw state of the `n` units at `p`, using 32-byte folding from 128 units and the same as `rawFold128`
/// below.
VPCL NOINLINE u64 rawFold256(const u16* p, size_t n) {
    const u8* b = reinterpret_cast<const u8*>(p);
    const size_t L = 2 * n;
    if (L < 256) return L >= 128 ? fold128Raw(b, L) : raw3b(b, L);
    const size_t N = L & ~size_t(15);
    __m128i x = fold256Core(_mm256_xor_si256(ld32(b), _mm256_set_epi64x(0, 0, 0, 0xFFFFFFFFll)), b, N, fk2);
    return static_cast<u32>(seq(chunkCrc(x), b + N, L - N));
}
/// Returns the hash of the `n` units at `p`, from `rawFold128`.
NOINLINE u32 hashFold128(const u16* p, size_t n) { return fin(rawFold128(p, n), n); }
/// Returns the raw state of the `n` units at `p` xored with the length, and 1 instead of 0. This is a control for the
/// quality tests. Flipping an input bit flips the same output bits whatever the key, unless a 0 is replaced, so it
/// should fail the avalanche test.
NOINLINE u32 hashRawControl(const u16* p, size_t n) { return nonZero(static_cast<u32>(rawFold128(p, n)) ^ static_cast<u32>(n)); }
/// Returns the hash of the `n` units at `p`, from `rawFold256`.
VPCL NOINLINE u32 hashFold256(const u16* p, size_t n) { return fin(rawFold256(p, n), n); }

/// Computes the constants of the CRC32C methods. Ends the program if x^-1 is wrong.
void init() {
    xinv = ((POLY << 1) | 1u);
    if (mulRef(xinv, X) != ONE) { fprintf(stderr, "crc: x^-1 wrong\n"); exit(1); }
    for (int k = 0; k < 64; ++k) hatPow[k] = hat(powRef(1ull << k));
    const size_t blks[3] = {2048, 256, 32};
    for (int i = 0; i < 3; ++i) tiers[i] = {hat(powRef(16ull * blks[i])), hat(powRef(8ull * blks[i]))};
    // The constants that fold by D bits: x^(D-33) as the high half and x^(D+31) as the low half.
    auto kp = [](u64 D) { return _mm_set_epi64x(powSigned(static_cast<int64_t>(D) - 33), powRef(D + 31)); };
    fk2.k512 = kp(512);
    fk2.k128 = kp(128);
    fk2.k1024 = _mm256_set_m128i(kp(1024), kp(1024));
    fk2.k256 = _mm256_set_m128i(kp(256), kp(256));
#ifdef __AVX512F__
    fk.k2048 = _mm512_broadcast_i32x4(kp(2048));
    fk.k512 = _mm512_broadcast_i32x4(kp(512));
    fk.k128 = kp(128);
    __m128i r384 = kp(384), r256 = kp(256), r128 = kp(128);
    fk.kred = _mm512_inserti32x4(_mm512_inserti32x4(_mm512_inserti32x4(_mm512_setzero_si512(), r384, 0), r256, 1), r128, 2);
#endif
}
}  // namespace crc

// ============================================================================ Rabin fingerprint, 64-bit
// The raw state is the remainder of the stream modulo P, a random irreducible polynomial of degree 64, in reflected
// order: bit i is the coefficient of x^(63-i). The slow functions compute in the normal order, where bit k is the
// coefficient of x^k, and `Pl` is kept in it, but the raw states that `rawRef` and `combineRef` take or return are
// reflected like the others. The state of an empty String is 0.
namespace rabin {
/// P without its x^64 term, in normal order. `init` sets it.
u64 Pl;
/// The constants of `barrett`: P without its x^64 term, and the quotient of x^128 by P without its x^64 term, both
/// reflected. `init` sets them.
u64 PlR, muR;
/// Returns `r * x` mod P, in normal order.
static u64 xtimes(u64 r) { u64 top = r >> 63; r <<= 1; return top ? r ^ Pl : r; }
/// Returns `a * b` mod P, in normal order, one bit at a time.
static u64 mulN(u64 a, u64 b) {
    u64 r = 0;
    for (int k = 63; k >= 0; --k) {
        r = xtimes(r);
        if ((b >> k) & 1) r ^= a;
    }
    return r;
}
/// Returns x^`e` mod P, in normal order.
static u64 powN(u128 e) {
    u64 r = 1, base = 2;
    while (e) {
        if (e & 1) r = mulN(r, base);
        base = mulN(base, base);
        e >>= 1;
    }
    return r;
}
/// Returns the degree of `a`, in normal order, or -1 if `a` is 0.
static int deg128(u128 a) { if (!a) return -1; u64 hi = static_cast<u64>(a >> 64); return hi ? 127 - __builtin_clzll(hi) : 63 - __builtin_clzll(static_cast<u64>(a)); }
/// Returns the greatest common divisor of `a` and `b`, in normal order.
static u128 gcdN(u128 a, u128 b) {
    while (b) {
        while (deg128(a) >= deg128(b)) a ^= b << (deg128(a) - deg128(b));
        std::swap(a, b);
    }
    return a;
}
/// Returns whether x^64 + `pl` is irreducible, and leaves `Pl` set to `pl` either way.
///
/// This is Rabin's test. A polynomial P of degree 64 is irreducible when x^(2^64) is x mod P and x^(2^32) - x has no
/// factor in common with P.
static bool irreducible(u64 pl) {
    Pl = pl;
    u64 t = 2;
    for (int i = 0; i < 32; ++i) t = mulN(t, t);  // x^(2^32)
    u128 P = (static_cast<u128>(1) << 64) | pl;
    if (deg128(gcdN(P, static_cast<u128>(t ^ 2))) != 0) return false;
    for (int i = 0; i < 32; ++i) t = mulN(t, t);  // x^(2^64)
    return t == 2;
}
/// Returns the raw state of the `n` units at `p`, computed one bit at a time. The fast functions are checked against
/// it.
u64 rawRef(const u16* p, size_t n) {
    const u8* b = reinterpret_cast<const u8*>(p);
    u64 r = 0;
    for (size_t i = 0; i < 2 * n; ++i)
        for (int k = 0; k < 8; ++k) r = xtimes(r) ^ ((b[i] >> k) & 1);
    return rev64(r);
}
/// Returns the remainder of the chunk `X` mod P, by Barrett reduction: two multiplies by constants in place of a
/// division. The low half of `X` holds the higher degrees.
static INLINE u64 barrett(__m128i X) {
    const __m128i K = _mm_set_epi64x(static_cast<long long>(PlR), static_cast<long long>(muR));
    const u64 A = static_cast<u64>(_mm_cvtsi128_si64(X)), B = static_cast<u64>(_mm_extract_epi64(X, 1));
    const __m128i t = _mm_clmulepi64_si128(X, K, 0x00);
    const u64 q = A ^ (static_cast<u64>(_mm_cvtsi128_si64(t)) << 1);
    const __m128i u = _mm_clmulepi64_si128(_mm_cvtsi64_si128(static_cast<long long>(q)), K, 0x10);
    const u64 ulo = static_cast<u64>(_mm_cvtsi128_si64(u)), uhi = static_cast<u64>(_mm_extract_epi64(u, 1));
    return B ^ ((ulo >> 63) | (uhi << 1));
}
/// Returns `a * b * x` mod P. The factor x comes from the bit order. To cancel it, constants are kept as
/// `hat(v) = v * x^-1`, for which `M(a, hat(b))` is `a * b` and `M(hat(a), hat(b))` is `hat(a * b)`.
static INLINE u64 M(u64 a, u64 b) {
    return barrett(_mm_clmulepi64_si128(_mm_cvtsi64_si128(static_cast<long long>(a)), _mm_cvtsi64_si128(static_cast<long long>(b)), 0));
}
/// The powers x^(2^k), each as its `hat`. `init` sets them.
u64 hatPow[64];
/// Returns `c * x^bits` mod P, with one multiply for each bit set in `bits`.
static INLINE u64 shiftBits(u64 c, u64 bits) {
    if (!bits) return c;
    u64 h = hatPow[__builtin_ctzll(bits)];
    bits &= bits - 1;
    while (bits) {
        h = M(h, hatPow[__builtin_ctzll(bits)]);
        bits &= bits - 1;
    }
    return M(c, h);
}
/// Returns the raw state of a String followed by another of `nb` units, from their raw states `a` and `b`.
NOINLINE u64 combine(u64 a, u64 b, size_t nb) { return shiftBits(a, 16ull * nb) ^ b; }
/// Returns the same as `combine`, computed with the bit-by-bit multiply.
u64 combineRef(u64 a, u64 b, size_t nb) { return rev64(mulN(rev64(a), powN(16ull * nb))) ^ b; }

#ifdef __AVX512F__
/// The constants that fold 64-byte vectors modulo P. `init` sets them.
FoldK fk;
/// Returns the raw state of the `n` units at `p`, using 64-byte folding, or 16-byte folding for at most 24 units.
NOINLINE u64 raw(const u16* p, size_t n) {
    if (!n) return 0;
    return barrett(foldStream<false>(reinterpret_cast<const u8*>(p), 2 * n, fk));
}
/// Returns the hash of the `n` units at `p`, from `raw`.
NOINLINE u32 hash(const u16* p, size_t n) { return finish64(raw(p, n), n); }
#endif

/// The constants that fold 16-byte vectors modulo P. `init` sets them, and leaves the 32-byte ones zero.
Fold2K fk2;
/// Loads 8 bytes from `p`, which need not be aligned.
static INLINE u64 ld8(const u8* p) { u64 w; memcpy(&w, p, 8); return w; }
/// Loads 4 bytes from `p`, which need not be aligned.
static INLINE u32 ld4(const u8* p) { u32 w; memcpy(&w, p, 4); return w; }
/// Loads 2 bytes from `p`, which need not be aligned.
static INLINE u16 ld2(const u8* p) { u16 w; memcpy(&w, p, 2); return w; }
/// Returns a chunk that ends with the `r` bytes at `b` and is zero before them. `r` must be even and from 2 to 14.
/// Only those `r` bytes are read.
static INLINE __m128i partialChunk(const u8* b, size_t r) {
    u64 lo, hi = 0;
    if (r >= 8) {
        lo = ld8(b);
        if (r > 8) hi = ld8(b + r - 8) >> (8 * (16 - r));
    } else if (r >= 4) {
        lo = ld4(b);
        if (r == 6) lo |= static_cast<u64>(ld4(b + 2) >> 16) << 32;
    } else {
        lo = ld2(b);
    }
    const u128 v = ((static_cast<u128>(hi) << 64) | lo) << (8 * (16 - r));
    return _mm_set_epi64x(static_cast<long long>(static_cast<u64>(v >> 64)), static_cast<long long>(static_cast<u64>(v)));
}
/// Returns the raw state of the `n` units at `p`, using 16-byte folding. The stream is read as if zero bytes came
/// before it to make its length a multiple of 16, and only the String's own bytes are read.
NOINLINE u64 raw128(const u16* p, size_t n) {
    if (!n) return 0;
    const u8* b = reinterpret_cast<const u8*>(p);
    const size_t L = 2 * n, r = L & 15;
    if (!r) return barrett(fold128Core(ld16(b), b, L, fk2));
    // Where chunk 0 would start; not read there.
    const u8* q = reinterpret_cast<const u8*>(reinterpret_cast<uintptr_t>(b) + r - 16);
    return barrett(fold128Core(partialChunk(b, r), q, L + 16 - r, fk2));
}
/// Returns the hash of the `n` units at `p`, from `raw128`.
NOINLINE u32 hash128(const u16* p, size_t n) { return finish64(raw128(p, n), n); }

/// Picks P from a fixed seed, and computes the constants of the Rabin methods.
void init() {
    std::mt19937_64 rng(20261124);
    do Pl = rng() | 1; while (!irreducible(Pl));
    PlR = rev64(Pl);
    // The quotient of x^128 by P, by long division: the 129 bits of x^128 are shifted in, highest first.
    u64 rem = 0;
    u128 q = 0;
    for (int i = 128; i >= 0; --i) {
        u64 top = rem >> 63;
        rem = (rem << 1) | (i == 128 ? 1 : 0);
        q = (q << 1) | top;
        if (top) rem ^= Pl;
    }
    muR = rev64(static_cast<u64>(q));
    for (int k = 0; k < 64; ++k) hatPow[k] = rev64(powN((static_cast<u128>(1) << k) - 1));
    // The constants that fold by D bits: x^(D-1) as the high half and x^(D+63) as the low half.
    auto kp = [](u64 D) { return _mm_set_epi64x(static_cast<long long>(rev64(powN(D - 1))), static_cast<long long>(rev64(powN(D + 63)))); };
    fk2.k512 = kp(512);
    fk2.k128 = kp(128);
#ifdef __AVX512F__
    fk.k2048 = _mm512_broadcast_i32x4(kp(2048));
    fk.k512 = _mm512_broadcast_i32x4(kp(512));
    fk.k128 = kp(128);
    fk.kred = _mm512_inserti32x4(_mm512_inserti32x4(_mm512_inserti32x4(_mm512_setzero_si512(), kp(384), 0), kp(256), 1), kp(128), 2);
#endif
}
}  // namespace rabin

// ============================================================================ polynomial mod 2^61 - 1
// The raw state is the sum of u[i] * B^(n-1-i) modulo the prime 2^61 - 1, for the units u[0] to u[n-1], with a random
// B. It is always below the prime. The fast functions take the units left over from whole blocks first, and then the
// blocks, so that each block is multiplied by the same table of powers.
namespace p61 {
/// The modulus, a prime for which a remainder needs only shifts and adds.
constexpr u64 P = (1ull << 61) - 1;
/// The units in one block of the vector functions, and in one of the scalar function.
constexpr size_t BLK = 256, SBLK = 32;
/// Returns `x` mod P. `x` must be below 2^122.
static INLINE u64 red(u128 x) {
    u64 r = (static_cast<u64>(x) & P) + static_cast<u64>(x >> 61);
    r = (r & P) + (r >> 61);
    return r >= P ? r - P : r;
}
/// Returns `a * b` mod P. Both must be below 2^61.
static INLINE u64 mulm(u64 a, u64 b) { return red(static_cast<u128>(a) * b); }
/// The point at which the polynomial is evaluated. `init` picks it from a fixed seed.
u64 B;
/// The powers B^k. `init` sets them.
u64 PW[BLK + 1];
/// The powers that multiply the units of a block: entry j is B^(BLK-1-j), with its low 32 bits in `TL` and the 29
/// above them in `TH`. `init` sets them.
alignas(64) u64 TL[BLK], TH[BLK];
/// The powers B^(2^k). `init` sets them.
u64 BP[64];

/// Returns the raw state of the `n` units at `p`, computed one unit at a time. The fast functions are checked against
/// it.
u64 rawRef(const u16* p, size_t n) {
    u64 h = 0;
    for (size_t i = 0; i < n; ++i) h = red(static_cast<u128>(h) * B + p[i]);
    return h;
}
/// Returns B^`e` mod P, from the table for a small `e` and otherwise with one multiply for each bit set in `e`.
static INLINE u64 powB(u64 e) {
    if (e <= BLK) return PW[e];
    u64 r = 1;
    while (e) { r = mulm(r, BP[__builtin_ctzll(e)]); e &= e - 1; }
    return r;
}
/// Returns the raw state of a String followed by another of `nb` units, from their raw states `a` and `b`.
NOINLINE u64 combine(u64 a, u64 b, size_t nb) { u64 r = mulm(a, powB(nb)) + b; return r >= P ? r - P : r; }
/// Returns the same as `combine`, multiplying by B once for each of the `nb` units.
u64 combineRef(u64 a, u64 b, size_t nb) {
    u64 r = a;
    for (size_t i = 0; i < nb; ++i) r = mulm(r, B);
    r += b;
    return r >= P ? r - P : r;
}

/// Returns the raw state of the `n` units at `p`, using scalar multiplies. The products in a block of 32 units do not
/// depend on each other, and are summed before one reduction.
NOINLINE u64 rawScalar(const u16* p, size_t n) {
    size_t r = n % SBLK, i = 0;
    u128 s = 0;
    for (; i < r; ++i) s += static_cast<u128>(p[i]) * PW[r - 1 - i];
    u64 h = red(s);
    for (; i < n; i += SBLK) {
        u128 a0 = 0, a1 = 0;
        for (size_t j = 0; j < SBLK; j += 2) {
            a0 += static_cast<u128>(p[i + j]) * PW[SBLK - 1 - j];
            a1 += static_cast<u128>(p[i + j + 1]) * PW[SBLK - 2 - j];
        }
        h = red(static_cast<u128>(mulm(h, PW[SBLK])) + a0 + a1);
    }
    return h;
}

#ifdef __AVX512F__
/// Returns the sum of `p[j] * (tl[j] + 2^32 * th[j])` for j below `cnt`, not reduced, using AVX-512. `cnt` must be at
/// most `BLK`. Nothing past the first `cnt` elements is read.
///
/// The powers are split into halves because the vector multiply takes 32-bit numbers.
static INLINE u128 block512(const u16* p, size_t cnt, const u64* tl, const u64* th) {
    __m512i l0 = _mm512_setzero_si512(), h0 = l0, l1 = l0, h1 = l0;
    size_t j = 0;
    for (; j + 16 <= cnt; j += 16) {
        __m512i u0 = _mm512_cvtepu16_epi64(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + j)));
        __m512i u1 = _mm512_cvtepu16_epi64(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + j + 8)));
        l0 = _mm512_add_epi64(l0, _mm512_mul_epu32(u0, _mm512_loadu_si512(tl + j)));
        h0 = _mm512_add_epi64(h0, _mm512_mul_epu32(u0, _mm512_loadu_si512(th + j)));
        l1 = _mm512_add_epi64(l1, _mm512_mul_epu32(u1, _mm512_loadu_si512(tl + j + 8)));
        h1 = _mm512_add_epi64(h1, _mm512_mul_epu32(u1, _mm512_loadu_si512(th + j + 8)));
    }
    for (; j < cnt; j += 8) {
        __mmask8 m = cnt - j >= 8 ? 0xFF : static_cast<__mmask8>((1u << (cnt - j)) - 1);
        __m512i u = _mm512_cvtepu16_epi64(_mm_maskz_loadu_epi16(m, p + j));
        l0 = _mm512_add_epi64(l0, _mm512_mul_epu32(u, _mm512_maskz_loadu_epi64(m, tl + j)));
        h0 = _mm512_add_epi64(h0, _mm512_mul_epu32(u, _mm512_maskz_loadu_epi64(m, th + j)));
    }
    u64 sl = static_cast<u64>(_mm512_reduce_add_epi64(_mm512_add_epi64(l0, l1)));
    u64 sh = static_cast<u64>(_mm512_reduce_add_epi64(_mm512_add_epi64(h0, h1)));
    return static_cast<u128>(sl) + (static_cast<u128>(sh) << 32);
}
/// Returns the raw state of the `n` units at `p`, using AVX-512, with one reduced multiply for each block.
NOINLINE u64 rawAvx512(const u16* p, size_t n) {
    size_t r = n % BLK;
    u64 h = red(block512(p, r, TL + (BLK - r), TH + (BLK - r)));
    for (size_t i = r; i < n; i += BLK) h = red(static_cast<u128>(mulm(h, PW[BLK])) + block512(p + i, BLK, TL, TH));
    return h;
}
#endif
/// Returns the sum of `p[j] * (tl[j] + 2^32 * th[j])` for j below `cnt`, not reduced, using AVX2. `cnt` must be at
/// most `BLK`. The last units, fewer than 8, are taken one at a time.
static INLINE u128 block256(const u16* p, size_t cnt, const u64* tl, const u64* th) {
    __m256i l0 = _mm256_setzero_si256(), h0 = l0, l1 = l0, h1 = l0;
    size_t j = 0;
    for (; j + 8 <= cnt; j += 8) {
        __m256i u0 = _mm256_cvtepu16_epi64(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p + j)));
        __m256i u1 = _mm256_cvtepu16_epi64(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p + j + 4)));
        l0 = _mm256_add_epi64(l0, _mm256_mul_epu32(u0, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(tl + j))));
        h0 = _mm256_add_epi64(h0, _mm256_mul_epu32(u0, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(th + j))));
        l1 = _mm256_add_epi64(l1, _mm256_mul_epu32(u1, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(tl + j + 4))));
        h1 = _mm256_add_epi64(h1, _mm256_mul_epu32(u1, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(th + j + 4))));
    }
    __m256i l = _mm256_add_epi64(l0, l1), h = _mm256_add_epi64(h0, h1);
    alignas(32) u64 lv[4], hv[4];
    _mm256_store_si256(reinterpret_cast<__m256i*>(lv), l);
    _mm256_store_si256(reinterpret_cast<__m256i*>(hv), h);
    u64 sl = lv[0] + lv[1] + lv[2] + lv[3], sh = hv[0] + hv[1] + hv[2] + hv[3];
    for (; j < cnt; ++j) { sl += p[j] * tl[j]; sh += p[j] * th[j]; }
    return static_cast<u128>(sl) + (static_cast<u128>(sh) << 32);
}
/// Returns the raw state of the `n` units at `p`, using AVX2. The target attribute stops the compiler from using
/// AVX-512 here in a build that allows it.
__attribute__((target("no-avx512f"))) NOINLINE u64 rawAvx2(const u16* p, size_t n) {
    size_t r = n % BLK;
    u64 h = red(block256(p, r, TL + (BLK - r), TH + (BLK - r)));
    for (size_t i = r; i < n; i += BLK) h = red(static_cast<u128>(mulm(h, PW[BLK])) + block256(p + i, BLK, TL, TH));
    return h;
}
/// Returns the hash of the `n` units at `p`, from `rawScalar`.
NOINLINE u32 hashScalar(const u16* p, size_t n) { return finish64(rawScalar(p, n), n); }
/// Returns the hash of the `n` units at `p`, from `rawAvx2`.
NOINLINE u32 hashAvx2(const u16* p, size_t n) { return finish64(rawAvx2(p, n), n); }
#ifdef __AVX512F__
/// Returns the hash of the `n` units at `p`, from `rawAvx512`.
NOINLINE u32 hashAvx512(const u16* p, size_t n) { return finish64(rawAvx512(p, n), n); }
#endif

/// Picks B from a fixed seed, at least 2^40 and below P, and computes the tables of powers.
void init() {
    std::mt19937_64 rng(61);
    B = (rng() % (P - (1ull << 40))) + (1ull << 40);
    PW[0] = 1;
    for (size_t k = 1; k <= BLK; ++k) PW[k] = mulm(PW[k - 1], B);
    for (size_t j = 0; j < BLK; ++j) { TL[j] = PW[BLK - 1 - j] & 0xFFFFFFFFu; TH[j] = PW[BLK - 1 - j] >> 32; }
    BP[0] = B;
    for (int k = 1; k < 64; ++k) BP[k] = mulm(BP[k - 1], BP[k - 1]);
}
}  // namespace p61

#ifdef __AVX512F__
// ============================================================================ polynomial mod a prime below 2^52, IFMA
// The same polynomial as in `p61`, modulo the largest prime below 2^52, which suits the 52-bit multiply-add
// instructions of AVX-512 IFMA. They keep the powers of B whole, where `p61` splits them.
namespace p52 {
/// The mask of the low 52 bits.
constexpr u64 M52 = (1ull << 52) - 1;
/// The units in one block of `raw`.
constexpr size_t BLK = 256;
/// The modulus P, which is 2^52 - C, and C. `init` finds them.
u64 P, C;
/// Returns `x` mod P. Bits above the low 52 are folded down by a multiply by C, since 2^52 is C mod P.
static INLINE u64 red(u128 x) {
    while (x >> 52) x = (x & M52) + (x >> 52) * C;
    u64 r = static_cast<u64>(x);
    return r >= P ? r - P : r;
}
/// Returns `a * b` mod P.
static INLINE u64 mulm(u64 a, u64 b) { return red(static_cast<u128>(a) * b); }
/// The point at which the polynomial is evaluated. `init` picks it from a fixed seed.
u64 B;
/// The powers B^k, and the powers B^(2^k). `init` sets them.
u64 PW[BLK + 1], BP[64];
/// The powers that multiply the units of a block: entry j is B^(BLK-1-j). `init` sets them.
alignas(64) u64 T[BLK];
/// Returns the raw state of the `n` units at `p`, computed one unit at a time. `raw` is checked against it.
u64 rawRef(const u16* p, size_t n) {
    u64 h = 0;
    for (size_t i = 0; i < n; ++i) h = red(static_cast<u128>(h) * B + p[i]);
    return h;
}
/// Returns B^`e` mod P, from the table for a small `e` and otherwise with one multiply for each bit set in `e`.
static INLINE u64 powB(u64 e) {
    if (e <= BLK) return PW[e];
    u64 r = 1;
    while (e) { r = mulm(r, BP[__builtin_ctzll(e)]); e &= e - 1; }
    return r;
}
/// Returns the raw state of a String followed by another of `nb` units, from their raw states `a` and `b`.
NOINLINE u64 combine(u64 a, u64 b, size_t nb) { u64 r = mulm(a, powB(nb)) + b; return r >= P ? r - P : r; }
/// Returns the same as `combine`, multiplying by B once for each of the `nb` units.
u64 combineRef(u64 a, u64 b, size_t nb) {
    u64 r = a;
    for (size_t i = 0; i < nb; ++i) r = mulm(r, B);
    r += b;
    return r >= P ? r - P : r;
}
/// Returns the sum of `p[j] * t[j]` for j below `cnt`, not reduced. `cnt` must be at most `BLK`, and each `t[j]` below
/// 2^52. Nothing past the first `cnt` elements is read.
///
/// A product has at most 68 bits. One instruction adds its low 52 bits to one accumulator, and another adds the bits
/// above those to a second.
static INLINE u128 block(const u16* p, size_t cnt, const u64* t) {
    __m512i l0 = _mm512_setzero_si512(), h0 = l0, l1 = l0, h1 = l0;
    size_t j = 0;
    for (; j + 16 <= cnt; j += 16) {
        __m512i u0 = _mm512_cvtepu16_epi64(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + j)));
        __m512i u1 = _mm512_cvtepu16_epi64(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + j + 8)));
        __m512i t0 = _mm512_loadu_si512(t + j), t1 = _mm512_loadu_si512(t + j + 8);
        l0 = _mm512_madd52lo_epu64(l0, u0, t0);
        h0 = _mm512_madd52hi_epu64(h0, u0, t0);
        l1 = _mm512_madd52lo_epu64(l1, u1, t1);
        h1 = _mm512_madd52hi_epu64(h1, u1, t1);
    }
    for (; j < cnt; j += 8) {
        __mmask8 m = cnt - j >= 8 ? 0xFF : static_cast<__mmask8>((1u << (cnt - j)) - 1);
        __m512i u = _mm512_cvtepu16_epi64(_mm_maskz_loadu_epi16(m, p + j));
        __m512i tt = _mm512_maskz_loadu_epi64(m, t + j);
        l0 = _mm512_madd52lo_epu64(l0, u, tt);
        h0 = _mm512_madd52hi_epu64(h0, u, tt);
    }
    u64 sl = static_cast<u64>(_mm512_reduce_add_epi64(_mm512_add_epi64(l0, l1)));
    u64 sh = static_cast<u64>(_mm512_reduce_add_epi64(_mm512_add_epi64(h0, h1)));
    return static_cast<u128>(sl) + (static_cast<u128>(sh) << 52);
}
/// Returns the raw state of the `n` units at `p`.
NOINLINE u64 raw(const u16* p, size_t n) {
    size_t r = n % BLK;
    u64 h = red(block(p, r, T + (BLK - r)));
    for (size_t i = r; i < n; i += BLK) h = red(static_cast<u128>(mulm(h, PW[BLK])) + block(p + i, BLK, T));
    return h;
}
/// Returns the hash of the `n` units at `p`, from `raw`.
NOINLINE u32 hash(const u16* p, size_t n) { return finish64(raw(p, n), n); }

/// Returns `a` to the power `e`, mod `m`.
static u64 powmod(u64 a, u64 e, u64 m) { u64 r = 1; a %= m; while (e) { if (e & 1) r = static_cast<u64>(static_cast<u128>(r) * a % m); a = static_cast<u64>(static_cast<u128>(a) * a % m); e >>= 1; } return r; }
/// Returns whether `n` is prime, by the Miller-Rabin test with fixed bases that are enough for any 64-bit number. `n`
/// must be odd and greater than 37.
static bool prime(u64 n) {
    u64 d = n - 1; int s = 0;
    while (!(d & 1)) { d >>= 1; ++s; }
    for (u64 a : {2ull, 3ull, 5ull, 7ull, 11ull, 13ull, 17ull, 19ull, 23ull, 29ull, 31ull, 37ull}) {
        u64 x = powmod(a, d, n);
        if (x == 1 || x == n - 1) continue;
        bool ok = false;
        for (int i = 1; i < s && !ok; ++i) { x = static_cast<u64>(static_cast<u128>(x) * x % n); ok = x == n - 1; }
        if (!ok) return false;
    }
    return true;
}
/// Finds P, picks B from a fixed seed, at least 2^40 and below P, and computes the tables of powers.
void init() {
    for (C = 1; !prime((1ull << 52) - C); C += 2) {}
    P = (1ull << 52) - C;
    std::mt19937_64 rng(52);
    B = (rng() % (P - (1ull << 40))) + (1ull << 40);
    PW[0] = 1;
    for (size_t k = 1; k <= BLK; ++k) PW[k] = mulm(PW[k - 1], B);
    for (size_t j = 0; j < BLK; ++j) T[j] = PW[BLK - 1 - j];
    BP[0] = B;
    for (int k = 1; k < 64; ++k) BP[k] = mulm(BP[k - 1], BP[k - 1]);
}
}  // namespace p52
#endif

// ============================================================================ read floor
#ifdef __AVX512F__
/// Reads the `n` units at `p` and returns a number made from the xor of their 64-byte blocks. It is not a hash. Its
/// time shows what reading the units alone costs.
NOINLINE u32 readFloor(const u16* p, size_t n) {
    const u8* b = reinterpret_cast<const u8*>(p);
    size_t L = 2 * n, i = 0;
    __m512i a0 = _mm512_setzero_si512(), a1 = a0, a2 = a0, a3 = a0;
    for (; i + 256 <= L; i += 256) {
        a0 = _mm512_xor_si512(a0, _mm512_loadu_si512(b + i));
        a1 = _mm512_xor_si512(a1, _mm512_loadu_si512(b + i + 64));
        a2 = _mm512_xor_si512(a2, _mm512_loadu_si512(b + i + 128));
        a3 = _mm512_xor_si512(a3, _mm512_loadu_si512(b + i + 192));
    }
    for (; i < L; i += 64) a0 = _mm512_xor_si512(a0, _mm512_maskz_loadu_epi8(L - i >= 64 ? ~0ull : (1ull << (L - i)) - 1, b + i));
    a0 = _mm512_ternarylogic_epi64(a0, a1, _mm512_xor_si512(a2, a3), 0x96);
    return nonZero(static_cast<u32>(_mm512_reduce_or_epi64(a0)));
}
#endif
/// Reads the `n` units at `p` with 32-byte loads, and smaller ones for the rest, and returns a number made from the
/// xor of what it read. It is not a hash.
NOINLINE u32 readFloor2(const u16* p, size_t n) {
    const u8* b = reinterpret_cast<const u8*>(p);
    size_t L = 2 * n, i = 0;
    __m256i a0 = _mm256_setzero_si256(), a1 = a0, a2 = a0, a3 = a0;
    for (; i + 128 <= L; i += 128) {
        a0 = _mm256_xor_si256(a0, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + i)));
        a1 = _mm256_xor_si256(a1, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + i + 32)));
        a2 = _mm256_xor_si256(a2, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + i + 64)));
        a3 = _mm256_xor_si256(a3, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + i + 96)));
    }
    for (; i + 32 <= L; i += 32) a0 = _mm256_xor_si256(a0, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + i)));
    u64 t = 0;
    for (; i + 8 <= L; i += 8) { u64 w; memcpy(&w, b + i, 8); t ^= w; }
    for (; i < L; i += 2) { u16 w; memcpy(&w, b + i, 2); t ^= w; }
    a0 = _mm256_xor_si256(_mm256_xor_si256(a0, a1), _mm256_xor_si256(a2, a3));
    __m128i x = _mm_xor_si128(_mm256_castsi256_si128(a0), _mm256_extracti128_si256(a0, 1));
    return nonZero(static_cast<u32>(t ^ static_cast<u64>(_mm_cvtsi128_si64(x)) ^ static_cast<u64>(_mm_extract_epi64(x, 1))));
}

// ============================================================================ harness
/// One way to hash a String, with what is needed to check it. For a method that has no raw state, or whose raw state
/// is not to be checked, the last four members are null.
struct Method {
    /// The name the program prints, and by which the tests choose methods. It must outlive the method.
    const char* name;
    /// Returns the 32-bit hash of a String, given its units and their number.
    u32 (*hash)(const u16*, size_t);
    /// Returns the raw state of a String.
    u64 (*raw)(const u16*, size_t);
    /// Returns the same as `raw`, computed the slow way.
    u64 (*rawRef)(const u16*, size_t);
    /// Returns the raw state of two Strings joined, from the state of the first, that of the second, and the length of
    /// the second.
    u64 (*combine)(u64, u64, size_t);
    /// Returns the same as `combine`, computed the slow way.
    u64 (*combineRef)(u64, u64, size_t);
};
/// The methods compiled into this program, in the order they are printed. `main` fills it before any test runs.
static std::vector<Method> methods;

/// Returns `n` random units: printable ASCII characters if `ascii` is set, and otherwise any units, lone surrogates
/// included.
static std::vector<u16> randomUnits(std::mt19937_64& rng, size_t n, bool ascii) {
    std::vector<u16> v(n);
    for (auto& u : v) u = ascii ? static_cast<u16>(0x20 + rng() % 0x5F) : static_cast<u16>(rng());
    return v;
}

/// The number of checks that have failed.
static int failures = 0;
/// Counts a failure if `cond` is false, and prints the message for each of the first 20. The arguments after `cond`
/// are those of `printf`, and the format must be a string literal, because it is joined to another. They are evaluated
/// only when a message is printed. This is a macro for the sake of that joining.
#define CHECK(cond, ...) do { if (!(cond)) { if (failures++ < 20) { fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); } } } while (0)

/// Checks each method that has a raw state, and the v3 variants, and counts what fails in `failures`.
///
/// The raw states are compared with the reference, at many lengths and alignments, and the v3 variants with v3. Then
/// `combine`, and `combineRef` where the second part is under 2000 units, must give the raw state of a joined String
/// from those of its two parts. Last, a String cut into many pieces must get its own raw state back when the pieces
/// are joined, in each of three orders.
static void testCorrectness() {
    std::mt19937_64 rng(1);
    std::vector<size_t> lens;
    for (size_t n = 0; n <= 1100; ++n) lens.push_back(n);
    for (size_t n : {2047, 2048, 2049, 4095, 4096, 4097, 65535, 65536, 65537, 100003}) lens.push_back(n);
    // One buffer, with `base` aligned to 64 bytes. A String starts `off` units after it, so 0 to 14 bytes past the
    // alignment.
    std::vector<u16> big = randomUnits(rng, 100003 + 64, false);
    u16* base = reinterpret_cast<u16*>((reinterpret_cast<uintptr_t>(big.data()) + 63) & ~uintptr_t(63));
    size_t checks = 0;
    for (size_t n : lens) {
        for (size_t off = 0; off < 8; ++off) {
            if (n > 1100 && off % 3) continue;
            const u16* p = base + off;
#ifdef __AVX512F__
            CHECK(v3::hashMasked(p, n) == v3::hash(p, n), "v3-masked n=%zu off=%zu", n, off);
#endif
            CHECK(v3::hashAvx2Tail(p, n) == v3::hash(p, n), "v3-avx2tail n=%zu off=%zu", n, off);
            for (auto& m : methods) {
                if (!m.raw) continue;
                u64 got = m.raw(p, n), want = m.rawRef(p, n);
                CHECK(got == want, "%s raw n=%zu off=%zu: %llx vs ref %llx", m.name, n, off, (unsigned long long)got, (unsigned long long)want);
                ++checks;
            }
        }
    }
    printf("raw vs bit-by-bit reference: %zu checks (lengths 0-1100 and 10 large ones, unit offsets 0-7)\n", checks);

    // Two parts: every pair of the small sizes, and some of the pairs in which one is over 300.
    size_t ccount = 0;
    std::vector<size_t> sizes;
    for (size_t n = 0; n <= 70; ++n) sizes.push_back(n);
    for (size_t n : {127, 128, 129, 255, 256, 257, 1000, 2048, 4099, 70001}) sizes.push_back(n);
    for (size_t na : sizes) {
        for (size_t nb : sizes) {
            if ((na > 300 || nb > 300) && (na + nb) % 5) continue;
            std::vector<u16> a = randomUnits(rng, na, false), b = randomUnits(rng, nb, false), ab = a;
            ab.insert(ab.end(), b.begin(), b.end());
            for (auto& m : methods) {
                if (!m.raw) continue;
                u64 ra = m.raw(a.data(), na), rb = m.raw(b.data(), nb), rab = m.raw(ab.data(), na + nb);
                u64 c = m.combine(ra, rb, nb);
                CHECK(c == rab, "%s combine na=%zu nb=%zu", m.name, na, nb);
                if (nb < 2000) CHECK(m.combineRef(ra, rb, nb) == rab, "%s combineRef na=%zu nb=%zu", m.name, na, nb);
                ++ccount;
            }
        }
    }
    // Many pieces: one String cut at random points, where a piece may be empty, joined from left to right, from right
    // to left and as a balanced tree.
    size_t pcount = 0;
    std::vector<u16> s = randomUnits(rng, 20000, true);
    for (int trial = 0; trial < 40; ++trial) {
        size_t k = 2 + rng() % 100;
        std::vector<size_t> cuts = {0, s.size()};
        for (size_t i = 0; i + 1 < k; ++i) cuts.push_back(rng() % (s.size() + 1));
        std::sort(cuts.begin(), cuts.end());
        for (auto& m : methods) {
            if (!m.raw) continue;
            std::vector<std::pair<u64, size_t>> pieces;
            for (size_t i = 0; i + 1 < cuts.size(); ++i) pieces.push_back({m.raw(s.data() + cuts[i], cuts[i + 1] - cuts[i]), cuts[i + 1] - cuts[i]});
            u64 want = m.raw(s.data(), s.size());
            u64 left = m.raw(s.data(), 0);
            for (auto& pc : pieces) left = m.combine(left, pc.first, pc.second);
            u64 right = m.raw(s.data(), 0);
            size_t rlen = 0;
            for (size_t i = pieces.size(); i-- > 0;) { right = m.combine(pieces[i].first, right, rlen); rlen += pieces[i].second; }
            std::vector<std::pair<u64, size_t>> lvl = pieces;
            while (lvl.size() > 1) {
                std::vector<std::pair<u64, size_t>> nx;
                for (size_t i = 0; i + 1 < lvl.size(); i += 2) nx.push_back({m.combine(lvl[i].first, lvl[i + 1].first, lvl[i + 1].second), lvl[i].second + lvl[i + 1].second});
                if (lvl.size() % 2) nx.push_back(lvl.back());
                lvl = nx;
            }
            CHECK(left == want && right == want && lvl[0].first == want, "%s pieces trial %d (k=%zu)", m.name, trial, k);
            ++pcount;
        }
    }
    printf("composition: %zu pairs (a, b), %zu many-piece joins (left, right, tree)\n", ccount, pcount);
}

/// Prints the v3 hashes of 20 fixed Strings, for `check-v3.py`, which builds the same Strings and hashes them itself.
static void printV3Vectors() {
    for (size_t n : {1, 5, 8, 9, 31, 32, 33, 100, 2016, 4099}) {
        for (int k = 0; k < 2; ++k) {
            std::vector<u16> v(n);
            for (size_t i = 0; i < n; ++i) v[i] = k == 0 ? static_cast<u16>(0x20 + (i * 7 + n) % 0x5F) : static_cast<u16>(0x4E00 + (i * 13 + n) % 3000);
            printf("v3 %d %zu %u\n", k, n, v3::hash(v.data(), n));
        }
    }
}

/// A named set of keys that are alike in some way.
struct Family { const char* name; std::vector<std::vector<u16>> keys; };
/// Builds the sets of keys that the quality and window tests use, each of about 2^20 keys: a long common prefix with a
/// number after it, decimal numbers, zeros with at most two units set, and random printable ASCII.
static std::vector<Family> buildFamilies() {
    const size_t N = 1u << 20;
    std::vector<Family> fams;
    {
        Family f{"prefix 500 + 6 digits", {}};
        std::vector<u16> pre(500);
        for (size_t i = 0; i < 500; ++i) pre[i] = static_cast<u16>('a' + i % 26);
        for (size_t i = 0; i < N; ++i) {
            auto k = pre;
            char d[16];
            snprintf(d, sizeof d, "%06zu", i);
            for (char* c = d; *c; ++c) k.push_back(static_cast<u16>(*c));
            f.keys.push_back(std::move(k));
        }
        fams.push_back(std::move(f));
    }
    {
        Family f{"String.fromInt 0..2^20", {}};
        for (size_t i = 0; i < N; ++i) {
            char d[16];
            snprintf(d, sizeof d, "%zu", i);
            std::vector<u16> k;
            for (char* c = d; *c; ++c) k.push_back(static_cast<u16>(*c));
            f.keys.push_back(std::move(k));
        }
        fams.push_back(std::move(f));
    }
    {
        Family f{"64 zeros, two units set", {}};
        std::mt19937_64 rng(7);
        for (size_t i = 0; i < N; ++i) {
            std::vector<u16> k(64, 0);
            size_t a = rng() % 64, b = rng() % 64;
            k[a] = static_cast<u16>(1 + rng() % 255);
            k[b] ^= static_cast<u16>(1 + rng() % 255);
            f.keys.push_back(std::move(k));
        }
        // The same key can be drawn twice, and equal keys would count as collisions.
        std::sort(f.keys.begin(), f.keys.end());
        f.keys.erase(std::unique(f.keys.begin(), f.keys.end()), f.keys.end());
        fams.push_back(std::move(f));
    }
    {
        Family f{"random 32 units", {}};
        std::mt19937_64 rng(8);
        for (size_t i = 0; i < N; ++i) f.keys.push_back(randomUnits(rng, 32, true));
        fams.push_back(std::move(f));
    }
    return fams;
}
/// Prints, for each method and set of keys, how many hashes collide and how evenly the low bits are spread.
///
/// The spread is measured on the two lowest groups of 5 bits, which choose the branch at the first two levels of a
/// trie such as eco's SeqDict, its insertion-ordered dictionary. It is a chi-square over the 32 values of a group,
/// with 31 degrees of freedom. The methods in the list below are skipped. In a build without AVX-512 that leaves no
/// poly61 method.
static void testQuality() {
    std::vector<Family> fams = buildFamilies();
    printf("\n## Quality: 32-bit hash collisions (expected for random hashes in brackets) and chi-square of 5-bit groups 0 and 1 (31 dof: 95%% < 45)\n");
    printf("%-26s", "method");
    for (auto& f : fams) printf(" | %-27s", f.name);
    printf("\n");
    for (auto& m : methods) {
        if (!strcmp(m.name, "read-floor") || !strcmp(m.name, "v3-masked") || !strcmp(m.name, "crc32c-1") || !strcmp(m.name, "crc32c-3") || !strcmp(m.name, "crc32c-foldonly") || !strcmp(m.name, "poly61-scalar") || !strcmp(m.name, "poly61-avx2")) continue;
        printf("%-26s", m.name);
        for (auto& f : fams) {
            std::vector<u32> hs;
            hs.reserve(f.keys.size());
            for (auto& k : f.keys) hs.push_back(m.hash(k.data(), k.size()));
            double chi[2];
            for (int g = 0; g < 2; ++g) {
                double cnt[32] = {0};
                for (u32 h : hs) cnt[(h >> (5 * g)) & 31] += 1;
                double e = hs.size() / 32.0, c = 0;
                for (double x : cnt) c += (x - e) * (x - e) / e;
                chi[g] = c;
            }
            std::sort(hs.begin(), hs.end());
            size_t col = 0;
            for (size_t i = 1; i < hs.size(); ++i) col += hs[i] == hs[i - 1];
            double n = static_cast<double>(hs.size());
            printf(" | %5zu [%4.0f] chi %5.0f %5.0f", col, n * (n - 1) / 2 / 4294967296.0, chi[0], chi[1]);
        }
        printf("\n");
    }
}

// ============================================================================ tests against a perfect hash
/// Returns the methods that the slower tests run: v3, one for each composable hash, and the control. The other methods
/// give the same values as one of these, apart from the read floors. A method that is not compiled in is left out. The
/// pointers are valid until `methods` changes.
static std::vector<const Method*> deepMethods() {
    static const char* const names[] = {"v3", "crc32c-fold128", "rabin64-fold128", "poly61-avx2", "poly52-ifma", "control:raw-crc"};
    std::vector<const Method*> r;
    for (const char* nm : names)
        for (auto& m : methods)
            if (!strcmp(m.name, nm)) r.push_back(&m);
    return r;
}

/// Prints how far each of `deepMethods` is from perfect avalanche, where flipping any input bit flips each output bit
/// half the time.
///
/// For S random keys of n units, each of the 16n input bits is flipped in turn. For each cell, which is a pair of an
/// input bit and an output bit, p is the fraction of keys whose output bit flips, and the bias is |2p - 1|. Sampling
/// alone gives a perfect hash some bias. In each of its cells 2p - 1 has a standard deviation of 1/sqrt(S), so over
/// M cells the worst bias is about sqrt(2 ln M / S) and the mean bias about sqrt(2 / (pi S)). The worst and the mean
/// are printed with their ratios to these. A ratio well above 1 is a real bias and not noise.
static void testAvalanche() {
    printf("\n## Avalanche: bias |2p-1| over (input bit, output bit) cells, worst and mean, against a perfect hash's expected values\n");
    printf("%-16s %6s %8s %9s %9s %6s %9s %9s %6s\n", "method", "units", "samples", "worst", "perfect", "ratio", "mean", "perfect", "ratio");
    std::mt19937_64 rng(11);
    for (const Method* m : deepMethods()) {
        for (size_t n : {4, 8, 31, 64, 256}) {
            const size_t bits = 16 * n, S = std::max<size_t>(10000, 60000000 / bits);
            std::vector<u32> cnt(bits * 32, 0);
            std::vector<u16> k(n);
            for (size_t s = 0; s < S; ++s) {
                for (auto& u : k) u = static_cast<u16>(rng());
                const u32 h0 = m->hash(k.data(), n);
                for (size_t i = 0; i < bits; ++i) {
                    k[i >> 4] ^= static_cast<u16>(1u << (i & 15));
                    const u32 d = m->hash(k.data(), n) ^ h0;
                    k[i >> 4] ^= static_cast<u16>(1u << (i & 15));
                    u32* c = &cnt[i * 32];
                    for (int j = 0; j < 32; ++j) c[j] += (d >> j) & 1;
                }
            }
            double worst = 0, sum = 0;
            size_t wi = 0, wj = 0;
            for (size_t i = 0; i < bits; ++i)
                for (size_t j = 0; j < 32; ++j) {
                    const double b = std::fabs(2.0 * cnt[i * 32 + j] / S - 1.0);
                    sum += b;
                    if (b > worst) { worst = b; wi = i; wj = j; }
                }
            const double M = bits * 32.0, sd = 1 / std::sqrt(static_cast<double>(S));
            const double pw = sd * std::sqrt(2 * std::log(M)), pm = sd * std::sqrt(2 / M_PI);
            printf("%-16s %6zu %8zu %8.3f%% %8.3f%% %6.2f %8.4f%% %8.4f%% %6.2f   worst cell: input bit %zu (unit %zu) -> output bit %zu\n",
                   m->name, n, S, 100 * worst, 100 * pw, worst / pw, 100 * sum / M, 100 * pm, (sum / M) / pm, wi, wi / 16, wj);
            fflush(stdout);
        }
    }
}

/// Prints, for each of `deepMethods`, how evenly the hashes of each set of keys are spread over windows of their bits.
///
/// The windows are 5, 8 and 12 bits wide at every offset, and the top 2 bits, which are what is left for a seventh
/// level of a trie that takes 5 bits per level. Each is measured by a chi-square with 2^w - 1 degrees of freedom, for
/// a width of w, given as z = (chi-square - dof) / sqrt(2 dof). For a perfect hash, the worst |z| of these 75 windows
/// is usually between 2 and 3.5.
static void testWindows() {
    std::vector<Family> fams = buildFamilies();
    // The width and the offset of each window.
    std::vector<std::pair<int, int>> wins;
    for (int w : {5, 8, 12})
        for (int o = 0; o + w <= 32; ++o) wins.push_back({w, o});
    wins.push_back({2, 30});
    printf("\n## Every window: worst |z| over %zu windows (w-bit window at offset o shown as w@o), and windows with |z| > 4\n", wins.size());
    printf("%-16s", "method");
    for (auto& f : fams) printf(" | %-26s", f.name);
    printf("\n");
    for (const Method* m : deepMethods()) {
        printf("%-16s", m->name);
        for (auto& f : fams) {
            std::vector<u32> hs;
            hs.reserve(f.keys.size());
            for (auto& k : f.keys) hs.push_back(m->hash(k.data(), k.size()));
            double worst = 0;
            int ww = 0, wo = 0, over = 0;
            std::vector<double> cnt;
            for (auto [w, o] : wins) {
                cnt.assign(size_t(1) << w, 0);
                for (u32 h : hs) cnt[(h >> o) & ((1u << w) - 1)] += 1;
                const double e = static_cast<double>(hs.size()) / cnt.size(), dof = cnt.size() - 1.0;
                double c = 0;
                for (double x : cnt) c += (x - e) * (x - e) / e;
                const double z = (c - dof) / std::sqrt(2 * dof);
                over += std::fabs(z) > 4;
                if (std::fabs(z) > std::fabs(worst)) { worst = z; ww = w; wo = o; }
            }
            char wbuf[16];
            snprintf(wbuf, sizeof wbuf, "%d@%d", ww, wo);
            printf(" | z %6.2f at %-6s >4: %2d", worst, wbuf, over);
        }
        printf("\n");
        fflush(stdout);
    }
}

/// Reads the differences that `lll.py` writes: on each line a name, and then integers. Returns the integers by name,
/// and nothing for a file that cannot be read.
static std::map<std::string, std::vector<int64_t>> readLll(const char* path) {
    std::map<std::string, std::vector<int64_t>> r;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ss(line);
        std::string name;
        ss >> name;
        int64_t v;
        while (ss >> v) r[name].push_back(v);
    }
    return r;
}
/// Flips the bit of `k` that is the coefficient of x^`e`, when the units are read as a GF(2) polynomial. `e` must be
/// less than the number of bits in `k`.
static void flipDegree(std::vector<u16>& k, size_t e) {
    const size_t t = 16 * k.size() - 1 - e;  // the bit counted from the start of the stream
    reinterpret_cast<u8*>(k.data())[t / 8] ^= static_cast<u8>(1u << (t % 8));
}
/// Prints, for each of `deepMethods`, how often two keys that differ in a chosen way have the same hash.
///
/// The first differences are sparse: one bit anywhere in the key, two bits within its first 256, and three within its
/// first 64. A perfect hash collides on about one in 2^32 of these. Then there is one kind of difference for each
/// design, made from its structure and tried on keys that suit it, which should make that design collide on every pair
/// and the others almost never. The control shares the CRC32C one, since its raw state is the same. Those for the poly
/// methods are read from the file at `lllPath`. A `-` is printed for one that the file does not have.
static void testDifferential(const char* lllPath) {
    auto lll = readLll(lllPath);
    std::mt19937_64 rng(13);
    printf("\n## Differentials: collisions / tests (a perfect 32-bit hash: tests / 2^32, i.e. 0 here)\n");
    printf("%-16s %16s %16s %16s %14s %14s %14s %14s %14s\n", "method", "1-bit", "2-bit", "3-bit (64 bits)", "CRC32C P", "Rabin P", "v3 K-block", "poly61 LLL", "poly52 LLL");
    for (const Method* m : deepMethods()) {
        printf("%-16s", m->name);
        // Sparse XOR differences on keys of 8, 32 and 64 units, 16 random keys each.
        size_t col[3] = {0, 0, 0}, tst[3] = {0, 0, 0};
        for (size_t n : {8, 32, 64}) {
            const size_t bits = 16 * n, b2 = std::min<size_t>(bits, 256);
            std::vector<std::vector<u16>> keys;
            std::vector<u32> h0;
            for (int i = 0; i < 16; ++i) { keys.push_back(randomUnits(rng, n, false)); h0.push_back(m->hash(keys.back().data(), n)); }
            auto flip = [](std::vector<u16>& k, size_t i) { k[i >> 4] ^= static_cast<u16>(1u << (i & 15)); };
            for (size_t q = 0; q < keys.size(); ++q) {
                auto& k = keys[q];
                for (size_t a = 0; a < bits; ++a) {
                    flip(k, a);
                    col[0] += m->hash(k.data(), n) == h0[q];
                    ++tst[0];
                    if (a < b2)
                        for (size_t b = a + 1; b < b2; ++b) {
                            flip(k, b);
                            col[1] += m->hash(k.data(), n) == h0[q];
                            ++tst[1];
                            if (b < 64)
                                for (size_t c = b + 1; c < 64; ++c) {
                                    flip(k, c);
                                    col[2] += m->hash(k.data(), n) == h0[q];
                                    ++tst[2];
                                    flip(k, c);
                                }
                            flip(k, b);
                        }
                    flip(k, a);
                }
            }
        }
        for (int i = 0; i < 3; ++i) printf(" %8zu/%-7zu", col[i], tst[i]);
        const int T = 1000;
        // CRC32C: d = P(x) x^s at a random degree s, keys of 64 units (1024 bits).
        {
            int c = 0;
            for (int t = 0; t < T; ++t) {
                auto k = randomUnits(rng, 64, false), k2 = k;
                const size_t sft = rng() % (1024 - 33);
                flipDegree(k2, sft + 32);
                for (int i = 0; i < 32; ++i)
                    if ((crc::POLY >> i) & 1) flipDegree(k2, sft + 31 - i);  // reflected bit i is x^(31-i)
                c += m->hash(k.data(), 64) == m->hash(k2.data(), 64);
            }
            printf(" %8d/%-5d", c, T);
        }
        // Rabin: d = P(x) x^s with its degree-64 P.
        {
            int c = 0;
            for (int t = 0; t < T; ++t) {
                auto k = randomUnits(rng, 64, false), k2 = k;
                const size_t sft = rng() % (1024 - 65);
                flipDegree(k2, sft + 64);
                for (int i = 0; i < 64; ++i)
                    if ((rabin::Pl >> i) & 1) flipDegree(k2, sft + i);
                c += m->hash(k.data(), 64) == m->hash(k2.data(), 64);
            }
            printf(" %8d/%-5d", c, T);
        }
        // v3: the keys have different first blocks, then a block whose four even words equal K, then a common tail.
        // Such a word makes a factor of `mum` zero, so each lane forgets the first block. The hashes are compared with
        // that of one such key.
        {
            int c = 0;
            std::vector<u16> blk(32), tail(40);
            for (int j = 0; j < 4; ++j)
                for (int u = 0; u < 4; ++u) {
                    blk[8 * j + u] = static_cast<u16>(v3::K >> (16 * u));
                    blk[8 * j + 4 + u] = static_cast<u16>(rng());
                }
            for (auto& u : tail) u = static_cast<u16>(rng());
            auto mk = [&]() {
                auto k = randomUnits(rng, 32, false);
                k.insert(k.end(), blk.begin(), blk.end());
                k.insert(k.end(), tail.begin(), tail.end());
                return k;
            };
            auto k0 = mk();
            const u32 h0 = m->hash(k0.data(), k0.size());
            for (int t = 0; t < T; ++t) {
                auto k = mk();
                c += m->hash(k.data(), k.size()) == h0;
            }
            printf(" %8d/%-5d", c, T);
        }
        // Polynomials: a difference d with sum d[j] B^(m-1-j) = 0 mod p, found by lattice reduction, is added at a
        // random place. The units of the key are chosen so that none of them overflows.
        for (const char* nm : {"poly61", "poly52"}) {
            auto it = lll.find(nm);
            if (it == lll.end()) { printf(" %14s", "-"); continue; }
            const auto& d = it->second;
            int64_t D = 0;
            for (auto v : d) D = std::max<int64_t>(D, std::llabs(v));
            int c = 0;
            for (int t = 0; t < T; ++t) {
                std::vector<u16> k(64);
                for (auto& u : k) u = static_cast<u16>(D + rng() % (65536 - 2 * D));
                auto k2 = k;
                const size_t o = rng() % (64 - d.size() + 1);
                for (size_t j = 0; j < d.size(); ++j) k2[o + j] = static_cast<u16>(k2[o + j] + d[j]);
                c += m->hash(k.data(), 64) == m->hash(k2.data(), 64);
            }
            printf(" %8d/%-5d", c, T);
        }
        printf("\n");
        fflush(stdout);
    }
}

/// Returns 0, in a way that makes the compiler and the CPU treat the result as depending on `dep`.
static INLINE u64 opaqueZero(u64 dep) {
    asm volatile("and $0, %0" : "+r"(dep));
    return dep;
}
/// Returns the nanoseconds that one call of `f` takes, as the best of 7 trials. `f` takes a `u64`, which is always 0,
/// and returns one. Each call is given a 0 that depends on the last result, so the calls form a chain and what is
/// measured is latency. `work` is roughly the number of units a call reads, and only sets how many calls a trial
/// makes.
template <class F>
static double timeLatency(F f, size_t work) {
    size_t iters = std::max<size_t>(300, 40000000 / (work + 32));
    double best = 1e30;
    for (int t = 0; t < 7; ++t) {
        u64 dep = 0;
        auto t0 = std::chrono::steady_clock::now();
        for (size_t i = 0; i < iters; ++i) dep = f(opaqueZero(dep));
        auto t1 = std::chrono::steady_clock::now();
        asm volatile("" ::"r"(dep));
        best = std::min(best, std::chrono::duration<double, std::nano>(t1 - t0).count() / iters);
    }
    return best;
}

/// Prints the time of every method: per hash at many lengths, per hash of a String that is not aligned, and as units
/// per nanosecond. Then prints the time per `combine`, at many lengths of the second part, of each method that has one.
static void timeAll() {
    std::mt19937_64 rng(3);
    const size_t MAXN = (1u << 20) + 8;
    std::vector<u16> buf = randomUnits(rng, MAXN + 64, true);
    u16* base = reinterpret_cast<u16*>((reinterpret_cast<uintptr_t>(buf.data()) + 63) & ~uintptr_t(63));
    std::vector<size_t> lens = {1, 3, 4, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129, 255, 256, 257,
                                500, 512, 1000, 1024, 2016, 2048, 2049, 4096, 4099, 16384, 65536, 65539, 1u << 20};
    printf("\n## Time: ns per hash (raw + finish), calls chained, best of 7; String 64-byte aligned\n");
    printf("%8s", "units");
    for (auto& m : methods) printf(" %12s", m.name);
    printf("\n");
    for (size_t n : lens) {
        printf("%8zu", n);
        for (auto& m : methods) {
            auto h = m.hash;
            double ns = timeLatency([&](u64 z) { return static_cast<u64>(h(base + z, n)); }, n);
            printf(" %12.2f", ns);
        }
        printf("\n");
        fflush(stdout);
    }
    printf("\n## Time, String starting 1 unit (2 bytes) past a 64-byte boundary\n");
    for (size_t n : {33, 257, 2016, 65536}) {
        printf("%8zu", n);
        for (auto& m : methods) {
            auto h = m.hash;
            printf(" %12.2f", timeLatency([&](u64 z) { return static_cast<u64>(h(base + 1 + z, n)); }, n));
        }
        printf("\n");
    }
    printf("\n## Units per ns at 2016, 65536 and 2^20 units\n");
    for (size_t n : {2016, 65536, 1048576}) {
        printf("%8zu", n);
        for (auto& m : methods) {
            auto h = m.hash;
            printf(" %12.1f", n / timeLatency([&](u64 z) { return static_cast<u64>(h(base + z, n)); }, n));
        }
        printf("\n");
    }
    printf("\n## combine(raw a, raw b, |b|): ns per call, chained\n%8s", "|b|");
    for (auto& m : methods) if (m.raw) printf(" %12s", m.name);
    printf("\n");
    for (size_t nb : {1, 7, 32, 100, 1000, 2016, 4099, 65536, 1048576}) {
        printf("%8zu", nb);
        for (auto& m : methods) {
            if (!m.raw) continue;
            auto c = m.combine;
            u64 rb = m.raw(base, 50);
            u64 ra = m.raw(base + 100, 70);
            printf(" %12.2f", timeLatency([&](u64 z) { ra = c(ra ^ z, rb, nb); return ra; }, 1));
        }
        printf("\n");
    }
}

/// Computes the constants, lists the methods and runs the mode named by the first argument, as the file comment sets
/// out. The Rabin polynomial is printed first in every mode, and is all that is printed for a name that is not a mode.
/// Returns 1 if a check failed, and otherwise 0.
int main(int argc, char** argv) {
    crc::init();
    rabin::init();
    p61::init();
#ifdef __AVX512F__
    p52::init();
#endif
    methods = {
        {"v3", v3::hash, nullptr, nullptr, nullptr, nullptr},
#ifdef __AVX512F__
        {"v3-masked", v3::hashMasked, nullptr, nullptr, nullptr, nullptr},
#endif
        {"v3-avx2tail", v3::hashAvx2Tail, nullptr, nullptr, nullptr, nullptr},
        {"crc32c-1", crc::hash1, crc::raw1, crc::rawRef, crc::combine, crc::combineRef},
        {"crc32c-3", crc::hash3, crc::raw3, crc::rawRef, crc::combine, crc::combineRef},
        {"crc32c-fold128", crc::hashFold128, crc::rawFold128, crc::rawRef, crc::combine, crc::combineRef},
        {"crc32c-fold256", crc::hashFold256, crc::rawFold256, crc::rawRef, crc::combine, crc::combineRef},
#ifdef __AVX512F__
        {"crc32c-fold", crc::hashFold, crc::rawFold, crc::rawRef, crc::combine, crc::combineRef},
        {"crc32c-foldonly", crc::hashFoldOnly, crc::rawFoldOnly, crc::rawRef, crc::combine, crc::combineRef},
        {"rabin64", rabin::hash, rabin::raw, rabin::rawRef, rabin::combine, rabin::combineRef},
#endif
        {"rabin64-fold128", rabin::hash128, rabin::raw128, rabin::rawRef, rabin::combine, rabin::combineRef},
        {"poly61-scalar", p61::hashScalar, p61::rawScalar, p61::rawRef, p61::combine, p61::combineRef},
        {"poly61-avx2", p61::hashAvx2, p61::rawAvx2, p61::rawRef, p61::combine, p61::combineRef},
#ifdef __AVX512F__
        {"poly61-avx512", p61::hashAvx512, p61::rawAvx512, p61::rawRef, p61::combine, p61::combineRef},
        {"poly52-ifma", p52::hash, p52::raw, p52::rawRef, p52::combine, p52::combineRef},
        {"read-floor", readFloor, nullptr, nullptr, nullptr, nullptr},
#endif
        {"read-floor-avx2", readFloor2, nullptr, nullptr, nullptr, nullptr},
        {"control:raw-crc", crc::hashRawControl, nullptr, nullptr, nullptr, nullptr},
    };
    std::string mode = argc > 1 ? argv[1] : "all";
    printf("rabin64 P = x^64 + %#llx\n", (unsigned long long)rabin::Pl);
    if (mode == "v3vec") { printV3Vectors(); return 0; }
    if (mode == "params") {
        printf("poly61 %llu %llu\n", (unsigned long long)p61::P, (unsigned long long)p61::B);
#ifdef __AVX512F__
        printf("poly52 %llu %llu\n", (unsigned long long)p52::P, (unsigned long long)p52::B);
#endif
        return 0;
    }
    if (mode == "avalanche") { testAvalanche(); return 0; }
    if (mode == "windows") { testWindows(); return 0; }
    if (mode == "diff") { testDifferential(argc > 2 ? argv[2] : "lll.txt"); return 0; }
    if (mode == "all" || mode == "test") testCorrectness();
    if (failures) { printf("FAILURES: %d\n", failures); return 1; }
    if (mode == "all" || mode == "quality") testQuality();
    if (mode == "all" || mode == "time") timeAll();
    return 0;
}
