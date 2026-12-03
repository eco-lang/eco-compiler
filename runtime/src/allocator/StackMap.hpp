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
// One section may hold several blobs one after another, each with its own v3 header.
// `StackMap::parse` indexes them all into one table.
//
// The index is cheap on purpose, because every process parses its own section at startup and the
// compiler's is about 32 MB with 230 000 records: `parse` keeps only an open-addressing table
// from return address to the record's offset in the section, and `findRecord` decodes a record's
// locations when a stack walk asks for it. The section is not copied when it lies in the loaded
// image of the main executable, which stays mapped for the life of the process; any other input
// (a JIT's stack map buffer) is copied once.
//
// Most frames a walk visits belong to code with no records. `findRecord` therefore first compares
// an address with the lowest and highest return addresses parsed, and rejects one outside that
// span without a table lookup.

#include <cstddef>
#include <cstdint>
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
     * not be renumbered. `parse` casts the byte it reads without checking it, so a `kind` may hold a
     * value outside this set.
     */
    enum Kind : uint8_t {
        Register = 1,     // The value is in register `dwarfRegNum`.
        Direct = 2,       // The value is the contents of register `dwarfRegNum` plus `offset`.
        Indirect = 3,     // The value is in memory at the contents of register `dwarfRegNum` plus `offset`.
        Constant = 4,     // The value is `offset` itself.
        ConstantIndex = 5 // The value is in the constant pool, at the index held in `offset`.
    };

    Kind kind;
    // A DWARF register number. The format stores 16 bits, then a reserved 16-bit field that `parse` discards.
    uint16_t dwarfRegNum;
    int32_t offset;        // See `Kind` for what it means for each kind.
    uint32_t sizeInBytes;
};

/**
 * The stack map record of one statepoint: the locations of the values live across it.
 */
struct StackMapRecord {
    uint64_t patchPointID;        // The ID LLVM recorded for the statepoint. Nothing in the runtime reads it.
    uint32_t instructionOffset;   // Bytes from the function's start address to the return address.
    std::vector<StackMapLocation> locations;
};

/**
 * A table from return address to the record of the statepoint there, read from one
 * `__LLVM_StackMaps` section.
 *
 * It is empty until `parse` fills it. `parse` must not run while any other thread is using the
 * same map; `findRecord` may be called from several threads at once.
 */
class StackMap {
public:
    StackMap() = default;
    StackMap(const StackMap&) = delete;
    StackMap& operator=(const StackMap&) = delete;

    // Replaces the table's records with those of the section held in the `size` bytes at `data`,
    // and returns whether at least one blob was read.
    //
    // `loadBase` is added to every function address in the section. Pass 0 when those addresses
    // are already the ones the code runs at. `data` need not outlive the call: it is referenced in
    // place when it lies in the main executable's loaded image (ELF hosts), and copied otherwise.
    //
    // Blobs are read from the start, each beginning at the next multiple of 8 bytes from `data`.
    // Reading stops at the end of the section, where fewer than 16 bytes remain, or at a blob
    // whose version byte is not 3; what follows is ignored. Records beyond those the blob's
    // function entries account for are dropped, as is a record whose return address is 0. Of two
    // records with the same return address, the later one is kept.
    //
    // The previous records are discarded even when this returns false, so a failed parse leaves
    // the table empty. The bounds of a blob's tables are checked only by `assert`, so the section
    // must be well formed: a truncated one is read past its end when assertions are off.
    bool parse(const uint8_t* data, size_t size, uint64_t loadBase = 0);

    // Returns the record whose return address is `returnAddress`, or null if there is none.
    //
    // The record is decoded into storage owned by the calling thread, so the pointer is valid
    // only until that thread's next `findRecord` call, the next `parse`, or the thread's exit.
    const StackMapRecord* findRecord(uint64_t returnAddress) const;

    // Returns whether the table holds any record.
    bool hasRecords() const { return count_ != 0; }

    // Returns the number of records in the table.
    size_t numRecords() const { return count_; }

    // Returns the number of function entries the last `parse` read, over all its blobs.
    size_t numFunctions() const { return numFunctions_; }

private:
    // Inserts or replaces the record at byte offset `offset` of `data_` under `returnAddress`.
    void insert(uint64_t returnAddress, uint32_t offset);
    // Doubles the table's capacity (or allocates it), re-inserting every entry.
    void grow();
    // Returns the table slot holding `returnAddress`, or the empty slot where it would go.
    size_t slotFor(uint64_t returnAddress) const;

    // A copy of the section, when it could not be referenced in place.
    std::unique_ptr<uint8_t[]> owned_;
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;

    // The open-addressing table, linear probing, capacity a power of two (`mask_ + 1`) kept at
    // most half full. A key of 0 marks an empty slot.
    std::unique_ptr<uint64_t[]> keys_;
    std::unique_ptr<uint32_t[]> offsets_; // Byte offset of the slot's record in `data_`.
    size_t mask_ = 0;
    size_t count_ = 0;
    size_t numFunctions_ = 0;

    // The [lo, hi) span of every return address added by any `parse` since construction. `parse`
    // does not reset it, so after a second `parse` it may be wider than the records it holds; an
    // address inside it with no record falls through to the table lookup.
    uint64_t addr_lo_ = ~static_cast<uint64_t>(0);
    uint64_t addr_hi_ = 0;
};

// Returns the process-wide stack map. It is empty until something parses a section into it.
StackMap& globalStackMap();

} // namespace Elm

#endif // ECO_STACKMAP_H
