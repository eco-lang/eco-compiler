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
#define ECO_HAVE_MEMBARRIER_HEADER 1
#endif
#endif

#ifndef ECO_PUBLIC_UNWIND_LOCKED
#define ECO_PUBLIC_UNWIND_LOCKED 0
#endif

namespace eco::jit {

namespace {

#if defined(__linux__) && defined(SYS_membarrier)

// The commands, from the kernel's header where the C library ships it, else
// the uapi values (include/uapi/linux/membarrier.h; they never change).
#if defined(ECO_HAVE_MEMBARRIER_HEADER)
constexpr int kQuery = MEMBARRIER_CMD_QUERY;
constexpr int kSyncCore = MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE;
constexpr int kRegisterSyncCore = MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE;
#else
constexpr int kQuery = 0;
constexpr int kSyncCore = 1 << 5;
constexpr int kRegisterSyncCore = 1 << 6;
#endif

// The system call itself: the C library's wrapper is not everywhere (musl).
long membarrier(int command) { return syscall(SYS_membarrier, command, 0, 0); }

#endif

std::once_flag gOnce;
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
