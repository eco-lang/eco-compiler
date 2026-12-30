//===- EcoCoreSync.cpp - The cross-core barrier before a slot redirect ----===//

#include "EcoCoreSync.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <mutex>

#if defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#if __has_include(<linux/membarrier.h>)
#include <linux/membarrier.h>
// Defined if the kernel's header, which names the `membarrier` commands, is installed.
#define ECO_HAVE_MEMBARRIER_HEADER 1
#endif
#endif

// 1 if the build recorded that the public libunwind locks its FDE cache. The main build defines it for
// this file: 1 if a check made at configure time found the lock, and otherwise 0, also where no check
// was made. A build that does not define it gets 0, the same as an unlocked cache.
#ifndef ECO_PUBLIC_UNWIND_LOCKED
#define ECO_PUBLIC_UNWIND_LOCKED 0
#endif

namespace eco::jit {

namespace {

#if defined(__linux__) && defined(SYS_membarrier)

// The `membarrier` commands used here. Without the kernel's header they are given by number; the
// numbers are part of the kernel's interface to programs.
#if defined(ECO_HAVE_MEMBARRIER_HEADER)
/// The command that returns the supported commands, as a mask of their values.
constexpr int kQuery = MEMBARRIER_CMD_QUERY;
/// The command that is the barrier. As a bit in the mask, it says that the barrier is supported.
constexpr int kSyncCore = MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE;
/// The command that registers the process for `kSyncCore`.
constexpr int kRegisterSyncCore = MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE;
#else
/// The command that returns the supported commands, as a mask of their values.
constexpr int kQuery = 0;
/// The command that is the barrier. As a bit in the mask, it says that the barrier is supported.
constexpr int kSyncCore = 1 << 5;
/// The command that registers the process for `kSyncCore`.
constexpr int kRegisterSyncCore = 1 << 6;
#endif

/// Issues the `membarrier` system call with `command` and no flags. Returns the kernel's result, or
/// -1 with `errno` set on failure.
///
/// The call is made by number, so no wrapper is needed from the C library.
long membarrier(int command) { return syscall(SYS_membarrier, command, 0, 0); }

#endif

/// The flag that limits the attempt to register to one per process.
std::once_flag gOnce;
/// Whether the attempt succeeded. Once true, it stays true.
std::atomic<bool> gRegistered{false};

} // namespace

bool CoreSync::registerProcess() {
#if defined(__linux__) && defined(SYS_membarrier)
    std::call_once(gOnce, [] {
        const long commands = membarrier(kQuery);
        if (commands < 0 || (commands & kSyncCore) == 0)
            return;
        if (membarrier(kRegisterSyncCore) == 0)
            gRegistered.store(true, std::memory_order_release);
    });
#endif
    return registered();
}

bool CoreSync::registered() { return gRegistered.load(std::memory_order_acquire); }

void CoreSync::beforeRedirect() {
#if defined(__linux__) && defined(SYS_membarrier)
    if (registered() && membarrier(kSyncCore) == 0)
        return;
    const int e = registered() ? errno : 0;
    std::fprintf(stderr,
                 registered() ? "[jit] FATAL: membarrier failed (errno %d) (HEAP_105)\n"
                              : "[jit] FATAL: membarrier used before it was registered (%d) (HEAP_105)\n",
                 e);
#else
    std::fprintf(stderr, "[jit] FATAL: no cross-core barrier on this platform (HEAP_105)\n");
#endif
    std::fflush(nullptr);
    std::abort();
}

bool CoreSync::publicUnwinderLocked() { return ECO_PUBLIC_UNWIND_LOCKED != 0; }

} // namespace eco::jit
