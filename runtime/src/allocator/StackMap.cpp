#include "StackMap.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

namespace Elm {

//===----------------------------------------------------------------------===//
// Binary reader helper
//===----------------------------------------------------------------------===//

namespace {

// A cursor that reads fixed-width integers, in host byte order, from a byte buffer it does not own.
// The buffer must outlive the reader. Each read checks its bounds only by `assert`; with assertions
// off, reading past the end is undefined.
class BinaryReader {
public:
    // Creates a reader positioned at the start of the `size` bytes at `data`.
    BinaryReader(const uint8_t* data, size_t size)
        : data_(data), size_(size), pos_(0) {}

    // Returns whether `n` more bytes can be read.
    bool hasRemaining(size_t n) const { return pos_ + n <= size_; }

    // Reads one byte and advances past it.
    uint8_t readU8() {
        assert(hasRemaining(1));
        return data_[pos_++];
    }

    // Reads a 16-bit unsigned integer and advances past it.
    uint16_t readU16() {
        assert(hasRemaining(2));
        uint16_t val;
        std::memcpy(&val, data_ + pos_, 2);
        pos_ += 2;
        return val;
    }

    // Reads a 32-bit unsigned integer and advances past it.
    uint32_t readU32() {
        assert(hasRemaining(4));
        uint32_t val;
        std::memcpy(&val, data_ + pos_, 4);
        pos_ += 4;
        return val;
    }

    // Reads a 32-bit signed integer and advances past it.
    int32_t readI32() {
        assert(hasRemaining(4));
        int32_t val;
        std::memcpy(&val, data_ + pos_, 4);
        pos_ += 4;
        return val;
    }

    // Reads a 64-bit unsigned integer and advances past it.
    uint64_t readU64() {
        assert(hasRemaining(8));
        uint64_t val;
        std::memcpy(&val, data_ + pos_, 8);
        pos_ += 8;
        return val;
    }

    // Advances past `n` bytes.
    void skip(size_t n) {
        assert(hasRemaining(n));
        pos_ += n;
    }

    // Advances to the next multiple of `alignment` bytes from the start, unless already at one. It
    // does not check bounds.
    void alignTo(size_t alignment) {
        size_t rem = pos_ % alignment;
        if (rem != 0)
            pos_ += alignment - rem;
    }

