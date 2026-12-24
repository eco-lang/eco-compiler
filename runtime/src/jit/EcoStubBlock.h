//===- EcoStubBlock.h - Stubs, lazy entries and slots of the lazy JIT -----===//
//
// The lazy JIT can leave a function uncompiled until it is first called, but code
// that calls the function, or takes its address, needs an address for it before
// that. The stub block gives each function it covers an address that never
// changes, and a way for calls to reach whatever code the function has at the
// moment.
//
// Three things in the block belong to each function:
//
// - The *stub* is the function's public address. It is one indirect jump
//   through the slot.
// - The *slot* is the word that holds the address of the function's current
//   code. `EcoSlot.h` says who reads it, and how it may be written while the
//   program runs.
// - The *lazy entry* is what the slot holds at first. It loads the function's
//   index into a scratch register and jumps to the *resolver*, the code that
//   gets the function compiled and then enters its body.
//
// A function's index is its position in the program index (`ProgramIndex`). Once
// the body of a function named `n`, which is called `__eco_body.n`, is ready,
// `publish` stores its address in the slot, and from then on a call through the
// stub costs one more jump than a direct call. If the function is compiled again
// at a higher level, `redirect` can then point the slot at the new body,
// `__eco_hot.n`.
//
// The block is one allocation of the code slab (`CodeSlab`), the reserved range
// of addresses, at most 2 GiB long, from which the JIT takes its memory. It has
// three parts that each start on a page:
//
//   code    r-x  the stubs, then (16-aligned) the lazy entries
//   unwind  r--  one CIE and one FDE, the DWARF records that tell an unwinder
//                how to find the caller; they cover the whole code part
//   slots   rw-  the resolver cell, which holds the resolver's address, then
//                one 8-byte slot per function
//
// One FDE is enough because no instruction of a stub or a lazy entry changes the
// stack pointer or the return address, so the caller is found in the same way at
// each of them.
//
// On x86-64 a stub is `jmp *slot(%rip)`, padded to 8 bytes, and a lazy entry is
// `mov $i, %r11d; jmp *cell(%rip)`, padded to 16. Both reach the slots part by a
// 32-bit displacement, which the size limit of the slab makes possible.
//
// On arm64 a stub is `adrp x16, slot; ldr x16, [x16, slot]; br x16; brk #0`, and
// a lazy entry is `movz w17, lo; movk w17, hi; ldr x16, <cell copy>; br x16`,
// both 16 bytes. The `ldr` of a lazy entry can only reach nearby data, so the
// code part holds a copy of the resolver cell after every 4096 entries and after
// the last one. `testArm64BytesParse` in `JitStubTest` decodes the arm64 bytes of
// a block of five functions and does not run them, so a second group of entries
// is not tested.
//
// The block is written directly, not linked. Linked code refers to the stubs and
// slots by absolute symbols, `n` and `__eco_slot.n`, which the engine defines from
// the addresses given here. `describe` presents the block in the form in which
// linked objects are reported to listeners.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_STUB_BLOCK_H
#define ECO_JIT_STUB_BLOCK_H

#include "CodeSlab.h"
#include "EcoJITTypes.h"
#include "EcoUnitPlan.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace eco::jit {

/// The name of the `JitObject` that describes a stub block, by which a listener
/// can tell it from a linked object.
inline constexpr const char *kStubObjectName = "<eco stub object>";

/// The stubs, lazy entries and slots of a range of a program's functions.
///
/// `create` is the only way to make one. The memory belongs to the code slab and
/// lasts as long as the slab does, so the addresses given out here outlive the
/// `StubBlock`. What the `StubBlock` owns is the registration of the block's
/// unwind data with the unwinder (there is none on Windows). Destroying it ends
/// the registration, which must happen before the slab is destroyed. A
/// `StubBlock` can be neither copied nor moved.
///
/// Functions are named by their index in the whole program, not by their
/// position in the block. Except where a comment says otherwise, a function `i`
/// passed here must be one that the block covers, and this is not checked.
class StubBlock {
public:
    /// Writes a block into `slab` for the functions [first, first + count) of
    /// `functions`, the program's whole index, and registers its unwind data.
    /// Every slot holds its function's lazy entry, and every lazy entry leads to
    /// `resolver`.
    ///
    /// `resolver` must not be null, and must stay valid as long as code can call
    /// through any of the block's slots. It is entered by a jump, with the
    /// caller's arguments and return address still in place and the function's
    /// index in `r11d` on x86-64 or `w17` on arm64.
    ///
    /// Returns an error if the range goes past the end of `functions`, if `count`
    /// is not 0 and there is no stub layout for the host, if the slab does not
    /// provide the memory, or if the memory cannot be given its final protection.
    /// Memory already taken from the slab then stays used. On a host without a
    /// stub layout, `count` must not be 0. No link window of `slab` may be open
    /// during the call.
    static llvm::Expected<std::unique_ptr<StubBlock>>
    create(CodeSlab &slab, llvm::ArrayRef<IndexedFunction> functions, uint32_t first,
           uint32_t count, const void *resolver);
    ~StubBlock();
    StubBlock(const StubBlock &) = delete;
    StubBlock &operator=(const StubBlock &) = delete;

