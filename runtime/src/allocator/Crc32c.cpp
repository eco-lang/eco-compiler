//===- Crc32c.cpp - CRC32C over String units, with composition --------------===//
//
// A CRC is arithmetic on polynomials whose coefficients are single bits. Adding two is xor, and results are kept as
// remainders modulo the CRC's polynomial P. Appending n bits to a message multiplies its state by x^n and adds the
// contribution of the new bits. So a state can be moved past n bits by one multiplication by x^n, which is how the
// states of separate pieces are joined. The second piece's state already contains `kEmpty` moved past that piece, so
// `kEmpty` is xored into the first state before the move, and the two cancel.
//
// Polynomials are "reflected" here: bit i of a 32-bit word is the coefficient of x^(31-i), so 1 is `1 << 31` and x is
// `1 << 30`.
//
// The stream is the run of units as little-endian byte pairs, and a stream byte is one byte of it, so n units are 2n
// stream bytes however they are stored.
//
// The hardware implementation chooses a method by length:
//   - From 128 stream bytes it folds. Four 16-byte accumulators are each multiplied forward past 64 stream bytes and
//     xored with the data found there, so a step takes in 64. The accumulators are then folded into one, and the
//     whole 16-byte chunks that remain are folded into it one at a time. The crc32 instruction reduces the result to
//     a state.
//   - From 96 it runs three interleaved crc32 computations over blocks of 32 and joins them by multiplication.
//   - Below that, and for what the other two leave over, it runs one crc32 computation.
//
//===----------------------------------------------------------------------===//

#include "Crc32c.hpp"

#include <cstring>

#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__))
/// Defined when the hardware implementation is compiled. That needs the `target` attribute and the `<cpuid.h>` of GCC
/// and Clang.
#define ECO_CRC32C_X86 1
#include <cpuid.h>
#include <immintrin.h>
#endif

