//===- Hash.cpp - Hashes of Strings and of bytes, and the build's identity ===//

#include "Hash.hpp"

#include "allocator/StringOps.hpp"
#include "platform/BuildIdNote.hpp"

#include <cstdio>
#include <filesystem>
#include <system_error>
#include <vector>

#if defined(__linux__) || defined(__APPLE__)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

namespace Eco {
namespace Kernel {
namespace Hash {

namespace {

/// The modulus of the narrow hash, 2^26: two numbers below it pack into 52 bits, which a JS double holds exactly. The
/// JavaScript and JVM twins of this file have the same number written out, and must keep it equal.
constexpr int64_t kBase = 67108864;

/// Returns the narrow hash's state after the code unit `x`, given the state `h` before it.
///
/// `h` must be in [0, 2^26) and `x` must not be negative. The result is then in [0, 2^26) too, and no intermediate
/// value overflows.
inline int64_t mix(int64_t h, int64_t x) {
    return (h * 33 + (x % kBase) + 7) % kBase;
}

} // namespace

int64_t stringWithSeed(void* str, int64_t seed) {
    // Reduced as Elm's `modBy` does, because C++ `%` keeps the sign of a negative seed, and the hash could then be
    // negative.
    int64_t h = ((seed % kBase) + kBase) % kBase;
    if (!str) {
        return h;
    }

    if (Elm::StringOps::isUtf8(str)) {
        // A String kept as UTF-8 holds only ASCII, so each byte is one code unit.
        auto pr = Elm::StringOps::utf8Bytes(str);
        const Elm::u8* p = pr.first;
        for (Elm::u32 i = 0; i < pr.second; ++i) {
            h = mix(h, static_cast<int64_t>(p[i]));
        }
        return h;
    }

    // `charAt` does not allocate, unlike flattening the String first. On a rope, which is a String held as a tree of
    // pieces, each call goes down from the root again.
    const Elm::i64 n = Elm::StringOps::length(str);
    for (Elm::i64 i = 0; i < n; ++i) {
        h = mix(h, static_cast<int64_t>(Elm::StringOps::charAt(str, i)));
    }
    return h;
}

int64_t string64(void* str, int64_t seed) {
    // Unsigned because the multiplication is meant to wrap, and signed overflow is undefined.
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

/// Returns `x` rotated left by `r` bits. `r` must be from 1 to 31, since 0 or 32 would shift by 32, which is undefined.
inline uint32_t rotl32(uint32_t x, int r) {
    return (x << r) | (x >> (32 - r));
}

/// Returns `h` after MurmurHash3's 32-bit finalizer.
inline uint32_t fmix32(uint32_t h) {
    h ^= h >> 16;
    h *= 0x85ebca6bU;
    h ^= h >> 13;
    h *= 0xc2b2ae35U;
    h ^= h >> 16;
    return h;
}

/// Returns the 4 bytes at `p` as a little-endian number, on a host of either byte order. `p` need not be aligned.
inline uint32_t load32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

/// Returns the path of the running executable, or the empty string if the system does not give one or this platform is
/// not Linux, macOS or Windows.
///
/// On Linux at most 4095 bytes are returned, so a longer path does not come back whole. If the file has been deleted,
/// the path is one that normally names no file.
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
    // The last 1 to 15 bytes, if any. The cases fall through from the last byte to the first, and each lane is mixed in
    // at its own lowest byte.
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
    // Only the low 32 bits of the length are mixed in, as in the JavaScript twin.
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

std::string fileHashHex(const std::string& path) {
    char out[32];
#if defined(__linux__) || defined(__APPLE__)
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return std::string();
    }
    struct stat st;
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return std::string();
    }
    const size_t size = static_cast<size_t>(st.st_size);
    if (size == 0) {
        // `mmap` refuses a length of 0.
        ::close(fd);
        bytes128Hex(nullptr, 0, out);
        return std::string(out, 32);
    }
    void* map = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (map == MAP_FAILED) {
        return std::string();
    }
    bytes128Hex(static_cast<const uint8_t*>(map), size, out);
    ::munmap(map, size);
#else
    std::error_code error;
    const uintmax_t size = std::filesystem::file_size(path, error);
    if (error) {
        return std::string();
    }
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        return std::string();
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    const size_t n = std::fread(bytes.data(), 1, bytes.size(), f);
    std::fclose(f);
    if (n != bytes.size()) {
        return std::string();
    }
    bytes128Hex(bytes.data(), bytes.size(), out);
#endif
    return std::string(out, 32);
}

const std::string& executableHashHex() {
    static const std::string id = [] {
        std::string build_id = eco::platform::mainProgramBuildId();
        if (!build_id.empty()) {
            return build_id;
        }
        const std::string path = executablePath();
        return path.empty() ? std::string() : fileHashHex(path);
    }();
    return id;
}

} // namespace Hash
} // namespace Kernel
} // namespace Eco