    /// Returns the address of function `i`'s stub, which is its public address.
    uint64_t stubAddress(uint32_t i) const;
    /// Returns the address of function `i`'s slot.
    uint64_t slotAddress(uint32_t i) const;
    /// Returns the address of function `i`'s lazy entry.
    uint64_t lazyEntryAddress(uint32_t i) const;
    /// Returns the address that function `i`'s slot holds now, read as
    /// `slotLoad` describes. It is the lazy entry until the first `publish`.
    uint64_t slotValue(uint32_t i) const;
    /// Points function `i`'s slot at `body`, with the one store of `slotStore`,
    /// so other threads may read the slot meanwhile.
    ///
    /// `body` must be ready to run, and must stay valid as long as the slot can
    /// be used. A thread that is running compiled code may call through the stub
    /// meanwhile only if the steps that `CoreSync` describes come before this
    /// call. None of this is checked.
    void publish(uint32_t i, uint64_t body);
    /// Points the slot of function `i`, which must already be published, at
    /// another body of the function, with the one store of `slotStore`. Other
    /// threads may call through the stub or read the slot meanwhile.
    ///
    /// Such a thread uses either the old or the new body, so both must stay
    /// valid as long as the slot can be used. The new one must be ready to run,
    /// also on a thread that is already running compiled code: see `CoreSync`.
    ///
    /// Prints a message to stderr and aborts the process if the block does not
    /// cover `i`, if the slot still holds its lazy entry, or if `body` lies
    /// outside the code slab. A function that is not published must not be
    /// redirected, because its calls would then bypass the resolver. The check
    /// and the store are separate steps, so two threads must not change the same
    /// slot at once.
    void redirect(uint32_t i, uint64_t body);

    /// Returns the [start, end) addresses of the code part: the stubs, the lazy
    /// entries and, on arm64, the copies of the resolver cell. The unused rest of
    /// the last page is not included.
    std::pair<uint64_t, uint64_t> codeRange() const { return code_; }
    /// Returns the [start, end) addresses of the unwind part, without the unused
    /// rest of its page.
    std::pair<uint64_t, uint64_t> unwindRange() const { return unwind_; }
    /// Returns the [start, end) addresses of the slots part, resolver cell
    /// included, without the unused rest of the last page.
    std::pair<uint64_t, uint64_t> slotsRange() const { return slots_; }
    /// Returns the index of the first function the block covers.
    uint32_t first() const { return first_; }
    /// Returns the number of functions the block covers.
    uint32_t count() const { return count_; }

    /// Returns a description of the block as an object named `kStubObjectName`.
    /// Its code is the code part, and its data are the unwind part and the slots
    /// part. For each function `n` that the block covers, it has the code symbols
    /// `n` (the stub) and `__eco_lazy.n` and the data symbol `__eco_slot.n`.
    ///
    /// `functions` must be the index that was passed to `create`.
    JitObject describe(llvm::ArrayRef<IndexedFunction> functions) const;

    /// Writes the x86-64 block for every function of `functions`, on any
    /// little-endian host, as it would be at address 0. Both strings are
    /// replaced.
    ///
    /// `bytes` receives the code, unwind and slots parts back to back, each
    /// padded with zeros to a multiple of 4096 bytes. The resolver cell is 0.
    /// `text` receives a heading, the address ranges of the parts, and then one
    /// line per function with its index, the addresses of its stub, lazy entry
    /// and slot, and its name. A function's line that would be longer than 255
    /// characters, line end included, is cut off there and loses its line end.
    static void dump(llvm::ArrayRef<IndexedFunction> functions, std::string &bytes,
                     std::string &text);