namespace Elm::crc32c {
namespace {

/// The CRC32C polynomial P, reflected, without its x^32 term.
constexpr uint32_t kPoly = 0x82F63B78u;
/// The polynomial 1, reflected.
constexpr uint32_t kOne = 1u << 31;
/// The polynomial x, reflected.
constexpr uint32_t kX = 1u << 30;

/// Returns `a` * `b` mod P.
uint32_t mulmod(uint32_t a, uint32_t b) {
    if (a == 0) return 0;
    uint32_t m = kOne, r = 0;
    for (;;) {
        if (a & m) {
            r ^= b;
            if ((a & (m - 1)) == 0) break;
        }
        m >>= 1;
        b = (b & 1) ? (b >> 1) ^ kPoly : b >> 1;
    }
    return r;
}

/// Returns x^`e` mod P.
uint32_t powx(uint64_t e) {
    uint32_t r = kOne, base = kX;
    while (e) {
        if (e & 1) r = mulmod(r, base);
        base = mulmod(base, base);
        e >>= 1;
    }
    return r;
}

/// Returns the 8 stream bytes of the four one-byte units in `bytes`: each byte widened to 16 bits, the lowest byte
/// becoming the lowest 16 bits.
inline uint64_t widen4(uint32_t bytes) {
    uint64_t v = bytes;
    v = (v | (v << 16)) & 0x0000FFFF0000FFFFull;
    v = (v | (v << 8)) & 0x00FF00FF00FF00FFull;
    return v;
}

/// The tables of the portable implementation.
struct Portable {
    /// `t[k][b]` is the state that byte `b` followed by `k` zero bytes gives, starting from 0. With all eight, 8 bytes
    /// can be looked up separately and their states xored.
    uint32_t t[8][256];
    uint32_t x2k[64]; ///< `x2k[k]` is x^(2^k) mod P.
    /// Computes the tables.
    Portable() {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (kPoly & (0u - (c & 1)));
            t[0][i] = c;
        }
        for (uint32_t i = 0; i < 256; ++i)
            for (int k = 1; k < 8; ++k) t[k][i] = (t[k - 1][i] >> 8) ^ t[0][t[k - 1][i] & 0xFF];
        x2k[0] = kX;
        for (int k = 1; k < 64; ++k) x2k[k] = mulmod(x2k[k - 1], x2k[k - 1]);
    }
};
/// Returns the tables, computing them on the first call. The reference stays valid for the life of the process.
const Portable& portable() {
    static const Portable p;
    return p;
}

/// Returns the state `c` carried over the 8 stream bytes in `w`, the first in its lowest bits.
inline uint32_t step8(const Portable& P, uint32_t c, uint64_t w) {
    w ^= c;
    return P.t[7][w & 0xFF] ^ P.t[6][(w >> 8) & 0xFF] ^ P.t[5][(w >> 16) & 0xFF] ^
           P.t[4][(w >> 24) & 0xFF] ^ P.t[3][(w >> 32) & 0xFF] ^ P.t[2][(w >> 40) & 0xFF] ^
           P.t[1][(w >> 48) & 0xFF] ^ P.t[0][w >> 56];
}
/// Returns the state `c` carried over the stream byte `b`.
inline uint32_t step1(const Portable& P, uint32_t c, uint8_t b) { return P.t[0][(c ^ b) & 0xFF] ^ (c >> 8); }

#ifdef ECO_CRC32C_X86

/// Lets one function use the SSE4.2 and PCLMULQDQ instructions, whatever CPU the file is compiled for. A function
/// marked with it may run only after `hw` has returned a non-null pointer.
#define ECO_HW __attribute__((target("sse4.2,pclmul")))

/// The constants of the hardware implementation, and whether this CPU can run it.
///
/// Two of its operations bring in a power of x that the constants cancel. `M(a, b)` gives a * b * x^33, so a factor v
/// is stored as hat(v) = v * x^-33, and `M(c, hat(v))` is c * v. Folding a 16-byte chunk forward by D bits multiplies
/// each half by a factor, and that multiplication brings in x^33 too. The first 8 bytes stand 64 bits ahead of the last
/// 8, so the powers wanted are x^(D+64) and x^D, and the factors stored are x^(D+31) and x^(D-33).
struct Hw {
    bool ok = false; ///< False when the CPU lacks the instructions. The other members then hold no constants.
    uint32_t hatPow[64];      ///< `hatPow[k]` is hat(x^(2^k)).
    /// hat(x^512) and hat(x^256), which move a state past 64 and 32 stream bytes when three computations are joined.
    uint32_t k3a = 0, k3b = 0;
    /// The two factors, first half then second, for folding forward by 512 and by 128 bits.
    uint64_t f512[2] = {0, 0}, f128[2] = {0, 0};
};

/// Checks the CPU for SSE4.2 and PCLMULQDQ and computes the constants. When either is missing, returns an `Hw` whose
/// `ok` is false.
Hw makeHw() {
    Hw h;
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (!__get_cpuid(1, &a, &b, &c, &d)) return h;
    if (!(c & bit_SSE4_2) || !(c & bit_PCLMUL)) return h;
    const uint32_t xinv = (kPoly << 1) | 1u; // x^-1, because x * xinv = P + 1, which is 1 mod P
    uint32_t xneg33 = kOne;
    for (int i = 0; i < 33; ++i) xneg33 = mulmod(xneg33, xinv);
    auto hat = [&](uint32_t v) { return mulmod(v, xneg33); };
    for (int k = 0; k < 64; ++k) h.hatPow[k] = hat(powx(1ull << k));
    h.k3a = hat(powx(512));
    h.k3b = hat(powx(256));
    h.f512[0] = powx(512 + 31);
    h.f512[1] = powx(512 - 33);
    h.f128[0] = powx(128 + 31);
    h.f128[1] = powx(128 - 33);
    h.ok = true;
    return h;
}
/// Returns the constants of the hardware implementation, or null when this CPU cannot run it. The CPU is checked on the
/// first call only. The pointer stays valid for the life of the process.
const Hw* hw() {
    static const Hw h = makeHw();
    return h.ok ? &h : nullptr;
}

/// Returns `a` * `b` * x^33 mod P. The carry-less multiplication of two reflected words adds a factor of x, and the
/// crc32 instruction, which does the reduction, adds x^32.
ECO_HW inline uint32_t M(uint32_t a, uint32_t b) {
    const __m128i r = _mm_clmulepi64_si128(_mm_cvtsi32_si128(static_cast<int>(a)),
                                           _mm_cvtsi32_si128(static_cast<int>(b)), 0);
    return static_cast<uint32_t>(_mm_crc32_u64(0, static_cast<uint64_t>(_mm_cvtsi128_si64(r))));
}

/// Returns `c` * x^`bits` mod P: the state `c` moved past `bits` zero bits.
ECO_HW uint32_t shiftHw(const Hw& h, uint32_t c, uint64_t bits) {
    if (!bits) return c;
    uint32_t k = h.hatPow[__builtin_ctzll(bits)];
    bits &= bits - 1;
    while (bits) {
        k = M(k, h.hatPow[__builtin_ctzll(bits)]);
        bits &= bits - 1;
    }
    return M(c, k);
}

/// The stream of a run of UTF-16 units, which is the run's memory as it stands. It refers to the run, which must
/// outlive it. Offsets are in stream bytes.
struct Units16 {
    /// The first byte of the run, which this does not own. It must not be null unless the run is empty.
    const uint8_t* b;
    /// Returns the 8 stream bytes from offset `o`.
    ECO_HW uint64_t ld8(size_t o) const {
        uint64_t w;
        std::memcpy(&w, b + o, 8);
        return w;
    }
    /// Returns the 16 stream bytes from offset `o`.
    ECO_HW __m128i ld16(size_t o) const { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + o)); }
    /// Returns the state `c` carried over the stream bytes from offset `o` up to `L`. There must be fewer than 8, and
    /// an even number.
    ECO_HW uint64_t tail(uint64_t c, size_t o, size_t L) const {
        if (L - o >= 4) {
            uint32_t w;
            std::memcpy(&w, b + o, 4);
            c = _mm_crc32_u32(static_cast<uint32_t>(c), w);
            o += 4;
        }
        if (L - o >= 2) {
            uint16_t w;
            std::memcpy(&w, b + o, 2);
            c = _mm_crc32_u16(static_cast<uint32_t>(c), w);
        }
        return c;
    }
};

