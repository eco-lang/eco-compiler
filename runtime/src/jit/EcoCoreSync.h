//===- EcoCoreSync.h - The cross-core barrier before a slot redirect ------===//
//
// A tier-up links new code and then points slots at it while the mutator
// runs (HEAP_105). Before the first such store, every core that may be
// running a thread of the process has to pass a point after all of the
// publication's writes: the code bytes and their page protections, the stack
// map section, the unwind registration, the code map. `CoreSync` makes them:
// `membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE)` returns only once
// every running thread of the process has executed a full memory barrier and
// a core-serialising instruction, and every thread that is not running does
// so before it next runs user code. A mutator that then reads a redirected
// slot therefore fetches, walks and unwinds the new code as published.
//
// It also answers whether the public libunwind (the copy JIT FDEs are
// registered with) locks its FDE cache, which a link made beside a stack
// walk needs as well.
//
// Linux only. On other hosts nothing registers and the barrier must not be
// called. The header includes nothing of LLVM or MLIR (test/jit-tier-tsan
// compiles the source).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_CORE_SYNC_H
#define ECO_JIT_CORE_SYNC_H

namespace eco::jit {

/**
 * The process's registration for the cross-core barrier, and the barrier.
 * All functions are static and thread-safe; the state is one per process.
 */
class CoreSync {
public:
    // Registers the process for the barrier, once: asks the kernel which
    // `membarrier` commands it has and, if SYNC_CORE is among them, registers
    // the process's intent to use it. Returns whether the barrier can be used
    // (false where the kernel, a seccomp filter or the platform has none).
    // Later calls return the first call's result.
    static bool registerProcess();
    // Returns whether `registerProcess` ran and succeeded.
    static bool registered();
    // The barrier: returns after every thread of the process has passed a
    // full memory barrier and a core-serialising instruction, or will before
    // it next runs user code. Never blocks on another thread. The process
    // must be registered. A failure, which the kernel's contract excludes
    // after a successful registration, prints `[jit] FATAL: membarrier
    // failed ...` and aborts: redirecting without the barrier is not allowed.
    static void beforeRedirect();
    // Returns whether the public libunwind this binary links takes its
    // reader-writer lock around the FDE cache: the configure-time result
    // ECO_PUBLIC_UNWIND_LOCKED (cmake/LLVMLibunwind.cmake). False where it
    // was not checked.
    static bool publicUnwinderLocked();
};

} // namespace eco::jit

#endif // ECO_JIT_CORE_SYNC_H
