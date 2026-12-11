#ifndef ECO_STACKMAP_H
#define ECO_STACKMAP_H

// A collector that moves objects has to find every GC pointer held in a stack frame of compiled
// code, and only the compiler knows where those are. LLVM records them. At each statepoint, a call
// site at which a collection may happen, it writes a stack map record listing where each value
// live across the call is kept, and it emits the records in a `__LLVM_StackMaps` section in the
// LLVM stack map format, version 3. This component indexes such a section so that a stack walk can
// query it.
//
// A record is found by its return address: the function's start address plus the record's
// instruction offset. The table relies on LLVM placing a statepoint's offset just after the call,
// so that this sum is the address the called function returns to, which is what a walker knows
// about each frame.
//
// One section may hold several blobs one after another, each with its own v3 header. Nothing is
// read when a section is handed over: `StackMap::parse` copies the bytes and
// `StackMap::parseInPlace` only records where they are. The first `StackMap::lookup` indexes every
// blob, mapping each return address to where its record lies in the section, so a program that
// never collects never reads its stack maps. A lookup returns a `StackMapRecordRef`, a view of the
// record where it lies; records are never decoded into memory of their own
// (plans/lazy-stackmap-index.md, HEAP_098).
//
// Most frames a walk visits belong to code with no records. `StackMapLookup::find` therefore first
// compares an address with the lowest and highest return addresses indexed, and rejects one outside
// that span without a hash lookup.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace Elm {

/**
 * One location in a stack map record: where one value live at the statepoint is kept.
 */
struct StackMapLocation {
    /**
     * How a location finds its value.
     *
     * The numbers are those of the LLVM stack map format and are read from the binary, so they must
     * not be renumbered. The byte read is cast without checking it, so a `kind` may hold a value
     * outside this set.
     */
    enum Kind : uint8_t {
        Register = 1,     // The value is in register `dwarfRegNum`.
        Direct = 2,       // The value is the contents of register `dwarfRegNum` plus `offset`.
        Indirect = 3,     // The value is in memory at the contents of register `dwarfRegNum` plus `offset`.
        Constant = 4,     // The value is `offset` itself.
        ConstantIndex = 5 // The value is in the constant pool, at the index held in `offset`.
    };

    Kind kind;
    // A DWARF register number. The format stores 16 bits, then a reserved 16-bit field that is discarded.
    uint16_t dwarfRegNum;
    int32_t offset;        // See `Kind` for what it means for each kind.
    uint32_t sizeInBytes;
};

/**
 * The stack map record of one statepoint, the locations of the values live across it, read where it
 * lies in the section: nothing is decoded or copied until a field is asked for, and then only that
 * field. A default-constructed ref is null.
 *
 * Valid until the next `parse` or `parseInPlace` of the map it came from, or the map's destruction.
 *
 * A v3 record: patchPointID (u64, +0), instructionOffset (u32, +8), reserved (u16, +12),
 * numLocations (u16, +14), then 12 bytes per location from +16 (see `locationAt`).
 */
class StackMapRecordRef {
public:
    StackMapRecordRef() = default;
    explicit operator bool() const { return rec_ != nullptr; }

    // The ID LLVM recorded for the statepoint. Nothing in the runtime reads it.
    uint64_t patchPointID() const { return load<uint64_t>(rec_, 0); }
    // Bytes from the function's start address to the return address.
    uint32_t instructionOffset() const { return load<uint32_t>(rec_, 8); }
    uint16_t numLocations() const { return load<uint16_t>(rec_, 14); }

    // Location `i`, which must be below `numLocations()`.
    StackMapLocation location(uint16_t i) const { return locationAt(rec_, i); }

    // The first byte of the record in the section.
    const uint8_t* bytes() const { return rec_; }

