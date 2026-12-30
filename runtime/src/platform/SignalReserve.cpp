// The reserved signals are kept as two words of bits, one bit for each signal number below 128. A bit is
// set by one atomic operation and never cleared. A reader therefore needs only an atomic load, which is
// what allows `eco_signal_reserved` to be called from a signal handler.

#include "SignalReserve.hpp"

#include <atomic>
#include <cerrno>
#include <cstdint>

namespace {

static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "eco_signal_reserved must be async-signal-safe");

// Bit `signo % 64` of word `signo / 64` is set when `signo` is reserved.
std::atomic<uint64_t> gReserved[2];

// Returns whether `signo` has a bit in `gReserved`. Bit 0 of the first word is unused, as 0 is no signal.
bool inTable(int signo) { return signo > 0 && signo < 128; }

// Returns whether `signo` is reserved. A number without a bit is not.
bool isReserved(int signo) {
    return inTable(signo) &&
           (gReserved[signo / 64].load(std::memory_order_acquire) >> (signo % 64)) & 1u;
}

} // namespace

extern "C" int eco_signal_reserved(int signo) { return isReserved(signo) ? 1 : 0; }

// Without real-time signals every reservation is refused, so the other functions have no signal to act on.
#if defined(_WIN32) || !defined(SIGRTMIN) || !defined(SIGRTMAX)

extern "C" int eco_signal_reserve(int) { return ENOSYS; }

#if !defined(_WIN32)
namespace eco::platform {
void addReservedSignals(sigset_t &) {}
void ignoreReservedSignalsForExec(ReservedExecState &saved) { saved.count = 0; }
void restoreReservedSignalsAfterFailedExec(const ReservedExecState &) {}
} // namespace eco::platform
#endif

#else

extern "C" int eco_signal_reserve(int signo) {
    // `SIGRTMIN` and `SIGRTMAX` can be function calls, so the range is known only at run time.
    if (!inTable(signo) || signo < SIGRTMIN || signo > SIGRTMAX) return EINVAL;
    if (isReserved(signo)) return 0;
    struct sigaction cur {};
    if (::sigaction(signo, nullptr, &cur) != 0) return EINVAL;
    // `sa_handler` and `sa_sigaction` share their storage, so this also finds a handler that was
    // installed with `SA_SIGINFO`.
    if (cur.sa_handler != SIG_DFL && cur.sa_handler != SIG_IGN) return EBUSY;
    gReserved[signo / 64].fetch_or(uint64_t{1} << (signo % 64), std::memory_order_release);
    return 0;
}

namespace eco::platform {

void addReservedSignals(sigset_t &set) {
    for (int w = 0; w < 2; ++w) {
        uint64_t bits = gReserved[w].load(std::memory_order_acquire);
        for (int b = 0; bits != 0; ++b, bits >>= 1)
            if (bits & 1u) sigaddset(&set, w * 64 + b);
    }
}

void ignoreReservedSignalsForExec(ReservedExecState &saved) {
    saved.count = 0;
    struct sigaction ign {};
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    for (int w = 0; w < 2; ++w) {
        uint64_t bits = gReserved[w].load(std::memory_order_acquire);
        for (int b = 0; bits != 0; ++b, bits >>= 1) {
            if (!(bits & 1u) || saved.count == ReservedExecState::kMax) continue;
            const int signo = w * 64 + b;
            if (::sigaction(signo, &ign, &saved.old[saved.count]) != 0) continue;
            saved.signo[saved.count++] = signo;
        }
    }
}

void restoreReservedSignalsAfterFailedExec(const ReservedExecState &saved) {
    for (int i = 0; i < saved.count; ++i)
        ::sigaction(saved.signo[i], &saved.old[i], nullptr);
}

} // namespace eco::platform

#endif
