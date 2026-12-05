#include "StackMap.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#if !defined(_WIN32) && !defined(__APPLE__)
#include <link.h>
#endif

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

// Returns whether the `size` bytes at `data` lie inside a loaded segment of the main executable,
// which stays mapped until the process exits, so that they can be referenced instead of copied.
// Only ELF hosts are asked; elsewhere the answer is no and the caller copies.
bool inMainExecutableImage(const uint8_t* data, size_t size) {
#if !defined(_WIN32) && !defined(__APPLE__)
    struct Query {
        uintptr_t lo, hi;
        bool found;
    } q{reinterpret_cast<uintptr_t>(data), reinterpret_cast<uintptr_t>(data) + size, false};
    dl_iterate_phdr(
        [](struct dl_phdr_info* info, size_t, void* ctx) -> int {
            auto* q = static_cast<Query*>(ctx);
            // The main executable is the first object reported, with an empty name.
            const char* nm = info->dlpi_name;
            if (nm != nullptr && nm[0] != '\0')
                return 1;
            for (int i = 0; i < info->dlpi_phnum; ++i) {
                const auto& ph = info->dlpi_phdr[i];
                if (ph.p_type != PT_LOAD)
                    continue;
                uintptr_t start = info->dlpi_addr + ph.p_vaddr;
                if (q->lo >= start && q->hi <= start + ph.p_memsz) {
                    q->found = true;
                    break;
                }
            }
            return 1;
        },
        &q);
    return q.found;
#else
    (void)data;
    (void)size;
    return false;
#endif
}

// Spreads a return address over the table. Return addresses are distinct and often share their
// low bits' alignment, so they are multiplied by a 64-bit odd constant and the high bits taken.
inline size_t hashAddress(uint64_t a, size_t mask) {
    return static_cast<size_t>((a * 0x9E3779B97F4A7C15ull) >> 20) & mask;
}

} // anonymous namespace

size_t StackMap::slotFor(uint64_t returnAddress) const {
    size_t i = hashAddress(returnAddress, mask_);
    while (keys_[i] != 0 && keys_[i] != returnAddress)
        i = (i + 1) & mask_;
    return i;
}

void StackMap::grow() {
    size_t oldCap = keys_ ? mask_ + 1 : 0;
    size_t newCap = oldCap ? oldCap * 2 : 1024;
    std::unique_ptr<uint64_t[]> oldKeys = std::move(keys_);
    std::unique_ptr<uint32_t[]> oldOffsets = std::move(offsets_);
    keys_ = std::make_unique<uint64_t[]>(newCap); // zeroed: every slot empty
    offsets_ = std::make_unique_for_overwrite<uint32_t[]>(newCap);
    mask_ = newCap - 1;
    for (size_t i = 0; i < oldCap; ++i) {
        if (oldKeys[i] == 0)
            continue;
        size_t j = slotFor(oldKeys[i]);
        keys_[j] = oldKeys[i];
        offsets_[j] = oldOffsets[i];
    }
}

void StackMap::insert(uint64_t returnAddress, uint32_t offset) {
    if (!keys_ || (count_ + 1) * 2 > mask_ + 1)
        grow();
    size_t i = slotFor(returnAddress);
    if (keys_[i] == 0) {
        keys_[i] = returnAddress;
        ++count_;
    }
    offsets_[i] = offset; // A later record with the same address replaces the earlier one.
}

