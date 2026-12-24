//===- CodeSlab.h - One reserved region for all JIT memory ----------------===//
//
// JIT code may refer to other JIT code and to its data by 32-bit pc-relative
// references, which reach about 2 GiB in either direction. The code slab keeps
// both ends of such a reference in reach of each other: it is one reserved range
// of addresses, at most 2 GiB long, from which all of that memory is taken.
//
// The range is reserved without access and becomes usable page by page. Code
// grows from the bottom and data from the top. The *code end* is the address
// where the memory taken from the bottom stops, whether or not that memory holds
// code. The free space is the gap between the code end and the data. No page
// holds both code and data. There are three ways to take memory:
//
// - `allocateCode` packs code from the bottom, each piece at its own
//   alignment, so that many small objects share pages and instruction cache
//   lines, as the functions of an executable do;
// - `allocateData` packs data, read-only and read-write alike, from the top;
// - `allocate` hands out whole pages at the code end, to a caller that manages
//   their contents and protection itself.
//
// Most of the rest of this component is about page protection. A page of code is
// either writable or executable, never both, and packed code shares pages. So
// adding code can take away, for a while, the right to execute code that was
// there before. A link therefore happens in a *link window*, which `prepareLink`
// opens and `endLink` closes. In the window the pages that the link can need are
// writable, and at its end the pages that hold code are executable again. There
// is one window at a time. Which code is affected depends on the `LinkPlacement`:
//
// - `Packed` starts at the code end. The first page of the window may hold code
//   of an earlier link, so no thread may execute code of the slab before the
//   window is closed.
// - `FreshPages` first moves the code end up to a page boundary. No page that
//   holds earlier code changes its protection, so that code may run during the
//   link. The price is the unused rest of a page.
//
// A page that holds data stays readable and writable under either placement.
// Nothing is given back before the slab is destroyed, not even the memory of a
// link that failed.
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

/// The size, in bytes, that `codeSlabBytesFromEnvironment` returns when
/// `ECO_RUN_CODE_SLAB_MB` is unset.
constexpr uint64_t kDefaultCodeSlabBytes = 1536ull << 20;
/// The size, in bytes, of the largest slab: the reach of a signed 32-bit
/// pc-relative reference.
constexpr uint64_t kMaxCodeSlabBytes = 2048ull << 20;

/// Returns the slab size, in bytes, that the environment variable
/// `ECO_RUN_CODE_SLAB_MB` asks for, or `kDefaultCodeSlabBytes` if it is unset.
///
/// The variable is a decimal number of MiB from 1 to 2048. Any other value, the
/// empty string included, gives an error that names the variable.
llvm::Expected<uint64_t> codeSlabBytesFromEnvironment();

/// Where the code of a link starts, which decides whether other code of the slab
/// may run during the link.
///
/// `Packed` starts at the code end, on a page that earlier code may share. No
/// thread may execute code of the slab until the link window is closed.
/// `FreshPages` starts on a page of its own, so earlier code may run meanwhile.
enum class LinkPlacement { Packed, FreshPages };

/// The reserved range of addresses from which a JIT engine takes its memory for code
/// and data. It is at most 2 GiB long, so any two addresses in it are in reach of
/// each other by a 32-bit pc-relative reference.
///
/// `create` reserves the range. It is given back, with everything in it, when
/// the slab is destroyed. Until then the memory handed out stays valid, and from
/// then on nothing may run in it or point into it. A slab can be neither copied
/// nor moved.
///
/// The member functions may be called from several threads at once, because a
/// lock guards the record of what has been handed out. The lock does not make a
/// link safe beside running code: see `LinkPlacement`. Nor does it keep links
/// apart: callers must see to it that only one link window is open at a time.
class CodeSlab {
public:
    /// Reserves `bytes` of address space, rounded up to whole pages, without access.
    /// Returns an error if `bytes` is 0 or above `kMaxCodeSlabBytes`, or if the
    /// system refuses the reservation.
    static llvm::Expected<std::unique_ptr<CodeSlab>> create(uint64_t bytes);
    ~CodeSlab();
    CodeSlab(const CodeSlab &) = delete;
    CodeSlab &operator=(const CodeSlab &) = delete;

    /// Hands out whole pages at the code end, at least `bytes` and at least one page,
    /// readable, writable and filled with zeros. They share no page with other memory
    /// of the slab. Returns an empty block if there is no room or if the pages cannot
    /// be made writable.
    ///
    /// The caller may change the protection of the pages. It must not call this
    /// function while a link window is open, because `endLink` would make the pages
    /// executable and read-only.
    llvm::sys::MemoryBlock allocate(uint64_t bytes);

    /// Hands out `bytes` for code at the code end, at least one byte, writable until
    /// they are sealed. `align` is a power of two no larger than a page, and 0 means
    /// 16. Returns null if there is no room or if the pages cannot be made writable.
    ///
    /// In a link window whose bound covers the request, no protection changes here.
    /// Otherwise the pages of the range become writable now. The first of them may
    /// hold earlier code, so no thread may execute code of the slab until the range
    /// is sealed. In a window, all code must be allocated before any is sealed: a
    /// page sealed in the window counts as writable here although it no longer is.
    uint8_t *allocateCode(uint64_t bytes, unsigned align);
    /// Makes the pages that [p, p + bytes) touches readable and executable, and
    /// prepares the instruction cache for the new code. The range must be code from
    /// `allocateCode`, already written. Other code on the same pages stops being
    /// writable too. Returns false if the protection cannot be changed. Does nothing
    /// if `bytes` is 0.
    bool sealCode(uint8_t *p, uint64_t bytes);
    /// Hands out `bytes` for data, below the data handed out before, readable and
    /// writable from now on. `align` is a power of two no larger than a page, and 0
    /// means 16. Returns null if there is no room or if the pages cannot be made
    /// writable.
    ///
    /// If `bytes` is 0, the address may be that of other data, or the end of the slab.
    uint8_t *allocateData(uint64_t bytes, unsigned align);

