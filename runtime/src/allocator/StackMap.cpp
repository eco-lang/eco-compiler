#include "StackMap.hpp"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <mutex>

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

// Mixes a 64-bit return address for indexing the open-addressing table (SplitMix64 finalizer).
inline uint64_t hashAddr(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

// Grows `ix.slots` so that `n` records fit in it at most half full. The slots already filled are
// moved directly, not through `insertRecord`, so `records`, `lo` and `hi` do not change.
void reserveFor(StackMapIndex& ix, size_t n) {
    if (n * 2 <= ix.slots.size())
        return;
    size_t cap = 1024;
    while (cap < n * 2)
        cap *= 2;
    std::vector<StackMapIndex::Slot> grown(cap);
    const size_t mask = cap - 1;
    for (const StackMapIndex::Slot& slot : ix.slots) {
        if (slot.offset == StackMapIndex::kEmpty)
            continue;
        size_t pos = static_cast<size_t>(hashAddr(slot.returnAddr)) & mask;
        while (grown[pos].offset != StackMapIndex::kEmpty)
            pos = (pos + 1) & mask;
        grown[pos] = slot;
    }
    ix.slots.swap(grown);
}

// Records that the record at byte `offset` has return address `ra`. A later record with the same
// return address replaces the earlier one, as the eager parser did. The caller has reserved room.
void insertRecord(StackMapIndex& ix, uint64_t ra, uint64_t offset) {
    const size_t mask = ix.slots.size() - 1;
    size_t pos = static_cast<size_t>(hashAddr(ra)) & mask;
    while (ix.slots[pos].offset != StackMapIndex::kEmpty) {
        if (ix.slots[pos].returnAddr == ra) {
            ix.slots[pos].offset = offset;
            return;
        }
        pos = (pos + 1) & mask;
    }
    ix.slots[pos].returnAddr = ra;
    ix.slots[pos].offset = offset;
    ++ix.records;
    if (ra < ix.lo)
        ix.lo = ra;
    if (ra >= ix.hi)
        ix.hi = ra + 1;
}

} // anonymous namespace

// The index of the current section, built once. A parse makes a new one, because a `std::once_flag`
// cannot be reset.
struct StackMap::Lazy {
    std::atomic<bool> ready{false};  // Stored true, with release, only once `index` is complete.
    std::once_flag once;
    StackMapIndex index;
};

StackMap::StackMap() = default;
StackMap::~StackMap() = default;

void StackMap::reset(uint64_t loadBase) {
    owned_.clear();
    owned_.shrink_to_fit();
    data_ = nullptr;
    size_ = 0;
    load_base_ = loadBase;
    lazy_.reset();
}

bool StackMap::parse(const uint8_t* data, size_t size, uint64_t loadBase) {
    reset(loadBase);
    if (!data || size < 16 || data[0] != 3)
        return false;
    owned_.assign(data, data + size);
    data_ = owned_.data();
    size_ = size;
    lazy_ = std::make_unique<Lazy>();
    return true;
}

bool StackMap::parseInPlace(const uint8_t* data, size_t size, uint64_t loadBase) {
    reset(loadBase);
    if (!data || size < 16 || data[0] != 3)
        return false;
    data_ = data;
    size_ = size;
    lazy_ = std::make_unique<Lazy>();
    return true;
}

