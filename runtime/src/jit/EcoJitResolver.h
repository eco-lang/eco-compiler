//===- EcoJitResolver.h - The lazy JIT's resolver entry -------------------===//
//
// A call to a function whose unit is not published yet goes stub -> lazy
// entry -> `__eco_jit_resolver` (host assembly with a frame record and CFI,
// EcoJitResolver.cpp), which saves the argument registers and calls
// `eco_jit_resolve(i)` on the mutator. That asks the current `ResolveTarget`
// (the running lazy engine) for the body of function `i`, waiting while a
// compile thread lowers and links its unit, and the resolver then jumps to
// the body with the caller's arguments (plans/eco-run-jit-05-lazy-engine.md,
// Design 8, HEAP_102).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_RESOLVER_H
#define ECO_JIT_RESOLVER_H

#include <cstdint>

extern "C" {
// The resolver (assembly; not callable from C). Its code is
// [__eco_jit_resolver, __eco_jit_resolver_end).
void __eco_jit_resolver();
void __eco_jit_resolver_end();
// Called by the resolver with the function index the lazy entry loaded;
// returns the body to jump to.
void *eco_jit_resolve(uint32_t index);
}

namespace eco::jit {

/**
 * What `eco_jit_resolve` serves: the lazy engine, or a test's stand-in.
 */
struct ResolveTarget {
    virtual ~ResolveTarget() = default;
    // Returns the body address of function `i`, after its unit is published.
    virtual void *resolve(uint32_t i) = 0;
    // A unit's initialiser called function `i` through its stub on a compile
    // thread (Design 5): fails the unit at once instead of deadlocking.
    [[noreturn]] virtual void failFromInitialiser(uint32_t i) = 0;
};

// Makes `target` the one `eco_jit_resolve` serves; null clears it. Returns
// false (and changes nothing) when another target is set and `target` is not
// null.
bool setResolveTarget(ResolveTarget *target);
// Returns the current target, or null.
ResolveTarget *currentResolveTarget();

// Whether the calling thread is a compile thread (set for the duration of a
// unit's work).
bool onCompileThread();
// Marks the calling thread as a compile thread (or not) while it is alive.
void setOnCompileThread(bool on);

// Executes a core-serialising instruction (x86-64 `cpuid`, arm64 `isb`), so
// that the calling thread runs the bytes other threads wrote (Design 9,
// "Coherence").
void serializeInstructionStream();

} // namespace eco::jit

#endif // ECO_JIT_RESOLVER_H