/// The stream of a run of units stored one byte each. Byte i of the run gives stream bytes 2i, which is its value, and
/// 2i + 1, which is 0. It refers to the run, which must outlive it. Offsets are in stream bytes and must be even.
struct Units8 {
    /// The first byte of the run, which this does not own. It must not be null unless the run is empty.
    const uint8_t* b;
    /// Returns the 8 stream bytes from offset `o`.
    ECO_HW uint64_t ld8(size_t o) const {
        uint32_t w;
        std::memcpy(&w, b + o / 2, 4);
        return widen4(w);
    }
    /// Returns the 16 stream bytes from offset `o`.
    ECO_HW __m128i ld16(size_t o) const {
        return _mm_cvtepu8_epi16(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(b + o / 2)));
    }
    /// Returns the state `c` carried over the stream bytes from offset `o` up to `L`.
    ECO_HW uint64_t tail(uint64_t c, size_t o, size_t L) const {
        for (; o < L; o += 2) c = _mm_crc32_u16(static_cast<uint32_t>(c), b[o / 2]);
        return c;
    }
};

/// Returns a chunk that can stand for both `a` and `data`, where `data` is the chunk found by moving forward from `a`
/// by the distance the factors `k` are made for. It is equal mod P to `a` moved to that place, xored with `data`.
ECO_HW inline __m128i fold(__m128i a, __m128i k, __m128i data) {
    return _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(a, k, 0x00), _mm_clmulepi64_si128(a, k, 0x11)), data);
}