void StackMap::buildIndex(StackMapIndex& ix) const {
    // Start from empty: `call_once` runs this again after an exception (`std::bad_alloc` from the
    // table), and on glibc a child forked while another thread was in here runs it again in its own
    // `call_once`. Either way the earlier attempt may have left a partial index.
    ix = StackMapIndex{};
    BinaryReader reader(data_, size_);

    // A blob's function entries, kept while its records are read: record -> function is blob-local.
    struct Function {
        uint64_t address;      // The start address in the blob plus `load_base_`.
        uint64_t recordCount;  // How many consecutive records, after the previous entries', it owns.
    };
    std::vector<Function> functions;

    while (reader.hasRemaining(16)) {
        // Blobs are 8-byte aligned within the section; absorb padding between blobs.
        reader.alignTo(8);
        if (!reader.hasRemaining(16))
            break;

        uint8_t version = reader.readU8();
        // Not a v3 header here => trailing zero padding at the end of the section (or an
        // unsupported version); stop.
        if (version != 3)
            break;

        reader.skip(1); // reserved
        reader.skip(2); // reserved

        uint32_t numFunctions = reader.readU32();
        uint32_t numConstants = reader.readU32();
        uint32_t numRecords = reader.readU32();

        // An upper bound: duplicates and dropped records leave the table emptier.
        reserveFor(ix, ix.records + numRecords);

        functions.resize(numFunctions);
        for (uint32_t i = 0; i < numFunctions; i++) {
            functions[i].address = reader.readU64() + load_base_;
            reader.skip(8); // stackSize
            functions[i].recordCount = reader.readU64();
        }
        ix.functions += numFunctions;

        // The constant pool: nothing reads it (a `ConstantIndex` location is never a GC root).
        reader.skip(static_cast<size_t>(numConstants) * 8);

        // Each function entry owns the next `recordCount` records, in order. Entries with no
        // records are skipped by the inner loop.
        uint32_t funcIdx = 0;
        uint64_t recordsForFunc = 0;

        for (uint32_t i = 0; i < numRecords; i++) {
            while (funcIdx < numFunctions && recordsForFunc >= functions[funcIdx].recordCount) {
                recordsForFunc = 0;
                funcIdx++;
            }

            const size_t recordOffset = reader.position();
            reader.skip(8); // patchPointID
            uint32_t instructionOffset = reader.readU32();
            reader.skip(2); // reserved
            uint16_t numLocations = reader.readU16();

            // Location entries are 12 bytes each in v3; then padding to 8 bytes.
            reader.skip(static_cast<size_t>(numLocations) * 12);
            reader.alignTo(8);

            // Live-outs, 4 bytes each, after a 2-byte padding and their count; then padding to 8.
            reader.skip(2);
            uint16_t numLiveOuts = reader.readU16();
            reader.skip(static_cast<size_t>(numLiveOuts) * 4);
            reader.alignTo(8);

            // A record beyond every function entry's count has no function to give it an address,
            // and is dropped.
            if (funcIdx < numFunctions) {
                const uint64_t returnAddr = functions[funcIdx].address + instructionOffset;
                insertRecord(ix, returnAddr, recordOffset);
#if ECO_GC_DEBUG
                static size_t debugCount = 0;
                if (debugCount < 20) {
                    const StackMapRecordRef rec(data_ + recordOffset);
                    fprintf(stderr, "[stackmap-parse] record %u: func=0x%lx instOff=%u -> key=0x%lx numLocs=%u\n",
                            i, (unsigned long)functions[funcIdx].address, rec.instructionOffset(),
                            (unsigned long)returnAddr, (unsigned)rec.numLocations());
                    for (uint16_t j = 0; j < rec.numLocations() && j < 16; j++) {
                        const StackMapLocation loc = rec.location(j);
                        const char* kindName = loc.kind == 1 ? "Register" :
                                               loc.kind == 2 ? "Direct" :
                                               loc.kind == 3 ? "Indirect" :
                                               loc.kind == 4 ? "Constant" :
                                               loc.kind == 5 ? "ConstIdx" : "???";
                        fprintf(stderr, "[stackmap-parse]   loc[%u] %s reg=%u off=%d size=%u\n",
                                (unsigned)j, kindName, (unsigned)loc.dwarfRegNum,
                                (int)loc.offset, (unsigned)loc.sizeInBytes);
                    }
                    debugCount++;
                }
#endif
            }

            recordsForFunc++;
        }
    }

#if ECO_GC_DEBUG
    // Printed when the index is built, at the first stack walk (or at startup in debug builds, whose
    // `initStackMapFromSelf` calls `hasRecords()`).
    {
        size_t totalLocs = 0, nRegister = 0, nDirect = 0, nIndirect = 0, nConst = 0, nConstIdx = 0, nOther = 0;
        size_t zeroLocRecords = 0;
        for (const StackMapIndex::Slot& slot : ix.slots) {
            if (slot.offset == StackMapIndex::kEmpty)
                continue;
            const StackMapRecordRef rec(data_ + slot.offset);
            if (rec.numLocations() == 0)
                zeroLocRecords++;
            for (const StackMapLocation loc : rec.locations()) {
                totalLocs++;
                // Cast to integer so `default` remains reachable for values read from the binary that
                // fall outside the enum.
                switch (static_cast<unsigned>(loc.kind)) {
                    case StackMapLocation::Register:      nRegister++; break;
                    case StackMapLocation::Direct:        nDirect++; break;
                    case StackMapLocation::Indirect:      nIndirect++; break;
                    case StackMapLocation::Constant:      nConst++; break;
                    case StackMapLocation::ConstantIndex: nConstIdx++; break;
                    default:                              nOther++; break;
                }
            }
        }
        fprintf(stderr,
                "[stackmap-summary] %zu records (%zu with 0 locs), %zu total locations\n"
                "  Register=%zu Direct=%zu Indirect=%zu Constant=%zu ConstIndex=%zu Other=%zu\n",
                ix.records, zeroLocRecords, totalLocs,
                nRegister, nDirect, nIndirect, nConst, nConstIdx, nOther);
    }
#endif
}

StackMapLookup StackMap::lookup() const {
    StackMapLookup l;
    if (!lazy_)
        return l;
    Lazy& lz = *lazy_;
    // The fast path, taken by every walk but the first: one acquire load, which pairs with the release
    // store below so that a thread that reads true sees the whole index. `std::call_once` alone is not
    // a single load on libstdc++ (it sets two thread-locals and calls pthread_once even when done).
    if (!lz.ready.load(std::memory_order_acquire)) {
        // Threads that arrive together wait here until one of them has built the index.
        std::call_once(lz.once, [this, &lz] {
            buildIndex(lz.index);
            lz.ready.store(true, std::memory_order_release);
        });
    }
    l.index_ = &lz.index;
    l.data_ = data_;
    return l;
}

size_t StackMap::numRecords() const {
    StackMapLookup l = lookup();
    return l.index_ ? l.index_->records : 0;
}

size_t StackMap::numFunctions() const {
    StackMapLookup l = lookup();
    return l.index_ ? l.index_->functions : 0;
}

StackMapRecordRef StackMapLookup::find(uint64_t returnAddress) const {
    // An empty index has lo > hi, so this also rejects every address when there are no records.
    if (!index_ || returnAddress < index_->lo || returnAddress >= index_->hi)
        return {};
    const std::vector<StackMapIndex::Slot>& slots = index_->slots;
    const size_t mask = slots.size() - 1;
    size_t pos = static_cast<size_t>(hashAddr(returnAddress)) & mask;
    while (slots[pos].offset != StackMapIndex::kEmpty) {
        if (slots[pos].returnAddr == returnAddress)
            return StackMapRecordRef(data_ + slots[pos].offset);
        pos = (pos + 1) & mask;
    }
    return {};
}

// The instance `globalStackMap()` returns.
static StackMap g_stackMap;

StackMap& globalStackMap() {
    return g_stackMap;
}

} // namespace Elm
