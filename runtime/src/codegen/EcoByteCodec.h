//===- EcoByteCodec.h - Little-endian writer and bounds-checked reader ----===//
//
// The byte format of eco-run's program-cache items (plans/eco-run-tiering-12-lazy-cached-startup.md
// A2): unsigned integers little-endian, strings and arrays as a 32-bit count and their elements.
// The reader checks every count against the bytes left before it allocates, and once anything is
// short or out of range it stays failed: every later read returns zero or empty, so a decoder may
// read on and check `ok()` once.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_BYTE_CODEC_H
#define ECO_BYTE_CODEC_H

#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace eco::bytes {

/**
 * Appends values to a string.
 */
class Writer {
public:
    void u8(uint8_t v) { out_ += (char)v; }
    void u32(uint32_t v) {
        for (int k = 0; k < 4; ++k)
            out_ += (char)(v >> (8 * k));
    }
    void u64(uint64_t v) {
        for (int k = 0; k < 8; ++k)
            out_ += (char)(v >> (8 * k));
    }
    void str(llvm::StringRef s) {
        u32((uint32_t)s.size());
        out_.append(s.data(), s.size());
    }
    void raw(llvm::StringRef s) { out_.append(s.data(), s.size()); }
    template <typename T> void u32s(const std::vector<T> &v) {
        u32((uint32_t)v.size());
        for (T x : v)
            u32((uint32_t)x);
    }
    void u64s(const std::vector<uint64_t> &v) {
        u32((uint32_t)v.size());
        for (uint64_t x : v)
            u64(x);
    }
    template <typename T> void u8s(const std::vector<T> &v) {
        u32((uint32_t)v.size());
        for (T x : v)
            u8((uint8_t)x);
    }
    std::string take() { return std::move(out_); }

private:
    std::string out_;
};

/**
 * Reads values from bytes, failing (and staying failed) on any short read or bad count.
 */
class Reader {
public:
    explicit Reader(llvm::StringRef bytes) : b_(bytes) {}

    bool ok() const { return ok_; }
    bool atEnd() const { return ok_ && at_ == b_.size(); }
    void fail() { ok_ = false; }

    // Consumes `s` if the bytes continue with it; fails otherwise.
    void expect(llvm::StringRef s) {
        if (!have(s.size()) || b_.substr(at_, s.size()) != s)
            return fail();
        at_ += s.size();
    }
    uint8_t u8() {
        if (!have(1))
            return 0;
        return (uint8_t)b_[at_++];
    }
    uint32_t u32() {
        if (!have(4))
            return 0;
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k)
            v |= (uint32_t)(uint8_t)b_[at_ + k] << (8 * k);
        at_ += 4;
        return v;
    }
    uint64_t u64() {
        if (!have(8))
            return 0;
        uint64_t v = 0;
        for (int k = 0; k < 8; ++k)
            v |= (uint64_t)(uint8_t)b_[at_ + k] << (8 * k);
        at_ += 8;
        return v;
    }
    // A boolean byte: 0 or 1, anything else fails.
    bool flag() {
        const uint8_t v = u8();
        if (v > 1)
            fail();
        return v == 1;
    }
    std::string str() {
        const uint32_t n = u32();
        if (!have(n))
            return {};
        std::string s(b_.substr(at_, n));
        at_ += n;
        return s;
    }
    // The next `n` bytes as they are (empty on a short read).
    llvm::StringRef raw(size_t n) {
        if (!have(n))
            return {};
        llvm::StringRef s = b_.substr(at_, n);
        at_ += n;
        return s;
    }
    // A count of elements of `width` bytes each, checked against the bytes left.
    uint32_t count(size_t width) {
        const uint32_t n = u32();
        if (ok_ && width && (uint64_t)n * width > b_.size() - at_) {
            fail();
            return 0;
        }
        return ok_ ? n : 0;
    }
    std::vector<uint32_t> u32s() {
        std::vector<uint32_t> v(count(4));
        for (uint32_t &x : v)
            x = u32();
        return ok_ ? v : std::vector<uint32_t>();
    }
    std::vector<uint64_t> u64s() {
        std::vector<uint64_t> v(count(8));
        for (uint64_t &x : v)
            x = u64();
        return ok_ ? v : std::vector<uint64_t>();
    }
    std::vector<uint8_t> u8s() {
        std::vector<uint8_t> v(count(1));
        for (uint8_t &x : v)
            x = u8();
        return ok_ ? v : std::vector<uint8_t>();
    }

private:
    bool have(size_t n) {
        if (!ok_ || n > b_.size() - at_) {
            ok_ = false;
            return false;
        }
        return true;
    }
    llvm::StringRef b_;
    size_t at_ = 0;
    bool ok_ = true;
};

} // namespace eco::bytes

#endif // ECO_BYTE_CODEC_H