    // Returns the number of bytes read or skipped so far.
    size_t position() const { return pos_; }

private:
    const uint8_t* data_;
    size_t size_;
    size_t pos_;
};

} // anonymous namespace

//===----------------------------------------------------------------------===//
// StackMap parsing (LLVM Stack Map format v3)
//
// Header:
//   uint8  version (3)
//   uint8  reserved
//   uint16 reserved
//   uint32 numFunctions
//   uint32 numConstants
//   uint32 numRecords
//
// Function entries (numFunctions):
//   uint64 address
//   uint64 stackSize
//   uint64 recordCount
//
// Constants (numConstants):
//   uint64 value
//
// Records (numRecords):
//   uint64 patchPointID
//   uint32 instructionOffset
//   uint16 reserved
//   uint16 numLocations
//   Location entries (numLocations, 12 bytes each in v3):
//     uint16 kind (byte 0 is kind, byte 1 reserved)
//     uint16 sizeInBytes
//     uint16 dwarfRegNum
//     uint16 reserved
//     int32  offset/smallConstant
//   padding (align to 8)
//   uint16 padding
//   uint16 numLiveOuts
//   LiveOut entries (numLiveOuts):
//     uint16 dwarfRegNum
//     uint8  reserved
//     uint8  sizeInBytes
//   padding (align to 8)
//===----------------------------------------------------------------------===//

namespace {

// Mixes a 64-bit return address for open-addressing table indexing (SplitMix64 finalizer).
inline uint64_t hashAddr(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

// Decodes one v3 stack map record starting at `offset` in `data` into `out`.
void decodeRecordAt(const uint8_t* data, size_t size, size_t offset, StackMapRecord& out) {
    BinaryReader reader(data + offset, size - offset);
    out.patchPointID = reader.readU64();
    out.instructionOffset = reader.readU32();
    reader.skip(2); // reserved
    uint16_t numLocations = reader.readU16();

    out.locations.resize(numLocations);
    for (uint16_t j = 0; j < numLocations; j++) {
        auto& loc = out.locations[j];
        // v3 location format (12 bytes):
        //   [0:1]  uint16_t kind (byte 0 is kind, byte 1 reserved)
        //   [2:3]  uint16_t sizeInBytes
        //   [4:5]  uint16_t dwarfRegNum
        //   [6:7]  uint16_t reserved
        //   [8:11] int32_t  offset/smallConstant
        uint16_t kindField = reader.readU16();
        loc.kind = static_cast<StackMapLocation::Kind>(kindField & 0xFF);
        loc.sizeInBytes = reader.readU16();
        loc.dwarfRegNum = static_cast<uint16_t>(reader.readU32());
        loc.offset = reader.readI32();
    }
}

} // anonymous namespace

bool StackMap::parse(const uint8_t* data, size_t size, uint64_t loadBase) {
    owned_data_.clear();
    raw_data_ = nullptr;
    raw_size_ = 0;
    load_base_ = loadBase;
    indexed_ = false;
    num_functions_ = 0;
    num_records_ = 0;
    index_.clear();
    addr_lo_ = ~static_cast<uint64_t>(0);
    addr_hi_ = 0;

    if (!data || size < 16 || data[0] != 3)
        return false;

    owned_data_.assign(data, data + size);
    raw_data_ = owned_data_.data();
    raw_size_ = size;
    return true;
}

bool StackMap::parseInPlace(const uint8_t* data, size_t size, uint64_t loadBase) {
    owned_data_.clear();
    raw_data_ = nullptr;
    raw_size_ = 0;
    load_base_ = loadBase;
    indexed_ = false;
    num_functions_ = 0;
    num_records_ = 0;
    index_.clear();
    addr_lo_ = ~static_cast<uint64_t>(0);
    addr_hi_ = 0;

    if (!data || size < 16 || data[0] != 3)
        return false;

    raw_data_ = data;
    raw_size_ = size;
    return true;
}

void StackMap::insertIndex(uint64_t returnAddr, uint32_t offset) const {
    if (index_.empty() || (num_records_ + 1) * 2 > index_.size()) {
        size_t newCap = index_.empty() ? 1024 : index_.size() * 2;
        std::vector<IndexSlot> newTable(newCap);
        const size_t mask = newCap - 1;
        for (const auto& slot : index_) {
            if (slot.offset == kEmptyOffset)
                continue;
            size_t pos = static_cast<size_t>(hashAddr(slot.return_addr)) & mask;
            while (newTable[pos].offset != kEmptyOffset)
                pos = (pos + 1) & mask;
            newTable[pos] = slot;
        }
        index_.swap(newTable);
    }

    const size_t mask = index_.size() - 1;
    size_t pos = static_cast<size_t>(hashAddr(returnAddr)) & mask;
    while (index_[pos].offset != kEmptyOffset) {
        if (index_[pos].return_addr == returnAddr) {
            // Later duplicate wins, matching the eager implementation.
            index_[pos].offset = offset;
            return;
        }
        pos = (pos + 1) & mask;
    }
    index_[pos].return_addr = returnAddr;
    index_[pos].offset = offset;
    num_records_++;
}

void StackMap::ensureIndexed() const {
    if (indexed_)
        return;
    indexed_ = true;

    if (!raw_data_ || raw_size_ < 16)
        return;

    BinaryReader reader(raw_data_, raw_size_);
    std::vector<StackMapFunction> functions;

    while (reader.hasRemaining(16)) {
        // Blobs are 8-byte aligned within the section; absorb padding between blobs.
        reader.alignTo(8);
        if (!reader.hasRemaining(16))
            break;

        uint8_t version = reader.readU8();
        // Not a v3 header here => trailing zero padding at the end of the section; stop.
        if (version != 3)
            break;

        reader.skip(1); // reserved
        reader.skip(2); // reserved

        uint32_t numFunctions = reader.readU32();
        uint32_t numConstants = reader.readU32();
        uint32_t numRecords = reader.readU32();

        // Pre-size the open-addressing table on the first blob to avoid repeated rehashes.
        if (index_.empty() && numRecords > 0) {
            size_t cap = 1024;
            while (cap < static_cast<size_t>(numRecords) * 2)
                cap *= 2;
            index_.assign(cap, IndexSlot{});
        }

        functions.resize(numFunctions);
        for (uint32_t i = 0; i < numFunctions; i++) {
            functions[i].address = reader.readU64() + load_base_;
            functions[i].stackSize = reader.readU64();
            functions[i].recordCount = reader.readU64();
        }
        num_functions_ += numFunctions;

        // Skip constant pool entries (8 bytes each).
        reader.skip(static_cast<size_t>(numConstants) * 8);

        // Each function entry owns the next `recordCount` records, in order.
        uint32_t funcIdx = 0;
        uint32_t recordsForFunc = 0;

        for (uint32_t i = 0; i < numRecords; i++) {
            while (funcIdx < numFunctions &&
                   recordsForFunc >= functions[funcIdx].recordCount) {
                recordsForFunc = 0;
                funcIdx++;
            }

            const size_t recordOffset = reader.position();
            reader.skip(8); // patchPointID
            uint32_t instructionOffset = reader.readU32();
            reader.skip(2); // reserved
            uint16_t numLocations = reader.readU16();

            // Skip location entries (12 bytes each in v3), then align to 8 bytes.
            reader.skip(static_cast<size_t>(numLocations) * 12);
            reader.alignTo(8);

            // Skip live-outs (4 bytes each), then align to 8 bytes.
            reader.skip(2); // padding
            uint16_t numLiveOuts = reader.readU16();
            reader.skip(static_cast<size_t>(numLiveOuts) * 4);
            reader.alignTo(8);

            // A record beyond every function entry's count has no function to give it an address.
            if (funcIdx < numFunctions && recordOffset < kEmptyOffset) {
                uint64_t returnAddr = functions[funcIdx].address + instructionOffset;
                insertIndex(returnAddr, static_cast<uint32_t>(recordOffset));
                if (returnAddr < addr_lo_)
                    addr_lo_ = returnAddr;
                if (returnAddr >= addr_hi_)
                    addr_hi_ = returnAddr + 1;
            }

            recordsForFunc++;
        }
    }
}

bool StackMap::hasRecords() const {
    ensureIndexed();
    return num_records_ != 0;
}

size_t StackMap::numRecords() const {
    ensureIndexed();
    return num_records_;
}

size_t StackMap::numFunctions() const {
    ensureIndexed();
    return num_functions_;
}

const StackMapRecord* StackMap::findRecord(uint64_t returnAddress) const {
    ensureIndexed();
    if (returnAddress < addr_lo_ || returnAddress >= addr_hi_ || index_.empty())
        return nullptr;

    const size_t mask = index_.size() - 1;
    size_t pos = static_cast<size_t>(hashAddr(returnAddress)) & mask;
    while (index_[pos].offset != kEmptyOffset) {
        if (index_[pos].return_addr == returnAddress) {
            thread_local StackMapRecord scratch;
            decodeRecordAt(raw_data_, raw_size_, index_[pos].offset, scratch);
            return &scratch;
        }
        pos = (pos + 1) & mask;
    }
    return nullptr;
}

// The instance `globalStackMap()` returns.
static StackMap g_stackMap;

StackMap& globalStackMap() {
    return g_stackMap;
}

} // namespace Elm
