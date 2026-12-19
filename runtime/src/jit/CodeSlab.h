//===- CodeSlab.h - One reserved region for all JIT memory ----------------===//
//
// Every byte the JIT links or writes (the stub block, the data unit, every
// unit) comes from one reserved region of address space, the code slab
// (M19, plans/eco-run-jit-05-lazy-engine.md Design 9). Lazy units reference
// the data unit's globals, each other's stubs and slots with 32-bit
// pc-relative relocations, which reach only +-2 GiB, so the slab is at most
// 2 GiB: any two addresses in it are in reach of each other.
//
// The slab is reserved without access up front. Code grows from its bottom
// and data from its top, so the free space is the gap between the two:
//
// - `allocate` hands out whole pages from the bottom (the stub block);
// - `allocateCode` packs the code sections of all objects densely from the
//   bottom, each at its own alignment, so hot code of many small units
//   shares pages and i-cache lines as in an executable (the levers round:
//   one page per unit cost the run 20 % on Bench);
// - `allocateData` packs every data section (read-only and read-write) from
//   the top.
//
// Code pages are writable only while an object is linked (`prepareLink`
// makes the pages the link can take read-write, `sealCode` and `endLink` make
// them read-execute again). Where the link's code starts is its
// `LinkPlacement`:
//
// - `Packed`: right after the code handed out before. The window's first
//   page may then hold code of a unit that is already published, so while
//   such a link runs no thread may execute JIT code; the engine links packed
//   only before `main` or while the mutator, the one thread that runs JIT
//   code, waits in the resolver (HEAP_102).
// - `FreshPages`: the code end first moves up to a page boundary, so every
//   page whose protection the link changes holds no code that anything can
//   reach yet. Such a link may run while JIT code runs (a tier-up's,
//   HEAP_105). It costs the rest of the page the code end was on.
//
// Data pages become writable once and are never re-protected, under either
// placement. Nothing is freed until the slab is destroyed: published units
// are never freed (M33f). Allocation is thread-safe.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_CODE_SLAB_H
#define ECO_JIT_CODE_SLAB_H

#include "llvm/Support/Error.h"
#include "llvm/Support/Memory.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace eco::jit {

// The slab size when ECO_RUN_CODE_SLAB_MB is unset: 1536 MiB.
constexpr uint64_t kDefaultCodeSlabBytes = 1536ull << 20;
// The largest slab: 2048 MiB, the reach of a 32-bit pc-relative relocation.
constexpr uint64_t kMaxCodeSlabBytes = 2048ull << 20;

// Reads ECO_RUN_CODE_SLAB_MB: unset gives `kDefaultCodeSlabBytes`; a decimal
// number of MiB from 1 to 2048 sets the size; anything else is an error
// naming the variable.
llvm::Expected<uint64_t> codeSlabBytesFromEnvironment();

// Where a link's code starts (see the file comment). `Packed` needs every
// thread that runs JIT code to be stopped for the length of the link;
// `FreshPages` does not.
enum class LinkPlacement { Packed, FreshPages };

/**
 * One reserved region of `size()` bytes from which all JIT memory comes.
 *
 * Made by `create`; destroyed (and the region unmapped) only after nothing
 * runs or points into it any more. It cannot be copied or moved.
 */
class CodeSlab {
public:
    // Reserves `bytes` of address space (rounded up to the page size), with no
    // access. Returns an error if `bytes` is 0 or above `kMaxCodeSlabBytes`, or
    // if the reservation fails.
    static llvm::Expected<std::unique_ptr<CodeSlab>> create(uint64_t bytes);
    ~CodeSlab();
    CodeSlab(const CodeSlab &) = delete;
    CodeSlab &operator=(const CodeSlab &) = delete;

    // Hands out `bytes`, rounded up to whole pages, page-aligned, readable
    // and writable, from the code end. Returns an empty block when the slab
    // has fewer free bytes. Thread-safe.
    llvm::sys::MemoryBlock allocate(uint64_t bytes);

    // Hands out `bytes` of code at `align` (a power of two; 0 means 16),
    // packed after the code handed out before, and makes its pages readable
    // and writable until `sealCode`. Returns null when the slab is full.
    // Thread-safe; the caller guarantees no thread executes JIT code until
    // it has sealed the range (see the file comment).
    uint8_t *allocateCode(uint64_t bytes, unsigned align);
    // Makes the pages of the code range [p, p + bytes) readable and
    // executable again and invalidates the instruction cache where the
    // platform needs it. Returns false if the protection cannot be changed.
    bool sealCode(uint8_t *p, uint64_t bytes);
    // Hands out `bytes` of data at `align`, packed from the top, readable
    // and writable. Returns null when the slab is full. Thread-safe.
    uint8_t *allocateData(uint64_t bytes, unsigned align);

