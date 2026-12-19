//===- EcoStubBlock.h - Stubs, lazy entries and slots of the lazy JIT -----===//
//
// Every function `n` of a lazily lowered program has a stub: its public
// address, written as bytes into the code slab before `main`
// (plans/eco-run-jit-05-lazy-engine.md, Design 7). A stub is one indirect
// jump through the function's slot. A slot first holds the function's lazy
// entry, which loads the function's index into a scratch register and jumps
// to the resolver (`__eco_jit_resolver`, EcoJitResolver.cpp); once the
// function's unit is published the slot holds its body, `__eco_body.n`, and
// every call through the stub costs one indirect jump. A unit that is tiered
// up has its slots redirected once more, to its tier-1 bodies `__eco_hot.n`
// (`redirect`, HEAP_105); both bodies stay valid for ever.
//
// The block is four parts in one slab allocation, each starting on a page:
//
//   code    r-x  the stubs, then (16-aligned) the lazy entries
//   unwind  r--  one CIE and one FDE covering the code part: stubs and lazy
//                entries only jump, so at every instruction the frame is the
//                caller's call frame
//   slots   rw-  the resolver cell, then one 8-byte slot per function
//
// x86-64: a stub is `jmp *slot(%rip)` (8 bytes); a lazy entry is
// `mov $i, %r11d; jmp *cell(%rip)` (16 bytes). arm64 (written, used on macOS
// only after a Mac run verifies it, M33c): a stub is `adrp x16, slot; ldr x16,
// [x16, slot]; br x16; brk #0`, a lazy entry `movz w17, lo; movk w17, hi;
// ldr x16, <cell copy>; br x16`, with a copy of the resolver cell in the code
// part every 4096 entries (the reach of a literal load).
//
// The block is never linked: its symbols (`n`, `__eco_slot.n`) are absolute
// symbols of the engine, and it is announced to object listeners as one
// object, `<eco stub object>`.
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

// The name the stub block is announced to object listeners by.
inline constexpr const char *kStubObjectName = "<eco stub object>";

/**
 * The stubs, lazy entries and slots of a range of program functions, in the
 * code slab. Made by `create`; deregisters its unwind entry when destroyed
 * (its memory stays with the slab).
 */
class StubBlock {
public:
    // Writes the block for functions [first, first + count) of `functions`
    // into `slab`: every slot initially points at its lazy entry, and the
    // resolver cell at `resolver`. Then makes the code part read-execute and
    // the unwind part read-only (flushing the instruction cache where the
    // platform needs it) and registers the FDE. Returns an error if the slab
    // is full or the host has no stub layout.
    static llvm::Expected<std::unique_ptr<StubBlock>>
    create(CodeSlab &slab, llvm::ArrayRef<IndexedFunction> functions, uint32_t first,
           uint32_t count, const void *resolver);
    ~StubBlock();
    StubBlock(const StubBlock &) = delete;
    StubBlock &operator=(const StubBlock &) = delete;

    // Returns the address of function `i`'s stub (its public address).
    uint64_t stubAddress(uint32_t i) const;
    // Returns the address of function `i`'s slot.
    uint64_t slotAddress(uint32_t i) const;
    // Returns the address of function `i`'s lazy entry.
    uint64_t lazyEntryAddress(uint32_t i) const;
    // Returns what function `i`'s slot holds now (an acquire load).
    uint64_t slotValue(uint32_t i) const;
    // Points function `i`'s slot at `body`, with one release store (Design 9
    // step 8). Thread-safe against concurrent calls through the stub.
    void publish(uint32_t i, uint64_t body);
    // Points the slot of the already published function `i` at another body
    // of it, `body`, with one release store, while the mutator may be calling
    // through the slot (HEAP_105). Both the old and the new body must stay
    // valid for ever: a reader sees one or the other. Aborts with a message
    // naming HEAP_105 if the slot still holds its lazy entry (redirecting an
    // unpublished function would bypass the resolver's protocol) or if
    // `body` lies outside the code slab.
    void redirect(uint32_t i, uint64_t body);

    // Returns [start, end) of the code, unwind and slots parts.
    std::pair<uint64_t, uint64_t> codeRange() const { return code_; }
    std::pair<uint64_t, uint64_t> unwindRange() const { return unwind_; }
    std::pair<uint64_t, uint64_t> slotsRange() const { return slots_; }
    // Returns the first function and the number of functions it covers.
    uint32_t first() const { return first_; }
    uint32_t count() const { return count_; }

    // Returns the block as an object (`kStubObjectName`): its code range, its
    // unwind and slot ranges as data, and the symbols `n`, `__eco_lazy.n`
    // (code) and `__eco_slot.n` (data) of every function it covers.
    JitObject describe(llvm::ArrayRef<IndexedFunction> functions) const;

    // Writes the x86-64 block for every function of `functions` as it would
    // be for a slab at address 0: `bytes` the four parts back to back, each
    // padded to 4096 bytes, and `text` the parts' offsets and every symbol's
    // offset (`eco-native-lower-check`'s stubs.bin and stubs.txt).
    static void dump(llvm::ArrayRef<IndexedFunction> functions, std::string &bytes,
                     std::string &text);

    // The byte sizes of the parts for `count` functions on the host, before
    // page rounding (0 code bytes when the host has no layout).
    struct Layout {
        uint64_t stubBytes = 0, lazyOffset = 0, lazyBytes = 0, codeBytes = 0;
        uint64_t unwindBytes = 0, slotBytes = 0;
    };
    static Layout layoutFor(uint32_t count);

private:
    StubBlock() = default;

    uint32_t first_ = 0, count_ = 0;
    std::pair<uint64_t, uint64_t> code_, unwind_, slots_;
    uint64_t lazy_ = 0;          // the first lazy entry
    std::pair<uint64_t, uint64_t> slab_;   // [start, end) of the code slab
    void *fde_ = nullptr;        // the registered FDE, or null
};

/**
 * The x86-64 and arm64 byte layouts, as pure functions of the parts'
 * addresses, so tests and the dump tool can write them anywhere.
 */
namespace stublayout {
// Writes `count` x86-64 stubs at `code` (address `codeAddr`) jumping through
// the slots at `slotsAddr + 8 + 8 * i`, and the lazy entries at
// `code + lazyOffset` loading `first + i` and jumping through the cell at
// `slotsAddr`.
void writeX86Code(uint8_t *code, uint64_t codeAddr, uint64_t lazyOffset, uint64_t slotsAddr,
                  uint32_t first, uint32_t count);
// Writes the x86-64 CIE, FDE and terminator (56 bytes) at `unwind` (address
// `unwindAddr`) for the code range [codeAddr, codeAddr + codeBytes).
void writeX86Unwind(uint8_t *unwind, uint64_t unwindAddr, uint64_t codeAddr, uint64_t codeBytes);
// arm64 (UNVERIFIED: written for macOS, used after a Mac run, M33c): the same
// for the arm64 stubs, lazy entries and resolver cell copies.
void writeArm64Code(uint8_t *code, uint64_t codeAddr, uint64_t lazyOffset, uint64_t slotsAddr,
                    uint32_t first, uint32_t count, uint64_t resolver);
void writeArm64Unwind(uint8_t *unwind, uint64_t unwindAddr, uint64_t codeAddr,
                      uint64_t codeBytes);
// The arm64 lazy-entry area's size for `count` entries, cell copies included.
uint64_t arm64LazyBytes(uint32_t count);
} // namespace stublayout

} // namespace eco::jit

#endif // ECO_JIT_STUB_BLOCK_H