    // `for (StackMapLocation loc : rec.locations())` visits the locations in order, by value. The range
    // and its iterator hold the record's byte pointer, not the ref, so a range over a temporary ref
    // (`for (auto loc : map.findRecord(ra).locations())`) stays valid. It serves range-for only: it has
    // no iterator traits, so fill a container with a loop.
    class LocationIterator {
    public:
        StackMapLocation operator*() const { return locationAt(rec_, i_); }
        LocationIterator& operator++() {
            ++i_;
            return *this;
        }
        bool operator!=(const LocationIterator& o) const { return i_ != o.i_; }

    private:
        friend class StackMapRecordRef;
        LocationIterator(const uint8_t* rec, uint16_t i) : rec_(rec), i_(i) {}
        const uint8_t* rec_;
        uint16_t i_;
    };
    struct Locations {
        const uint8_t* rec;
        LocationIterator begin() const { return LocationIterator(rec, 0); }
        LocationIterator end() const { return LocationIterator(rec, load<uint16_t>(rec, 14)); }
    };
    Locations locations() const { return Locations{rec_}; }

private:
    friend class StackMapLookup;
    friend class StackMap;  // `buildIndex`'s ECO_GC_DEBUG dump
    explicit StackMapRecordRef(const uint8_t* rec) : rec_(rec) {}

    template <class T>
    static T load(const uint8_t* p, size_t off) {
        T v;
        std::memcpy(&v, p + off, sizeof v);
        return v;
    }

    // Decodes location `i` of the record at `rec` from its 12 bytes: kind is the low byte of the u16
    // at +0 (the high byte is reserved), sizeInBytes the u16 at +2, dwarfRegNum the low 16 bits of the
    // u32 at +4 (the high 16 are reserved), offset the i32 at +8. Inline, so that a caller that reads
    // only some fields loads only those.
    static StackMapLocation locationAt(const uint8_t* rec, uint16_t i) {
        const size_t at = 16 + static_cast<size_t>(i) * 12;
        StackMapLocation loc;
        loc.kind = static_cast<StackMapLocation::Kind>(load<uint16_t>(rec, at) & 0xFF);
        loc.sizeInBytes = load<uint16_t>(rec, at + 2);
        loc.dwarfRegNum = static_cast<uint16_t>(load<uint32_t>(rec, at + 4));
        loc.offset = load<int32_t>(rec, at + 8);
        return loc;
    }

    const uint8_t* rec_ = nullptr;
};

/**
 * The index `StackMap::lookup` builds: from return address to the byte offset of the record in the
 * section. An open-addressing hash table with linear probing.
 */
struct StackMapIndex {
    struct Slot {
        uint64_t returnAddr = 0;
        uint64_t offset = kEmpty;  // Bytes from the section's start to the record; `kEmpty` if unused.
    };
    static constexpr uint64_t kEmpty = ~static_cast<uint64_t>(0);

    std::vector<Slot> slots;                 // Power-of-two size, at most half full; empty if no records.
    uint64_t lo = ~static_cast<uint64_t>(0); // [lo, hi): the span of the indexed return addresses.
    uint64_t hi = 0;
    size_t records = 0;                      // Distinct return addresses indexed.
    size_t functions = 0;                    // Function entries read, over all blobs.
};

/**
 * What a stack walk queries: a built index and the section it indexes. A walk gets one from
 * `StackMap::lookup()` and queries it for each frame. It is valid until the next `parse` or
 * `parseInPlace` of that map, or the map's destruction. Querying it writes nothing in the map.
 */
class StackMapLookup {
public:
    // Returns whether there is no record to find.
    bool empty() const { return index_ == nullptr || index_->records == 0; }

    // Returns the record whose return address is `returnAddress`, or a null ref if there is none.
    // The ref points into the section; nothing is decoded.
    StackMapRecordRef find(uint64_t returnAddress) const;

private:
    friend class StackMap;
    const StackMapIndex* index_ = nullptr;
    const uint8_t* data_ = nullptr;
};

