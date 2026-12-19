//===- EcoSlot.h - Reading and writing a function's slot ------------------===//
//
// A function's slot is one 8-byte word, 8-aligned, in the stub block
// (EcoStubBlock.h). Its stub jumps through it, compiled callers in other
// units load it with a plain aligned load, and the engine writes it: once
// when the function's unit is published (the lazy entry gives way to the
// tier-0 body) and once more if the unit is tiered up (the tier-1 body,
// HEAP_105). Every value a slot ever holds stays a valid entry of the
// function for the life of the engine, so a reader may see either side of a
// store; the two functions below only make each read and write one
// indivisible access with the ordering the engine's protocols name.
//
// The header includes nothing of LLVM or MLIR: the standalone ThreadSanitizer
// project (test/jit-tier-tsan) compiles it too.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_SLOT_H
#define ECO_JIT_SLOT_H

#include <atomic>
#include <cstdint>

namespace eco::jit {

// Returns what `slot` holds (an acquire load).
inline uint64_t slotLoad(const uint64_t *slot) {
    return std::atomic_ref<uint64_t>(*const_cast<uint64_t *>(slot)).load(std::memory_order_acquire);
}

// Makes `slot` hold `body` (one release store).
inline void slotStore(uint64_t *slot, uint64_t body) {
    std::atomic_ref<uint64_t>(*slot).store(body, std::memory_order_release);
}

} // namespace eco::jit

#endif // ECO_JIT_SLOT_H
