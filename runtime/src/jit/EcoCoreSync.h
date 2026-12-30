//===- EcoCoreSync.h - The cross-core barrier before a slot redirect ------===//
//
// The JIT can replace a function's code while the program runs. It writes the
// new code to memory and then stores its address in a word that running code
// jumps through, such as the function's slot. An ordinary release store is not
// enough for that: a core may already have fetched stale instructions from the
// new code's addresses, and memory ordering does not make it fetch them again.
// A thread must also execute a *core-serialising instruction*, one after which
// its core fetches instructions afresh, before it runs the new code.
//
// `CoreSync` makes the other threads of the process do this, on behalf of the
// thread that publishes the code. It uses the Linux system call `membarrier`,
// with the command that covers memory order and core serialisation together. The
// publisher must keep to this order:
//
// 1. Finish every write that the new code depends on: the code bytes, the
//    protection of their pages, and the records that describe the code to stack
//    walks, unwinding and crash reports. Also make the instruction cache
//    coherent for the new code, which `CoreSync` leaves to the publisher.
// 2. Call `CoreSync::beforeRedirect`.
// 3. Store the address of the new code with one atomic store, because other
//    threads may be reading the word.
//
// Another thread that reads the new address then finds the code and its records
// as they were finished in step 1.
//
// The kernel accepts the command only from a process that has registered for it,
// so registration comes first and tells whether the barrier can be used at all.
// Without Linux's `membarrier` registration fails, and `beforeRedirect` aborts.
//
// Publishing beside a running thread has one more need, which `CoreSync` only
// reports on. The new code's unwind data is registered with the public
// libunwind, the copy that C++ exceptions use, while another thread may be
// looking up a frame in it. That is safe only if this libunwind locks its cache
// of FDEs (frame description entries, the records that say how to unwind a
// function).
//
// The component uses nothing of LLVM or MLIR. The standalone ThreadSanitizer
// project, test/jit-tier-tsan, compiles its source directly.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_CORE_SYNC_H
#define ECO_JIT_CORE_SYNC_H

namespace eco::jit {

/// The process's registration for the cross-core barrier, and the barrier
/// itself.
///
/// There is one registration per process, so all functions are static. Each may
/// be called from any thread, also while other threads call them.
class CoreSync {
public:
    /// Registers the process for the barrier, and returns whether the barrier can
    /// be used.
    ///
    /// Only the first call asks the kernel. A call made meanwhile on another
    /// thread waits for it, and later calls return the same result. The result is
    /// false if the platform or the kernel does not have the barrier, or if the
    /// system call is refused, for example by a seccomp filter.
    static bool registerProcess();

    /// Returns whether `registerProcess` has registered the process. False can
    /// also mean that it has not been called yet.
    static bool registered();

    /// Makes every other thread of the process ready to run code that the caller
    /// has just written.
    ///
    /// On return, each of them that is running has passed a full memory barrier
    /// and a core-serialising instruction. One that is not running needs no
    /// barrier, and executes a core-serialising instruction before it next runs
    /// user code.
    ///
    /// The caller must have finished all writes that the new code depends on, and
    /// must have made the instruction cache coherent for that code. It must store
    /// the code's address only after this returns, with one atomic store. The
    /// process must be registered. If it is not, or if the system call fails, this
    /// prints a message to standard error and aborts, because redirecting without
    /// the barrier could make a thread run stale instructions.
    static void beforeRedirect();

    /// Returns whether the build recorded that the public libunwind locks its FDE
    /// cache. False can also mean that this was not checked.
    static bool publicUnwinderLocked();
};

} // namespace eco::jit

#endif // ECO_JIT_CORE_SYNC_H