/// Returns the state `state` carried over the first `L` stream bytes of `s`, using the hardware instructions.
///
/// `S` is `Units16` or `Units8`. `L` must be even, and the run must hold that many stream bytes.
template <class S>
ECO_HW uint32_t runHw(const Hw& h, const S& s, uint32_t state, size_t L) {
    uint64_t c;
    size_t o;
    if (L >= 128) {
        // Starting from `state` is the same as starting from 0 with `state` xored into the first four stream bytes.
        const size_t N = L & ~size_t(15);
        const __m128i k512 = _mm_set_epi64x(static_cast<long long>(h.f512[1]), static_cast<long long>(h.f512[0]));
        const __m128i k128 = _mm_set_epi64x(static_cast<long long>(h.f128[1]), static_cast<long long>(h.f128[0]));
        __m128i x0 = _mm_xor_si128(s.ld16(0), _mm_cvtsi32_si128(static_cast<int>(state)));
        __m128i x1 = s.ld16(16), x2 = s.ld16(32), x3 = s.ld16(48);
        size_t pos = 64;
        for (; pos + 64 <= N; pos += 64) {
            x0 = fold(x0, k512, s.ld16(pos));
            x1 = fold(x1, k512, s.ld16(pos + 16));
            x2 = fold(x2, k512, s.ld16(pos + 32));
            x3 = fold(x3, k512, s.ld16(pos + 48));
        }
        x1 = fold(x0, k128, x1);
        x2 = fold(x1, k128, x2);
        x0 = fold(x2, k128, x3);
        for (; pos + 16 <= N; pos += 16) x0 = fold(x0, k128, s.ld16(pos));
        c = _mm_crc32_u64(0, static_cast<uint64_t>(_mm_cvtsi128_si64(x0)));
        c = _mm_crc32_u64(c, static_cast<uint64_t>(_mm_extract_epi64(x0, 1)));
        o = N;
    } else {
        // The three states are joined as c * x^512 ^ c1 * x^256 ^ c2.
        c = state;
        o = 0;
        while (L - o >= 96) {
            uint64_t c1 = 0, c2 = 0;
            for (size_t i = 0; i < 32; i += 8) {
                c = _mm_crc32_u64(c, s.ld8(o + i));
                c1 = _mm_crc32_u64(c1, s.ld8(o + 32 + i));
                c2 = _mm_crc32_u64(c2, s.ld8(o + 64 + i));
            }
            c = M(static_cast<uint32_t>(c), h.k3a) ^ M(static_cast<uint32_t>(c1), h.k3b) ^ c2;
            o += 96;
        }
    }
    for (; o + 8 <= L; o += 8) c = _mm_crc32_u64(c, s.ld8(o));
    return static_cast<uint32_t>(s.tail(c, o, L));
}

#endif // ECO_CRC32C_X86

} // namespace

uint32_t update16Portable(uint32_t c, const uint16_t* units, size_t n) {
    const Portable& P = portable();
    const uint8_t* p = reinterpret_cast<const uint8_t*>(units); // little-endian hosts only
    size_t L = 2 * n;
    for (; L >= 8; p += 8, L -= 8) {
        uint64_t w;
        std::memcpy(&w, p, 8);
        c = step8(P, c, w);
    }
    for (; L; --L) c = step1(P, c, *p++);
    return c;
}

uint32_t update8Portable(uint32_t c, const uint8_t* bytes, size_t n) {
    const Portable& P = portable();
    for (; n >= 4; bytes += 4, n -= 4) {
        uint32_t w;
        std::memcpy(&w, bytes, 4);
        c = step8(P, c, widen4(w));
    }
    for (; n; --n) c = step1(P, step1(P, c, *bytes++), 0);
    return c;
}

uint32_t combinePortable(uint32_t a, uint32_t b, uint64_t nb) {
    const Portable& P = portable();
    uint32_t r = a ^ kEmpty;
    uint64_t bits = 16 * nb;
    for (int k = 0; bits; ++k, bits >>= 1)
        if (bits & 1) r = mulmod(r, P.x2k[k]);
    return r ^ b;
}

uint32_t update16(uint32_t state, const uint16_t* units, size_t n) {
    if (n == 0) return state;
#ifdef ECO_CRC32C_X86
    if (const Hw* h = hw()) return runHw(*h, Units16{reinterpret_cast<const uint8_t*>(units)}, state, 2 * n);
#endif
    return update16Portable(state, units, n);
}

uint32_t update8(uint32_t state, const uint8_t* bytes, size_t n) {
    if (n == 0) return state;
#ifdef ECO_CRC32C_X86
    if (const Hw* h = hw()) return runHw(*h, Units8{bytes}, state, 2 * n);
#endif
    return update8Portable(state, bytes, n);
}

uint32_t combine(uint32_t a, uint32_t b, uint64_t nb) {
#ifdef ECO_CRC32C_X86
    if (const Hw* h = hw()) return shiftHw(*h, a ^ kEmpty, 16 * nb) ^ b;
#endif
    return combinePortable(a, b, nb);
}

bool hardware() {
#ifdef ECO_CRC32C_X86
    return hw() != nullptr;
#else
    return false;
#endif
}

} // namespace Elm::crc32c
