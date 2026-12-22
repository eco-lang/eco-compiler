//===- Hash.cpp - Native string hashing ----------------------------------===//

#include "Hash.hpp"

#include "allocator/StringOps.hpp"

#include <cstdio>
#include <vector>

#if defined(__linux__)
#include <unistd.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

namespace Eco {
namespace Kernel {
namespace Hash {

namespace {

/// The modulus of the narrow hash, 2^26. It must equal the Elm side's
/// `Monomorphized.hashBase`.
constexpr int64_t kBase = 67108864;

/// Returns one step of the narrow hash: `(h * 33 + (x mod 2^26) + 7) mod 2^26`.
///
/// With 0 <= h < 2^26 (and `x`, a code unit, non-negative) every
/// intermediate is below 2^32, far inside i64, and the result stays in
/// [0, 2^26).
inline int64_t mix(int64_t h, int64_t x) {
    return (h * 33 + (x % kBase) + 7) % kBase;
}

} // namespace

int64_t stringWithSeed(void* str, int64_t seed) {
    // Reduced like Elm's `modBy`, never negative: C++ `%` keeps the sign of a
    // negative seed, which would start (and keep) the hash below zero.
    int64_t h = ((seed % kBase) + kBase) % kBase;
    if (!str) {
        return h;
    }

    if (Elm::StringOps::isUtf8(str)) {
        // A UTF-8 form holds only ASCII, so each byte is one code unit.
        auto pr = Elm::StringOps::utf8Bytes(str);
        const Elm::u8* p = pr.first;
        for (Elm::u32 i = 0; i < pr.second; ++i) {
            h = mix(h, static_cast<int64_t>(p[i]));
        }
        return h;
    }

    // Every other form is read a unit at a time through charAt, which does
    // not allocate; on a rope each call descends from the root.
    const Elm::i64 n = Elm::StringOps::length(str);
    for (Elm::i64 i = 0; i < n; ++i) {
        h = mix(h, static_cast<int64_t>(Elm::StringOps::charAt(str, i)));
    }
    return h;
}

int64_t string64(void* str, int64_t seed) {
    // Unsigned throughout because signed overflow is undefined; the final
    // conversion to int64_t keeps the bit pattern.
    uint64_t h = 1469598103934665603ULL ^ static_cast<uint64_t>(seed);

    auto step = [&h](uint64_t c) {
        h ^= c;
        h *= 1099511628211ULL;
    };

    if (!str) {
        return static_cast<int64_t>(h);
    }

    if (Elm::StringOps::isUtf8(str)) {
        auto pr = Elm::StringOps::utf8Bytes(str);
        const Elm::u8* p = pr.first;
        for (Elm::u32 i = 0; i < pr.second; ++i) {
            step(p[i]);
        }
        return static_cast<int64_t>(h);
    }

    const Elm::i64 n = Elm::StringOps::length(str);
    for (Elm::i64 i = 0; i < n; ++i) {
        step(Elm::StringOps::charAt(str, i));
    }
    return static_cast<int64_t>(h);
}

namespace {

inline uint32_t rotl32(uint32_t x, int r) {
    return (x << r) | (x >> (32 - r));
}

inline uint32_t fmix32(uint32_t h) {
    h ^= h >> 16;
    h *= 0x85ebca6bU;
    h ^= h >> 13;
    h *= 0xc2b2ae35U;
    h ^= h >> 16;
    return h;
}

inline uint32_t load32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

// The path of the running executable, or "" when the platform cannot say.
std::string executablePath() {
#if defined(__linux__)
    std::vector<char> buf(4096);
    ssize_t n = ::readlink("/proc/self/exe", buf.data(), buf.size() - 1);
    if (n <= 0) {
        return std::string();
    }
    return std::string(buf.data(), static_cast<size_t>(n));
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buf(size + 1);
    if (_NSGetExecutablePath(buf.data(), &size) != 0) {
        return std::string();
    }
    return std::string(buf.data());
#elif defined(_WIN32)
    std::vector<char> buf(32768);
    DWORD n = GetModuleFileNameA(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0 || n >= buf.size()) {
        return std::string();
    }
    return std::string(buf.data(), n);
#else
    return std::string();
#endif
}

} // namespace

void bytes128Hex(const uint8_t* data, uint64_t len, char out[32]) {
    const uint32_t c1 = 0x239b961bU, c2 = 0xab0e9789U, c3 = 0x38b34ae5U, c4 = 0xa1e38b93U;
    uint32_t h1 = 0, h2 = 0, h3 = 0, h4 = 0;
    const uint64_t nblocks = len / 16;
    for (uint64_t i = 0; i < nblocks; ++i) {
        const uint8_t* b = data + i * 16;
        uint32_t k1 = load32(b), k2 = load32(b + 4), k3 = load32(b + 8), k4 = load32(b + 12);
        k1 *= c1; k1 = rotl32(k1, 15); k1 *= c2; h1 ^= k1;
        h1 = rotl32(h1, 19); h1 += h2; h1 = h1 * 5 + 0x561ccd1bU;
        k2 *= c2; k2 = rotl32(k2, 16); k2 *= c3; h2 ^= k2;
        h2 = rotl32(h2, 17); h2 += h3; h2 = h2 * 5 + 0x0bcaa747U;
        k3 *= c3; k3 = rotl32(k3, 17); k3 *= c4; h3 ^= k3;
        h3 = rotl32(h3, 15); h3 += h4; h3 = h3 * 5 + 0x96cd1c35U;
        k4 *= c4; k4 = rotl32(k4, 18); k4 *= c1; h4 ^= k4;
        h4 = rotl32(h4, 13); h4 += h1; h4 = h4 * 5 + 0x32ac3b17U;
    }
    const uint8_t* tail = data + nblocks * 16;
    uint32_t k1 = 0, k2 = 0, k3 = 0, k4 = 0;
    switch (len & 15) {
    case 15: k4 ^= static_cast<uint32_t>(tail[14]) << 16; [[fallthrough]];
    case 14: k4 ^= static_cast<uint32_t>(tail[13]) << 8; [[fallthrough]];
    case 13: k4 ^= static_cast<uint32_t>(tail[12]);
        k4 *= c4; k4 = rotl32(k4, 18); k4 *= c1; h4 ^= k4; [[fallthrough]];
    case 12: k3 ^= static_cast<uint32_t>(tail[11]) << 24; [[fallthrough]];
    case 11: k3 ^= static_cast<uint32_t>(tail[10]) << 16; [[fallthrough]];
    case 10: k3 ^= static_cast<uint32_t>(tail[9]) << 8; [[fallthrough]];
    case 9: k3 ^= static_cast<uint32_t>(tail[8]);
        k3 *= c3; k3 = rotl32(k3, 17); k3 *= c4; h3 ^= k3; [[fallthrough]];
    case 8: k2 ^= static_cast<uint32_t>(tail[7]) << 24; [[fallthrough]];
    case 7: k2 ^= static_cast<uint32_t>(tail[6]) << 16; [[fallthrough]];
    case 6: k2 ^= static_cast<uint32_t>(tail[5]) << 8; [[fallthrough]];
    case 5: k2 ^= static_cast<uint32_t>(tail[4]);
        k2 *= c2; k2 = rotl32(k2, 16); k2 *= c3; h2 ^= k2; [[fallthrough]];
    case 4: k1 ^= static_cast<uint32_t>(tail[3]) << 24; [[fallthrough]];
    case 3: k1 ^= static_cast<uint32_t>(tail[2]) << 16; [[fallthrough]];
    case 2: k1 ^= static_cast<uint32_t>(tail[1]) << 8; [[fallthrough]];
    case 1: k1 ^= static_cast<uint32_t>(tail[0]);
        k1 *= c1; k1 = rotl32(k1, 15); k1 *= c2; h1 ^= k1;
    }
    const uint32_t l = static_cast<uint32_t>(len);
    h1 ^= l; h2 ^= l; h3 ^= l; h4 ^= l;
    h1 += h2; h1 += h3; h1 += h4;
    h2 += h1; h3 += h1; h4 += h1;
    h1 = fmix32(h1); h2 = fmix32(h2); h3 = fmix32(h3); h4 = fmix32(h4);
    h1 += h2; h1 += h3; h1 += h4;
    h2 += h1; h3 += h1; h4 += h1;
    static const char hx[] = "0123456789abcdef";
    const uint32_t lanes[4] = {h1, h2, h3, h4};
    for (int lane = 0; lane < 4; ++lane) {
        for (int d = 0; d < 8; ++d) {
            out[lane * 8 + d] = hx[(lanes[lane] >> (28 - 4 * d)) & 15];
        }
    }
}

const std::string& executableHashHex() {
    static const std::string id = [] {
        std::string path = executablePath();
        if (path.empty()) {
            return std::string();
        }
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) {
            return std::string();
        }
        std::vector<uint8_t> bytes;
        uint8_t chunk[1 << 16];
        size_t n;
        while ((n = std::fread(chunk, 1, sizeof chunk, f)) > 0) {
            bytes.insert(bytes.end(), chunk, chunk + n);
        }
        bool failed = std::ferror(f) != 0;
        std::fclose(f);
        if (failed) {
            return std::string();
        }
        char out[32];
        bytes128Hex(bytes.data(), bytes.size(), out);
        return std::string(out, 32);
    }();
    return id;
}

} // namespace Hash
} // namespace Kernel
} // namespace Eco