    // Before a link of an object needing at most `bytes` (a bound that fits
    // `freeBytes()`, less one page under `FreshPages`): makes the pages that
    // its code and data can take readable and writable now, so that
    // `allocateCode` and `allocateData` do not change protections (and
    // cannot fail) during the link. Under `FreshPages` the code end first
    // moves up to a page boundary, so the window's first page holds no code
    // handed out before, and neither `prepareLink` nor `endLink` nor a seal
    // in between touches a page that does. Returns an error text if the
    // protection cannot be changed, empty on success. Every `prepareLink` is
    // followed by `endLink`, after the link succeeded or failed.
    std::string prepareLink(uint64_t bytes, LinkPlacement placement = LinkPlacement::Packed);
    // Ends the window of `prepareLink`: every page that holds code (from the
    // page that held the code end at `prepareLink` to the code end now) is
    // made readable and executable again, also when the link allocated no
    // code or failed. Returns false if the protection cannot be changed.
    bool endLink();

    // Returns how many bytes can still be handed out. Thread-safe.
    uint64_t freeBytes() const;
    // Returns how many bytes have been handed out. Thread-safe.
    uint64_t usedBytes() const;
    // Returns the slab's size in bytes.
    uint64_t size() const { return size_; }
    // Returns [start, end) of the whole reservation.
    std::pair<uint64_t, uint64_t> range() const;
    // Returns whether [address, address + bytes) lies inside the slab.
    bool contains(uint64_t address, uint64_t bytes = 1) const;

    /**
     * What happened to one page of the slab since `trackPages` (tests only).
     */
    struct PageState {
        enum Protection : uint8_t { None, ReadWrite, ReadExecute };
        Protection protection = None;     // the last protection the slab gave it
        bool code = false;                // code of a link that has ended lies on it
        bool data = false;                // data lies on it
        bool codeMadeWritable = false;    // it became writable while `code` was set
        bool dataMadeExecutable = false;  // it became read-execute while `data` was set
    };
    // Tests only (`jit-tier-tsan`): from this call on the slab records every
    // page's `PageState`. Call it before anything is handed out.
    void trackPages();
    // A copy of every page's state, taken under the slab's lock, in address
    // order; empty without `trackPages`. Thread-safe.
    std::vector<PageState> pageStates() const;

    // Returns the error text of a full slab: an object needing `need` bytes.
    // It starts with `kExhaustedPrefix`, by which a failed link is told to be
    // the slab's and not an object's (the object cache, 13 review K6).
    std::string exhaustedMessage(uint64_t need) const;
    static constexpr const char *kExhaustedPrefix = "JIT code slab full: ";

private:
    CodeSlab() = default;
    // Makes the pages of [lo, hi) readable and writable. Caller holds mutex_.
    bool makeWritable(uint8_t *lo, uint8_t *hi);
    // Makes the pages of [lo, hi) read-execute. Caller holds mutex_.
    bool makeExecutable(uint8_t *lo, uint8_t *hi);
    // With `trackPages`: sets `flag` (a member of PageState) on the pages of
    // the offsets [lo, hi). Caller holds mutex_.
    void markPages(uint64_t lo, uint64_t hi, bool PageState::*flag);

    uint8_t *base_ = nullptr;
    uint64_t size_ = 0;
    mutable std::mutex mutex_;
    uint64_t low_ = 0;    // bytes handed out from the bottom (code), guarded by mutex_
    uint64_t high_ = 0;   // bytes handed out from the top (data), guarded by mutex_
    uint64_t dataMapped_ = 0;   // bytes at the top already made writable, guarded by mutex_
    // [codeWritableLo_, codeWritableHi_): offsets of code `prepareLink` made
    // writable for the link in progress; empty after `endLink`.
    uint64_t codeWritableLo_ = 0, codeWritableHi_ = 0;
    // One entry per page after `trackPages` (tests), else empty. Guarded by mutex_.
    std::vector<PageState> pages_;
};

} // namespace eco::jit

#endif // ECO_JIT_CODE_SLAB_H
