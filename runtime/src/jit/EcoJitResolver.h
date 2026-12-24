//===- EcoJitResolver.h - The lazy JIT's resolver entry -------------------===//
//
// The lazy JIT can leave a function uncompiled until something calls it. This
// component takes that first call, has the function's code made, and lets the
// call go on as if the code had been there all along.
//
// Until a function's slot is pointed at its body, a call through its stub or its
// slot arrives at its lazy entry, which loads the function's index in the program
// into a scratch register and jumps here (`EcoStubBlock.h` describes all three).
// What it jumps to is the *resolver*, `__eco_jit_resolver`, a routine in
// assembly. The resolver saves the registers that carry the call's arguments,
// calls `eco_jit_resolve` with the index to get the address of the function's
// body, restores the registers and jumps to the body. The body then returns
// straight to the original caller.
//
// The resolver does not know how code is made. `eco_jit_resolve` asks the
// *resolve target*, the one `ResolveTarget` that is set for the process. The lazy
// engine is one, and a test can set another.
//
// The thread that made the call waits in `eco_jit_resolve` until the body is
// ready. With the lazy engine, other threads, its *compile threads*, make the
// code. Waiting is wrong for one kind of caller. A compile thread runs the
// initialisers of the code it links, and if one of them calls a function whose
// slot does not yet point at its body, waiting could deadlock, because the wait
// may be for that same thread. So compile threads mark themselves with
// `setOnCompileThread`, and a call from a marked thread ends the run instead of
// waiting.
//
// The resolver exists for x86-64 ELF and for arm64 Mach-O. The arm64 form is
// unverified. On any other target `__eco_jit_resolver` is an ordinary function
// that prints a message to stderr and ends the process with status 125.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_RESOLVER_H
#define ECO_JIT_RESOLVER_H

#include <cstdint>

extern "C" {
/// Gets the body of the function whose index is in `r11d` (x86-64) or `w17`
/// (arm64), and enters it with the caller's arguments and return address.
///
/// It must be entered by a jump, with the stack and the argument registers as the
/// original call left them, so C++ code can take its address but must not call
/// it. Of the registers that a call may change, it keeps for the body the integer
/// and vector argument registers, the vector ones only in their low 128 bits,
/// together with `rax` and `r10` on x86-64 and `x8` on arm64. The slot of a
/// function that takes a wider vector must therefore point at its body before the
/// function is called (`IndexedFunction::lazyCallable`).
void __eco_jit_resolver();
/// Marks the end of the resolver's code, which is [`__eco_jit_resolver`,
/// `__eco_jit_resolver_end`). Only the address is meant to be used. On a target
/// that has no resolver the two addresses are unrelated.
void __eco_jit_resolver_end();
/// Returns the address of the body of function `index`, as the resolve target's
/// `resolve` gives it, and blocks for as long as that does. The resolver calls it.
///
/// If no target is set, it prints a message to stderr and ends the process with
/// status 125. If the calling thread is marked as a compile thread, it calls the
/// target's `failFromInitialiser` instead, and so does not return.
void *eco_jit_resolve(uint32_t index);
}

namespace eco::jit {

/// The provider of function bodies that `eco_jit_resolve` asks.
///
/// Both functions are called on the thread that made the call, while the
/// resolver's frame is on its stack. That frame holds the call's arguments, which
/// may be references to Elm heap objects, and no stack map lists them. An
/// implementation must therefore not allocate on the Elm heap or do anything else
/// that may start a collection on that thread.
///
/// `setResolveTarget` says how long a target must live.
struct ResolveTarget {
    virtual ~ResolveTarget() = default;
    /// Returns the address of function `i`'s body, waiting for the code to be made
    /// if necessary.
    ///
    /// The caller jumps to the address at once. So the result must not be null, the
    /// code must be ready to run on the calling thread (which may take a
    /// `serializeInstructionStream`), and it must stay valid for as long as it can
    /// run. An implementation that cannot provide the body must not return.
    virtual void *resolve(uint32_t i) = 0;
    /// Reports that an initialiser, running on a compile thread, called function
    /// `i` before the function's slot pointed at its body, and ends the run. An
    /// implementation must not wait for a compile thread's work, which may be the
    /// calling thread's own.
    [[noreturn]] virtual void failFromInitialiser(uint32_t i) = 0;
};

/// Makes `target` the process's resolve target, or clears the target if `target`
/// is null.
///
/// Returns false and changes nothing if `target` is not null and a target is
/// already set, even the same one. Clearing always succeeds, whoever set the
/// target. The pointer is kept, so `target` must stay alive until it has been
/// cleared and no thread is still using it. Clearing does not wait for a call of
/// `resolve` that is in progress. May be called from several threads at once.
bool setResolveTarget(ResolveTarget *target);
/// Returns the process's resolve target, or null if none is set. The pointer is
/// valid for as long as whoever set the target keeps it alive. May be called while
/// another thread sets or clears the target.
ResolveTarget *currentResolveTarget();

/// Returns whether the calling thread is marked as a compile thread, as the last
/// `setOnCompileThread` on this thread left it. A thread starts unmarked.
bool onCompileThread();
/// Marks the calling thread as a compile thread, or removes the mark if `on` is
/// false. The mark stays until the next call on this thread. Calls do not nest:
/// one call with false removes the mark, however many set it.
void setOnCompileThread(bool on);

/// Executes a core-serialising instruction (`cpuid` on x86-64, `isb` on arm64), one
/// after which the calling thread's core fetches instructions afresh.
///
/// A thread that has waited for another thread to write code calls this before it
/// runs that code. For code published while the thread is running, see
/// `CoreSync`. The call must come after the calling thread has learned that the
/// code is finished, for example through a lock or an acquire load. It affects
/// only the calling thread, and does not make the instruction cache coherent,
/// which is left to the writer of the code. It does nothing on other
/// architectures, or on arm64 if the compiler does not define `__aarch64__`.
void serializeInstructionStream();

} // namespace eco::jit

#endif // ECO_JIT_RESOLVER_H