/**
 * A table from return address to the record of the statepoint there, read from one
 * `__LLVM_StackMaps` section.
 *
 * It is empty until a parse succeeds. `parse` and `parseInPlace` must not run while any other
 * thread is using the same map. `lookup()`, `findRecord()`, `hasRecords()`, `numRecords()` and
 * `numFunctions()` may be called from several threads at once: the index is built once, under
 * `std::call_once`, and is not written again until the next parse (HEAP_098).
 */
class StackMap {
public:
    StackMap();
    ~StackMap();
    StackMap(const StackMap&) = delete;
    StackMap& operator=(const StackMap&) = delete;

    // Hands the map a copy of the section held in the `size` bytes at `data`, replacing the
    // previous one, and returns whether the section starts with a v3 blob header (at least 16 bytes,
    // version byte 3). Nothing else is read here: the first `lookup()` reads the blobs.
    //
    // `loadBase` is added to every function address in the section. Pass 0 when those addresses
    // are already the ones the code runs at. `data` is copied and not kept, so this suits a section
    // in a buffer its owner frees.
    //
    // The previous section is dropped even when this returns false, so a failed parse leaves the
    // map empty. It invalidates every `StackMapLookup` and `StackMapRecordRef` obtained before.
    bool parse(const uint8_t* data, size_t size, uint64_t loadBase = 0);

    // Like `parse`, but borrows the `size` bytes at `data` instead of copying them. They must stay
    // valid and unchanged until the next parse of this map or its destruction. Meant for a section
    // in the loaded image of an executable or shared object (`findStackMapSection`), whose pages
    // are then read only when the first `lookup()` indexes them.
    bool parseInPlace(const uint8_t* data, size_t size, uint64_t loadBase = 0);

    // Indexes the section if no call has yet since the last parse, then returns the lookup a stack
    // walk queries. A walk calls this once and queries the result per frame, so the check that the
    // index exists is paid once per walk, not once per frame: one acquire load once it is built.
    //
    // Thread-safe: callers that arrive while the index is being built wait for it. One limit
    // (HEAP_098): with several mutators (test-only, CR-012) on musl or libc++, a child forked while
    // another thread is inside the first build blocks here forever; glibc restarts the build.
    //
    // Indexing reads the blobs from the start, each beginning at the next multiple of 8 bytes from
    // the section's start. It stops at the end of the section, where fewer than 16 bytes remain, or
    // at a blob whose version byte is not 3; what follows is ignored. Records beyond those the
    // blob's function entries account for are dropped. Of two records with the same return address,
    // the later one is kept. The bounds of a blob's tables are checked only by `assert`, so the
    // section must be well formed: a truncated one is read past its end when assertions are off.
    StackMapLookup lookup() const;

    // `lookup().find(returnAddress)`; see `StackMapLookup::find`. For tests and debugging: a stack
    // walk calls `lookup()` once instead.
    StackMapRecordRef findRecord(uint64_t returnAddress) const { return lookup().find(returnAddress); }

    // Returns whether the table holds any record. Indexes the section if needed.
    bool hasRecords() const { return !lookup().empty(); }

    // Returns the number of records in the table. Indexes the section if needed.
    size_t numRecords() const;

    // Returns the number of function entries in the section, over all its blobs. Indexes the
    // section if needed.
    size_t numFunctions() const;

private:
    struct Lazy;  // The index, its once flag and its ready flag (StackMap.cpp).

    // Clears the section and the index, and sets the load base.
    void reset(uint64_t loadBase);

    // Builds the index of the section into `out`, which it first empties. Run under `call_once`.
    void buildIndex(StackMapIndex& out) const;

    std::vector<uint8_t> owned_;     // The copy `parse` made; empty after `parseInPlace`.
    const uint8_t* data_ = nullptr;  // The section: `owned_.data()` or the borrowed bytes.
    size_t size_ = 0;
    uint64_t load_base_ = 0;         // Added to every function address in the section.
    std::unique_ptr<Lazy> lazy_;     // Null until a parse succeeds; replaced by every parse.
};

// Returns the process-wide stack map. It is empty until something parses a section into it.
StackMap& globalStackMap();

} // namespace Elm

#endif // ECO_STACKMAP_H