    /// Opens the link window for a link that takes at most `bytes` of code and data
    /// together, alignment padding included. Returns an empty string, or an error
    /// text if the pages cannot be made writable.
    ///
    /// The pages that the link can need become writable now. Within `bytes`,
    /// `allocateCode` and `allocateData` then change no protection, so they can fail
    /// only for lack of room. They have room if `freeBytes()` is at least `bytes` and
    /// one page more. A lack of room is not reported here. If `bytes` is 0 or no
    /// whole page is free, no window opens, and the result is an empty string. Even
    /// then `FreshPages` rounds the code end up to a page boundary.
    ///
    /// The caller must call `endLink` afterwards, whether the link succeeded or
    /// failed, and also if this function returned an error.
    std::string prepareLink(uint64_t bytes, LinkPlacement placement = LinkPlacement::Packed);
    /// Closes the link window: the pages from the one that held the code end when the
    /// window opened up to the code end now become readable and executable. This
    /// covers code that was never sealed, and earlier code on the first page even if
    /// the link allocated no code. The instruction cache is prepared for all of it.
    ///
    /// Returns false if the protection cannot be changed. The window is closed even
    /// then, so a second call does not try again. Without an open window it does
    /// nothing and returns true.
    bool endLink();

    /// Returns the size of the whole pages between the code end and the data. The
    /// free parts of the pages at the two ends of that gap are not counted.
    uint64_t freeBytes() const;
    /// Returns how many bytes have been taken from the two ends, alignment padding
    /// and skipped parts of pages included.
    uint64_t usedBytes() const;
    /// Returns the size of the reserved range in bytes.
    uint64_t size() const { return size_; }
    /// Returns the first address of the reserved range and the address just past its
    /// end.
    std::pair<uint64_t, uint64_t> range() const;
    /// Returns whether [address, address + bytes) lies inside the reserved range,
    /// handed out or not.
    bool contains(uint64_t address, uint64_t bytes = 1) const;

    /// What the slab has done to one of its pages since `trackPages`. For tests.
    struct PageState {
        /// The access that a page allows. It is `None` until the slab first sets one.
        enum Protection : uint8_t { None, ReadWrite, ReadExecute };
        Protection protection = None;     ///< The last one the slab set, not one a caller set.
        /// Memory taken for code lies on it, and either `endLink` closed the window
        /// for that code successfully, or the code was sealed with no window open.
        bool code = false;
        /// `allocateData` returned an address on it or memory that reaches onto it.
        bool data = false;
        bool codeMadeWritable = false;    ///< The slab made it writable while `code` was set.
        bool dataMadeExecutable = false;  ///< The slab made it executable while `data` was set.
    };
    /// Starts recording the `PageState` of every page, from a blank record. For tests.
    /// It must be called before anything is handed out, because earlier changes are
    /// not in the record.
    void trackPages();
    /// Returns a copy of the state of every page, in address order, as it was at one
    /// moment. It is empty if `trackPages` was not called.
    std::vector<PageState> pageStates() const;

    /// Returns the error text for an object that needs up to `need` bytes and did not
    /// get them from the slab. It starts with `kExhaustedPrefix`, and gives the free
    /// bytes at the time of the call and the slab's size.
    std::string exhaustedMessage(uint64_t need) const;
    /// The start of every `exhaustedMessage`, by which a caller can recognise one.
    static constexpr const char *kExhaustedPrefix = "JIT code slab full: ";

private:
    /// Creates a slab without a range, for `create` to fill in.
    CodeSlab() = default;
    /// Makes the pages that [lo, hi) touches readable and writable. Returns false if
    /// that fails. After `trackPages` it also records the change in the page states.
    /// The caller holds `mutex_`.
    bool makeWritable(uint8_t *lo, uint8_t *hi);
    /// Makes the pages that [lo, hi) touches readable and executable. Returns false
    /// if that fails. After `trackPages` it also records the change in the page
    /// states. The caller holds `mutex_`.
    bool makeExecutable(uint8_t *lo, uint8_t *hi);
    /// Sets `flag` on the recorded state of each page that the offsets [lo, hi)
    /// touch. Does nothing without `trackPages`. The caller holds `mutex_`.
    void markPages(uint64_t lo, uint64_t hi, bool PageState::*flag);

    // Fixed once `create` returns, so they are read without the lock. The slab
    // owns the mapping at `base_`.
    uint8_t *base_ = nullptr;
    uint64_t size_ = 0;
    // Guards every member below. Mutable so that `const` functions can lock it.
    mutable std::mutex mutex_;
    // Bytes taken from the bottom and from the top. Rounded up to whole pages,
    // their sum never exceeds `size_`, so no page holds both code and data.
    uint64_t low_ = 0;
    uint64_t high_ = 0;
    // Bytes at the top that have been made writable for data, in whole pages. It
    // can exceed `high_`, and code may since have taken the lowest of these pages.
    uint64_t dataMapped_ = 0;
    // The code part of the open link window, as offsets: from the code end at
    // `prepareLink` to the end of the pages made writable. Both are 0 without one.
    uint64_t codeWritableLo_ = 0, codeWritableHi_ = 0;
    // One entry per page after `trackPages`, else empty.
    std::vector<PageState> pages_;
};

} // namespace eco::jit

#endif // ECO_JIT_CODE_SLAB_H
