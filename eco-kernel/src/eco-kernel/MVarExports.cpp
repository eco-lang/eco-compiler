//===- MVarExports.cpp - C-linkage exports for MVar module ----------------===//
//
// Elm code compiled to native code reaches the MVar kernel functions through C symbols with fixed argument types. This
// file defines those symbols, and `KernelExports.h` holds their contracts. MVars are the one-place mailboxes that
// `MVar.hpp` implements.
//
// An MVar can hold any Elm value. An Int, Float or Char is stored as its own bits, not in a heap object, so `MVar::put`
// takes 64 bits and a *kind* that says how to read them: 0 for a heap value or embedded constant, 1 for an Int, 2 for a
// Float and 3 for a Char. Each `put` symbol here turns its argument into those bits and supplies the kind.
//
// The file also defines the hook that registers the garbage collector roots of all of `eco/kernel`. It is here because
// MVar is the only `eco/kernel` module that keeps Elm values outside the Elm heap.
//
//===----------------------------------------------------------------------===//

#include "KernelExports.h"
#include <cstring>
#include "KernelHelpers.hpp"
#include "MVar.hpp"
#include "TaskBinding.hpp"
#include "allocator/HeapHelpers.hpp"

using namespace Eco::Kernel;
using Elm::HPtr;

/// Creates an empty MVar and returns a Task that succeeds with its id. A GC point. The argument is not used.
///
/// This is the body of the Task that `Eco_Kernel_MVar_new` returns, so it is called each time that Task runs. The MVar
/// must be created here and not when the Task is made: `Eco.MVar.new` is a constant in Elm, so one Task value may be
/// run many times, and each run must give a different MVar.
static Elm::HPointer mvarNewBody(Elm::HPointer /*captured*/) {
    int64_t id = MVar::newEmpty();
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

// The `put` symbols for an Int, a Float and a Char. None of them makes a heap object for the value: the MVar holds the
// bits themselves.

HPtr Eco_Kernel_MVar_put_Int(uint64_t id, int64_t value) {
    ECO_KERNEL_GUARD( return HPtr::fromBits(MVar::put(id, static_cast<uint64_t>(value), 1)); )
}

HPtr Eco_Kernel_MVar_put_Float(uint64_t id, double value) {
    ECO_KERNEL_GUARD( uint64_t bits; std::memcpy(&bits, &value, sizeof bits); return HPtr::fromBits(MVar::put(id, bits, 2)); )
}

// The mask is needed because a stored Char must have zeros in its upper 32 bits, and the argument may not.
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

// elm-kernel's hook for any roots of its `Order` values. They need none, so elm-kernel's definition does nothing.
//
// Off Windows the declaration is weak, and the address is null if the program was linked without a definition. On
// Windows it is an ordinary declaration, because clang-cl's weak declarations can lead to duplicate-symbol errors from
// lld-link under /WHOLEARCHIVE. A Windows binary therefore needs a definition: elm-kernel's, or the fallback in the
// runtime's `eco_order_weak_stub_win32.cpp`, which also does nothing.
#if defined(_WIN32)
extern "C" void Eco_Kernel_Order_register_gc_roots();
#else
extern "C" __attribute__((weak)) void Eco_Kernel_Order_register_gc_roots();
#endif

extern "C" void Eco_Kernel_register_all_gc_roots() {
    Eco_Kernel_MVar_register_gc_roots();
    // Null when the weak declaration above has no definition. On Windows the test always passes.
    if (Eco_Kernel_Order_register_gc_roots)
        Eco_Kernel_Order_register_gc_roots();
}
