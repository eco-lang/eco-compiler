//===- EcoByteCodec.h - Little-endian writer and bounds-checked reader ----===//
//
// eco-run keeps items in a cache on disk that a later run reads back, and a file read back may be cut short or damaged.
// This component is the byte encoding of several of those items. It has a `Writer` that produces the bytes, and a
// `Reader` that decodes them without reading past their end.
//
// The encoding has three rules. An unsigned integer is written with its least significant byte first. A string or an
// array is a 32-bit count followed by its elements. Raw bytes are written as they are, with no count, so whoever reads
// them must know how many there are. The encoding itself records neither the types of the values nor a version, so a
// decoder must read the same sequence of values that the encoder wrote.
//
// Failure in the reader is sticky. Once a value is cut short or out of range, every later read gives zero or an empty
// value, so a decoder may read on and check for failure once, at the end. When the reader builds a string or an array,
// it compares the count with the number of bytes left before it allocates, so a damaged count cannot make it allocate
// more than the input could fill. The encoding has no checksum: a changed byte that still decodes to a possible value
// is not noticed here.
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

/// An encoder that builds up a string of bytes, one value after another.
///
/// A string or array must have fewer than 2^32 elements. Its count is cut to 32 bits without a check, and a longer one
/// would be written with a count that is too small.
///
/// A `Writer` that has been moved from, or whose bytes have been taken with `take`, may only be assigned to or
/// destroyed.
class Writer {
public:
    /// Appends one byte.
    void u8(uint8_t v) { out_ += (char)v; }
    /// Appends `v` as four bytes, least significant first.
    void u32(uint32_t v) {
        for (int k = 0; k < 4; ++k)
            out_ += (char)(v >> (8 * k));
    }
    /// Appends `v` as eight bytes, least significant first.
    void u64(uint64_t v) {
        for (int k = 0; k < 8; ++k)
            out_ += (char)(v >> (8 * k));
    }
    /// Appends the length of `s` in bytes as a 32-bit count, then its bytes.
    void str(llvm::StringRef s) {
        u32((uint32_t)s.size());
        out_.append(s.data(), s.size());
    }
    /// Appends the bytes of `s` with no count, to be read with `Reader::raw` or `Reader::expect`.
    void raw(llvm::StringRef s) { out_.append(s.data(), s.size()); }
    /// Appends a 32-bit count, then each element converted to `uint32_t`, which keeps only its low 32 bits. `T` must be
    /// an integer type.
    template <typename T> void u32s(const std::vector<T> &v) {
        u32((uint32_t)v.size());
        for (T x : v)
            u32((uint32_t)x);
    }
    /// Appends a 32-bit count, then each element as `u64` does.
    void u64s(const std::vector<uint64_t> &v) {
        u32((uint32_t)v.size());
        for (uint64_t x : v)
            u64(x);
    }
    /// Appends a 32-bit count, then each element converted to one byte, which keeps only its low 8 bits. `T` must be an
    /// integer type.
    template <typename T> void u8s(const std::vector<T> &v) {
        u32((uint32_t)v.size());
        for (T x : v)
            u8((uint8_t)x);
    }
    /// Returns the bytes appended so far, moving them out of the writer.
    std::string take() { return std::move(out_); }

private:
    std::string out_;
};

/// A decoder that reads values from the front of a run of bytes, in the order a `Writer` appended them.
///
/// A `Reader` does not own the bytes, which must stay valid and unchanged for as long as it is read from. A copy
/// carries on from the same position independently.
///
/// Reading past the end, or reading a value that is out of range, makes the reader fail. A failed reader stays failed,
/// and every read from it returns zero, false or an empty value. Those are also ordinary values, so a decoder must ask
/// `ok` or `atEnd` to tell them from a failure.
class Reader {
public:
    /// Creates a reader at the start of `bytes`. It keeps a view of them and makes no copy.
    explicit Reader(llvm::StringRef bytes) : b_(bytes) {}

