//===- MVarExports.cpp - C-linkage exports for MVar module ----------------===//

#include "KernelExports.h"
#include <cstring>
#include "KernelHelpers.hpp"
#include "MVar.hpp"
#include "TaskBinding.hpp"
#include "allocator/HeapHelpers.hpp"

using namespace Eco::Kernel;
using Elm::HPtr;

// Creates an empty MVar and returns a Task succeeding with its id. As the binding body of `MVar.new`, it
// runs each time that Task is run, so one Task value, shared or cached in a memoized CAF slot, yields a
// fresh MVar each time.
static Elm::HPointer mvarNewBody(Elm::HPointer /*captured*/) {
    int64_t id = MVar::newEmpty();
    // Task Never Int with the id stored unboxed in Task.value.
    return succeedInt(id);
}

extern "C" {

HPtr Eco_Kernel_MVar_new() {
    ECO_KERNEL_GUARD(
        return HPtr::fromBits(Export::encode(
            makeBinding<mvarNewBody>(Elm::alloc::unit())));
    )
}

HPtr Eco_Kernel_MVar_read(uint64_t id) {
    ECO_KERNEL_GUARD( return HPtr::fromBits(MVar::read(id)); )
}

HPtr Eco_Kernel_MVar_take(uint64_t id) {
    ECO_KERNEL_GUARD( return HPtr::fromBits(MVar::take(id)); )
}

HPtr Eco_Kernel_MVar_put(uint64_t id, HPtr value) {
    ECO_KERNEL_GUARD( return HPtr::fromBits(MVar::put(id, value.toBits(), 0)); )
}

// Per-instance variants: the MVar holds the primitive raw with its kind (plans/primitive-boxing-elimination.md
// step 6b), so nothing is boxed here.
HPtr Eco_Kernel_MVar_put_Int(uint64_t id, int64_t value) {
    ECO_KERNEL_GUARD( return HPtr::fromBits(MVar::put(id, static_cast<uint64_t>(value), 1)); )
}

HPtr Eco_Kernel_MVar_put_Float(uint64_t id, double value) {
    ECO_KERNEL_GUARD( uint64_t bits; std::memcpy(&bits, &value, sizeof bits); return HPtr::fromBits(MVar::put(id, bits, 2)); )
}

// The Char (a code point) arrives as uint64_t, and only its low 32 bits are used.
HPtr Eco_Kernel_MVar_put_Char(uint64_t id, uint64_t value_raw) {
    ECO_KERNEL_GUARD( return HPtr::fromBits(MVar::put(id, value_raw & 0xFFFFFFFFu, 3)); )
}

HPtr Eco_Kernel_MVar_drop(uint64_t id) {
    ECO_KERNEL_GUARD( return HPtr::fromBits(MVar::drop(id)); )
}

extern "C" void Eco_Kernel_MVar_register_gc_roots() {
    MVar::registerGcRootScanner();
}

} // extern "C"

// elm-kernel's hook that registers the scanner for its Order values, defined in its core Utils exports. Off
// Windows it is declared weak, so the aggregate hook below still links without elm-kernel, and the address test
// there skips it. clang-cl turns a weak declaration into a weak definition that lld-link reports as a duplicate
// under /WHOLEARCHIVE, so on Windows the declaration is strong, and the runtime's
// `eco_order_weak_stub_win32.cpp` supplies a no-op default through /alternatename when no real definition is linked.
#if defined(_WIN32)
extern "C" void Eco_Kernel_Order_register_gc_roots();
#else
extern "C" __attribute__((weak)) void Eco_Kernel_Order_register_gc_roots();
#endif

// The aggregate GC root hook every native program calls once its allocator is up: eco_entry.cpp and eco_embed.cpp
// pass it as `ProgramHooks::registerKernelGcRoots` to `eco::runProgram`, and EcoRunner.cpp calls it from the hook
// it passes (runtime/src/platform/ProgramStart.hpp). It lived with Eco.Runtime's saved state until that module was removed
// (plans/compiler-io-on-eco-system.md); MVar is now the only eco/kernel module that keeps values off the heap.
extern "C" void Eco_Kernel_register_all_gc_roots() {
    Eco_Kernel_MVar_register_gc_roots();
    if (Eco_Kernel_Order_register_gc_roots)
        Eco_Kernel_Order_register_gc_roots();
}
