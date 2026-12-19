// The reserved-signal table (SYS_013); the header says who reserves a signal and why.
//
// The table is two words of bits, one bit per signal number below 128, set once and never cleared,
// so a reader needs one atomic load and no lock.

#include "SignalReserve.hpp"

#include <atomic>
#include <cerrno>
#include <cstdint>

namespace {

static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "eco_signal_reserved must be async-signal-safe");

// Bit `signo % 64` of word `signo / 64` is set when `signo` is reserved.
std::atomic<uint64_t> gReserved[2];

// Whether `signo` has a bit in the table.
bool inTable(int signo) { return signo > 0 && signo < 128; }

bool isReserved(int signo) {
    return inTable(signo) &&
           (gReserved[signo / 64].load(std::memory_order_acquire) >> (signo % 64)) & 1u;
}

} // namespace

extern "C" int eco_signal_reserved(int signo) { return isReserved(signo) ? 1 : 0; }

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
    // SIGRTMIN and SIGRTMAX are function calls in glibc and musl: the range is known at run time only.
    if (!inTable(signo) || signo < SIGRTMIN || signo > SIGRTMAX) return EINVAL;
    if (isReserved(signo)) return 0;
    struct sigaction cur {};
    if (::sigaction(signo, nullptr, &cur) != 0) return EINVAL;
    // With SA_SIGINFO the handler is read through sa_sigaction; SIG_DFL and SIG_IGN are stored in
    // the same word, so one comparison through sa_handler covers both forms.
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