    /// The sizes of the parts of a block on the host, in bytes, before they are
    /// rounded up to whole pages.
    ///
    /// `lazyOffset` is where the lazy entries start in the code part.
    /// `lazyBytes` includes the resolver cell copies on arm64, and `slotBytes`
    /// the resolver cell.
    struct Layout {
        uint64_t stubBytes = 0, lazyOffset = 0, lazyBytes = 0, codeBytes = 0;
        uint64_t unwindBytes = 0, slotBytes = 0;
    };
    /// Returns the layout of a block for `count` functions. Every member is 0 if
    /// there is no stub layout for the host.
    static Layout layoutFor(uint32_t count);

private:
    /// Creates a block that covers nothing, for `create` to fill in.
    StubBlock() = default;

    uint32_t first_ = 0, count_ = 0;
    std::pair<uint64_t, uint64_t> code_, unwind_, slots_;   // [start, end) of each part, without padding
    uint64_t lazy_ = 0;          // address of the first lazy entry
    std::pair<uint64_t, uint64_t> slab_;   // [start, end) of the code slab
    void *fde_ = nullptr;        // the registered FDE, in the slab's memory; null if none is registered
};

/// The functions that write the x86-64 and arm64 bytes of a stub block, and one
/// that gives the size of a part of them.
///
/// They work on any little-endian host, whatever its architecture, because the
/// caller passes both where to write the bytes and the address the bytes will
/// have when they are used. So a block can be written for a host or a place other
/// than the present one. The place to write to must not be null and must have
/// room for the part, which is 56 bytes for an unwind part. None of the functions
/// writes the slots part.
namespace stublayout {
/// Writes the x86-64 code part for `count` functions, of which the first has the
/// index `first`. The bytes go to `code` and are written to run at `codeAddr`.
///
/// The stubs come first, 8 bytes each, and the lazy entries, 16 bytes each, start
/// at `lazyOffset`, which must leave room for the stubs. The gap between them is
/// filled with trap instructions. The resolver cell is taken to be at `slotsAddr`
/// and the slots to follow it, 8 bytes each. All of them must be within reach of
/// a signed 32-bit displacement from the code, which is not checked.
void writeX86Code(uint8_t *code, uint64_t codeAddr, uint64_t lazyOffset, uint64_t slotsAddr,
                  uint32_t first, uint32_t count);
/// Writes the x86-64 unwind part, a CIE, an FDE and a terminator, to `unwind`,
/// for use at `unwindAddr`.
///
/// The FDE covers [codeAddr, codeAddr + codeBytes). By the rules written here,
/// the return address is on top of the stack throughout that range. `codeAddr`
/// must be within the reach of a signed 32-bit displacement from the FDE, and
/// `codeBytes` must be less than 2^31, because an unwinder reads it as a signed
/// 32-bit number. Neither is checked.
void writeX86Unwind(uint8_t *unwind, uint64_t unwindAddr, uint64_t codeAddr, uint64_t codeBytes);
/// Writes the arm64 code part for `count` functions, of which the first has the
/// index `first`. The bytes go to `code` and are written to run at `codeAddr`.
/// `codeAddr` and `lazyOffset` must be multiples of 4.
///
/// The stubs come first, 16 bytes each. The lazy entries start at `lazyOffset`,
/// which must leave room for the stubs, and take `arm64LazyBytes(count)` bytes. A
/// gap between the two is not written. The lazy entries jump to `resolver`, whose
/// address is copied into the code part, and do not use the resolver cell. The
/// slots are taken to start at `slotsAddr + 8`, 8 bytes each. `slotsAddr` must be
/// a multiple of 8, and the slots must be within reach of `adrp`, which is not
/// checked.
void writeArm64Code(uint8_t *code, uint64_t codeAddr, uint64_t lazyOffset, uint64_t slotsAddr,
                    uint32_t first, uint32_t count, uint64_t resolver);
/// Writes the arm64 unwind part, a CIE, an FDE and a terminator, to `unwind`, for
/// use at `unwindAddr`.
///
/// The FDE covers [codeAddr, codeAddr + codeBytes). By the rules written here, the
/// return address is in `x30` and the stack pointer is the caller's throughout
/// that range. The limits on `codeAddr` and `codeBytes` are those of
/// `writeX86Unwind`.
void writeArm64Unwind(uint8_t *unwind, uint64_t unwindAddr, uint64_t codeAddr,
                      uint64_t codeBytes);
/// Returns the size in bytes of `count` arm64 lazy entries together with the
/// copies of the resolver cell between and after them, padding included. It is 0
/// if `count` is 0.
uint64_t arm64LazyBytes(uint32_t count);
} // namespace stublayout

} // namespace eco::jit

#endif // ECO_JIT_STUB_BLOCK_H
