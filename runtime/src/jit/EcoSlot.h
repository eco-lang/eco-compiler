//===- EcoSlot.h - Reading and writing a function's slot ------------------===//
//
// The JIT can change which code a function runs while another thread may be
// calling it. The address of the function's current code is kept in one word of
// memory, its *slot*, and this header holds the two operations with which C++
// code reads and writes a slot that another thread may be using.
//
// A slot is 8 bytes, 8-aligned, and lies in the stub block (`StubBlock`). The function's stub, which is its fixed
// public address, jumps through the slot, and direct calls from other units load the slot and call the address they
// find. (A function's *unit* is what the JIT compiles in one piece: the function, and sometimes others with it.)
// Compiled code reads the slot with plain aligned loads, not with the functions below.
//
// A slot first holds the function's lazy entry, which leads to the code that
// waits for the function to be compiled. The engine stores the address of the
// compiled body when it publishes the function's unit, which makes the unit's
// compiled code reachable, and may store another when it compiles the unit again
// at a higher level (tier 1). Each of these addresses stays a valid way to enter
// the function for the life of the engine. A reader may therefore see the value
// from before or after a store, and either is correct. What it must not see is a
// mixture of the two, so each function here makes one indivisible access. The
// loads in compiled code are indivisible too, because an aligned 8-byte load is
// on x86-64 and arm64.
//
// The store alone does not make new code safe to run. The engine publishes a
// unit only while the thread that runs the program is waiting or has not
// started. When it later replaces the code, that thread may be running compiled
// code, and the steps that `CoreSync` describes must come before the store.
//
// The header includes nothing of LLVM or MLIR. The standalone ThreadSanitizer
// project, test/jit-tier-tsan, compiles it too.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_SLOT_H
#define ECO_JIT_SLOT_H

#include <atomic>
#include <cstdint>

namespace eco::jit {

/// Returns the address that `slot` holds, read with one atomic acquire load. If
/// it was put there by `slotStore`, the caller also sees everything the storing
/// thread wrote before that store.
///
/// `slot` must not be null and must be 8-aligned. Other threads may load and
/// store the slot at the same time.
inline uint64_t slotLoad(const uint64_t *slot) {
    // `std::atomic_ref<uint64_t>` takes only a non-const object. The load does not write to it.
    return std::atomic_ref<uint64_t>(*const_cast<uint64_t *>(slot)).load(std::memory_order_acquire);
}

/// Makes `slot` hold `body`, the address of code for the slot's function, with
/// one atomic release store.
///
/// The code at `body` must be ready to run before the call. `slot` must not be
/// null and must be 8-aligned. Other threads may load the slot at the same time,
/// and may go on using the address it held before, so that address must stay
/// valid.
inline void slotStore(uint64_t *slot, uint64_t body) {
    std::atomic_ref<uint64_t>(*slot).store(body, std::memory_order_release);
}

} // namespace eco::jit

#endif // ECO_JIT_SLOT_H