    /// Returns whether no read has failed so far.
    bool ok() const { return ok_; }
    /// Returns whether no read has failed and every byte has been consumed. A decoder that asks this last also rejects
    /// input with bytes left over.
    bool atEnd() const { return ok_ && at_ == b_.size(); }
    /// Makes the reader fail, for a decoder that finds a value it cannot accept.
    void fail() { ok_ = false; }

    /// Consumes `s` if the bytes continue with it. Otherwise fails and consumes nothing.
    void expect(llvm::StringRef s) {
        if (!have(s.size()) || b_.substr(at_, s.size()) != s)
            return fail();
        at_ += s.size();
    }
    /// Reads one byte.
    uint8_t u8() {
        if (!have(1))
            return 0;
        return (uint8_t)b_[at_++];
    }
    /// Reads a number written by `Writer::u32`.
    uint32_t u32() {
        if (!have(4))
            return 0;
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k)
            v |= (uint32_t)(uint8_t)b_[at_ + k] << (8 * k);
        at_ += 4;
        return v;
    }
    /// Reads a number written by `Writer::u64`.
    uint64_t u64() {
        if (!have(8))
            return 0;
        uint64_t v = 0;
        for (int k = 0; k < 8; ++k)
            v |= (uint64_t)(uint8_t)b_[at_ + k] << (8 * k);
        at_ += 8;
        return v;
    }
    /// Reads a boolean written by `Writer::u8` as 1 for true or 0 for false. Any other byte fails and returns false.
    bool flag() {
        const uint8_t v = u8();
        if (v > 1)
            fail();
        return v == 1;
    }
    /// Reads a string written by `Writer::str`, as a copy.
    std::string str() {
        const uint32_t n = u32();
        if (!have(n))
            return {};
        std::string s(b_.substr(at_, n));
        at_ += n;
        return s;
    }
    /// Reads the next `n` bytes as they are, or fails and returns an empty view if fewer are left.
    ///
    /// The view refers to the bytes the reader was created with, and is valid for as long as they are.
    llvm::StringRef raw(size_t n) {
        if (!have(n))
            return {};
        llvm::StringRef s = b_.substr(at_, n);
        at_ += n;
        return s;
    }
    /// Reads the count at the head of an array whose elements the caller then reads, and fails if that many elements of
    /// `width` bytes each could not fit in the bytes left.
    ///
    /// For elements of varying size, `width` is the smallest size one can have. A `width` of 0 turns the check off. The
    /// check is on the encoded size, and the memory a caller allocates for the decoded elements can be larger.
    uint32_t count(size_t width) {
        const uint32_t n = u32();
        if (ok_ && width && (uint64_t)n * width > b_.size() - at_) {
            fail();
            return 0;
        }
        return ok_ ? n : 0;
    }
    /// Reads an array written by `Writer::u32s`.
    std::vector<uint32_t> u32s() {
        std::vector<uint32_t> v(count(4));
        for (uint32_t &x : v)
            x = u32();
        return ok_ ? v : std::vector<uint32_t>();
    }
    /// Reads an array written by `Writer::u64s`.
    std::vector<uint64_t> u64s() {
        std::vector<uint64_t> v(count(8));
        for (uint64_t &x : v)
            x = u64();
        return ok_ ? v : std::vector<uint64_t>();
    }
    /// Reads an array written by `Writer::u8s`.
    std::vector<uint8_t> u8s() {
        std::vector<uint8_t> v(count(1));
        for (uint8_t &x : v)
            x = u8();
        return ok_ ? v : std::vector<uint8_t>();
    }

private:
    /// Returns whether the reader has not failed and at least `n` bytes are left. If fewer are left, the reader fails.
    bool have(size_t n) {
        if (!ok_ || n > b_.size() - at_) {
            ok_ = false;
            return false;
        }
        return true;
    }
    llvm::StringRef b_; ///< All the bytes, borrowed from the caller, who must keep them valid.
    size_t at_ = 0;     ///< The offset of the next byte to read. It never exceeds `b_.size()`.
    bool ok_ = true;
};

} // namespace eco::bytes

#endif // ECO_BYTE_CODEC_H