bool StackMap::parse(const uint8_t* data, size_t size, uint64_t loadBase) {
    owned_.reset();
    data_ = nullptr;
    size_ = 0;
    keys_.reset();
    offsets_.reset();
    mask_ = 0;
    count_ = 0;
    numFunctions_ = 0;

    if (size < 16)
        return false;
    // Record offsets are kept in 32 bits.
    assert(size <= UINT32_MAX);

    if (inMainExecutableImage(data, size)) {
        data_ = data;
    } else {
        owned_ = std::make_unique_for_overwrite<uint8_t[]>(size);
        std::memcpy(owned_.get(), data, size);
        data_ = owned_.get();
    }
    size_ = size;

    BinaryReader reader(data_, size);

    // Each blob starts with a v3 header. A JIT may concatenate several blobs.
    bool parsedAny = false;
    std::vector<uint64_t> functionAddress;
    std::vector<uint64_t> functionRecords;
    while (reader.hasRemaining(16)) {
        // Blobs are 8-byte aligned.
        reader.alignTo(8);
        if (!reader.hasRemaining(16))
            break;

        uint8_t version = reader.readU8();
        if (version != 3)
            break;

        reader.skip(1);  // reserved
        reader.skip(2);  // reserved

        uint32_t numFunctions = reader.readU32();
        uint32_t numConstants = reader.readU32();
        uint32_t numRecords = reader.readU32();

        functionAddress.resize(numFunctions);
        functionRecords.resize(numFunctions);
        for (uint32_t i = 0; i < numFunctions; i++) {
            functionAddress[i] = reader.readU64() + loadBase;
            reader.skip(8); // stackSize
            functionRecords[i] = reader.readU64();
        }
        numFunctions_ += numFunctions;

        // The constant pool: nothing in the runtime reads it.
        reader.skip(size_t{8} * numConstants);

        // Records, in function order: each function owns the next `recordCount` records.
        uint32_t funcIdx = 0;
        uint64_t recordsForFunc = 0;
        for (uint32_t i = 0; i < numRecords; i++) {
            while (funcIdx < numFunctions && recordsForFunc >= functionRecords[funcIdx]) {
                recordsForFunc = 0;
                funcIdx++;
            }

            size_t recordStart = reader.position();
            reader.skip(8); // patchPointID
            uint32_t instructionOffset = reader.readU32();
            reader.skip(2); // reserved
            uint16_t numLocations = reader.readU16();
            reader.skip(size_t{12} * numLocations); // v3 locations, 12 bytes each
            reader.alignTo(8);
            reader.skip(2); // padding
            uint16_t numLiveOuts = reader.readU16();
            reader.skip(size_t{4} * numLiveOuts);
            reader.alignTo(8);

            // A record beyond every function entry's count has no function to give it an
            // address, and is dropped.
            if (funcIdx < numFunctions) {
                uint64_t returnAddr = functionAddress[funcIdx] + instructionOffset;
                if (returnAddr != 0) {
                    insert(returnAddr, static_cast<uint32_t>(recordStart));
                    if (returnAddr < addr_lo_) addr_lo_ = returnAddr;
                    if (returnAddr >= addr_hi_) addr_hi_ = returnAddr + 1;
                }
            }
            recordsForFunc++;
        }
        parsedAny = true;
    }

#if ECO_GC_DEBUG
    fprintf(stderr, "[stackmap-summary] %zu records indexed, %zu functions, section %zu bytes (%s)\n",
            count_, numFunctions_, size, owned_ ? "copied" : "in place");
#endif

    return parsedAny;
}

const StackMapRecord* StackMap::findRecord(uint64_t returnAddress) const {
    if (returnAddress < addr_lo_ || returnAddress >= addr_hi_ || count_ == 0)
        return nullptr;
    size_t i = slotFor(returnAddress);
    if (keys_[i] == 0)
        return nullptr;

    // Decode the record into this thread's scratch record; its vector keeps its capacity, so a
    // walk allocates only when a record has more locations than any this thread decoded before.
    thread_local StackMapRecord scratch;
    BinaryReader reader(data_, size_);
    reader.skip(offsets_[i]);
    scratch.patchPointID = reader.readU64();
    scratch.instructionOffset = reader.readU32();
    reader.skip(2); // reserved
    uint16_t numLocations = reader.readU16();
    scratch.locations.resize(numLocations);
    for (uint16_t j = 0; j < numLocations; j++) {
        auto& loc = scratch.locations[j];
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
    return &scratch;
}

// The instance `globalStackMap()` returns.
static StackMap g_stackMap;

StackMap& globalStackMap() {
    return g_stackMap;
}

} // namespace Elm
