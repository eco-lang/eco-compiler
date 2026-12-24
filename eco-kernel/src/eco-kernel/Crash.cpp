//===- Crash.cpp - Crash kernel module implementation ---------------------===//

#include "Crash.hpp"
#include "KernelHelpers.hpp"
#include "allocator/RuntimeExports.h"
#include <cstdio>
#include <cstdlib>
// Some C libraries, such as musl, have no <execinfo.h>. The stand-ins below then take the place of its functions.
#if defined(__has_include) && __has_include(<execinfo.h>)
#  include <execinfo.h>
#else
/// Captures no frames and returns 0, the number captured.
[[maybe_unused]] static inline int backtrace(void**, int) { return 0; }
/// Returns a null pointer in place of an array with a description of each frame.
[[maybe_unused]] static inline char** backtrace_symbols(void* const*, int) { return nullptr; }
/// Writes nothing.
[[maybe_unused]] static inline void backtrace_symbols_fd(void* const*, int, int) {}
#endif

namespace Eco::Kernel::Crash {

uint64_t crash(uint64_t message) {
    std::string msg = toString(message);
    fprintf(stderr, "Eco crash: %s\n", msg.c_str());
    {
        void* bt[64];
        int n = backtrace(bt, 64);
        fprintf(stderr, "Backtrace (%d frames):\n", n);
        backtrace_symbols_fd(bt, n, fileno(stderr));
        std::fflush(stderr);
    }
    // Not `exit`: on Windows it kills the service threads, and can then hang on a lock that one of them held.
    eco_terminate_process(1);
}

} // namespace Eco::Kernel::Crash
