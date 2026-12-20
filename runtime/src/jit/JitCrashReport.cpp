//===- JitCrashReport.cpp - eco-run's crash report ------------------------===//
//
// plans/eco-run-jit-15-tooling-and-release.md, D6; SYS_011 EcoRunCrashReport.
//
// The first thread that crashes writes the report, then restores the previous
// action and raises the signal again, so the process ends by that signal
// (through 02's GC-statistics handler when the build has one). A thread that
// crashes while the report is being written waits for it (bounded), so the
// report is whole and the first crash decides how the process ends. A fault
// inside the handler, where the signal is blocked, makes the kernel end the
// process by that signal at once. Everything is async-signal-safe: `write`,
// `nanosleep`, `syscall(SYS_gettid)` and loads of memory that is never freed
// (the stack slots, the JIT code map, the runtime index), with a formatting
// routine of its own. The crashing thread's slot is found by its kernel
// thread id on Linux (by its stack pointer elsewhere). The backtrace follows
// frame records, reading only words in [sp, hi) of a stack registered in
// advance, so it cannot fault; a stub or a function's first byte has no
// frame, so there the caller comes from the word at sp. It never reads a
// thread_local: on macOS the first access of one may allocate.
//
//===----------------------------------------------------------------------===//

#include "JitCrashReport.h"

#if !defined(_WIN32)

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstring>

#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__APPLE__)
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif

#include "EcoTiering.h"
#include "JitCodeMap.h"
#include "JitSymbolTable.h"

namespace eco::run {
namespace {

#if defined(__aarch64__) || defined(__arm64__)
constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP};
#else
constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
#endif

constexpr int kMaxStackSlots = 64;     // 0 main, 1 program, 2-63 compile threads
constexpr int kProgramSlot = 1;
constexpr int kFirstCompileSlot = 2;
constexpr size_t kAltStackBytes = 64 * 1024;
constexpr int kMaxFrames = 128;
constexpr uintptr_t kOverflowBelow = 1024 * 1024;   // a fault this far below a stack is an overflow
constexpr uintptr_t kOverflowAbove = 64 * 1024;     // ... or this far above its low end
constexpr uintptr_t kNearestExportMax = 64 * 1024;  // farther from an export: "??"
constexpr size_t kMaxNameBytes = 200;
constexpr size_t kMaxSymbolBytes = 300;             // a frame's symbol name is cut here
constexpr uintptr_t kLowestCode = 64 * 1024;        // a return address below this is not one
constexpr int kReportWaitMs = 5000;   // a second crashing thread waits this long for the report
constexpr int kEndWaitMs = 1000;      // ... and then this long for the first signal to end it

// StackSlot::kind
constexpr int kKindNone = 0;
constexpr int kKindMain = 1;
constexpr int kKindProgram = 2;
constexpr int kKindCompile = 3;

// StackSlot::loweringKind
constexpr uint8_t kLoweringDemand = static_cast<uint8_t>(CrashLoweringKind::Demand);

// The report's word for a lowering kind, or null for a demand lowering (no
// mark). Constant strings only: called from the signal handler.
const char *loweringMark(uint8_t kind) {
    switch (static_cast<CrashLoweringKind>(kind)) {
    case CrashLoweringKind::Speculative:
        return "speculative";
    case CrashLoweringKind::TierUp:
        return "tier-up";
    case CrashLoweringKind::Demand:
        break;
    }
    return nullptr;
}

static_assert(std::atomic<uintptr_t>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);
static_assert(std::atomic<uint8_t>::is_always_lock_free);
static_assert(std::atomic<int>::is_always_lock_free);
static_assert(std::atomic<size_t>::is_always_lock_free);
static_assert(std::atomic<const char *>::is_always_lock_free);
static_assert(std::atomic<long>::is_always_lock_free);

/**
 * One registered thread stack.
 */
struct StackSlot {
    std::atomic<uintptr_t> lo{0}, hi{0};
    std::atomic<long> tid{0};   // the kernel thread id on Linux; 0 elsewhere
    std::atomic<int> kind{kKindNone};
    std::atomic<const char *> lowering{nullptr};   // compile threads: the unit's head, or null
    // compile threads: a CrashLoweringKind, why `lowering` is being lowered
    std::atomic<uint8_t> loweringKind{0};
    std::atomic<bool> parked{false};
    char parkedReason[160] = {};
    std::atomic<bool> used{false};
    void *altStack = nullptr;   // mmap'ed; touched only by the slot's own thread
};

/**
 * One exported runtime entry point, for frames outside JIT code.
 */
struct IndexEntry {
    uintptr_t addr;
    const char *name;
};

struct sigaction gPrev[NSIG];
std::atomic<bool> gInstalled{false};
std::atomic<bool> gGuestStarted{false};
std::atomic<bool> gReporting{false};
std::atomic<bool> gReportDone{false};
char gProgramName[256] = "program";
StackSlot gStacks[kMaxStackSlots];
alignas(16) char gMainAltStack[kAltStackBytes];
std::atomic<const IndexEntry *> gIndex{nullptr};
std::atomic<size_t> gIndexCount{0};

// The registered slot of the calling thread; read only by the registering
// functions, never by the handler.
thread_local int tSlot = -1;

/**
 * One line of the report, formatted without the C library and written with
 * one `write`. Text past the buffer is dropped; the line always ends with its
 * newline (`flush` adds it when the text did not fit).
 */
struct Line {
    static constexpr size_t kText = 511;   // the last byte is kept for the newline
    char buf[kText + 1];
    size_t n = 0;

    void str(const char *s) {
        while (*s && n < kText)
            buf[n++] = *s++;
    }
    // At most `max` bytes of `s`, up to its NUL.
    void strMax(const char *s, size_t max) {
        for (size_t i = 0; i < max && s[i] && n < kText; ++i)
            buf[n++] = s[i];
    }
    void hex(uint64_t v, int minDigits = 1) {
        char t[16];
        int k = 0;
        do {
            t[k++] = "0123456789abcdef"[v & 15];
            v >>= 4;
        } while (v && k < 16);
        while (k < minDigits && k < 16)
            t[k++] = '0';
        while (k > 0 && n < kText)
            buf[n++] = t[--k];
    }
    void dec(uint64_t v) {
        char t[20];
        int k = 0;
        do {
            t[k++] = static_cast<char>('0' + v % 10);
            v /= 10;
        } while (v && k < 20);
        while (k > 0 && n < kText)
            buf[n++] = t[--k];
    }
    void flush() {
        if (n == 0 || buf[n - 1] != '\n')
            buf[n++] = '\n';   // n <= kText here, so it fits
        size_t off = 0;
        while (off < n) {
            const ssize_t w = ::write(2, buf + off, n - off);
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0)
                break;
            off += static_cast<size_t>(w);
        }
        n = 0;
    }
};

const char *signalName(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGABRT: return "SIGABRT";
    case SIGTRAP: return "SIGTRAP";
    default: return "SIGNAL";
    }
}

// The calling thread's stack bounds [lo, hi), or false. Not in the handler.
bool currentStackBounds(uintptr_t &lo, uintptr_t &hi) {
#if defined(__APPLE__)
    pthread_t self = pthread_self();
    const uintptr_t top = reinterpret_cast<uintptr_t>(pthread_get_stackaddr_np(self));
    const size_t size = pthread_get_stacksize_np(self);
    if (!top || !size)
        return false;
    lo = top - size;
    hi = top;
    return true;
#else
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) != 0)
        return false;
    void *addr = nullptr;
    size_t size = 0;
    const int rc = pthread_attr_getstack(&attr, &addr, &size);
    pthread_attr_destroy(&attr);
    if (rc != 0 || !addr || !size)
        return false;
    lo = reinterpret_cast<uintptr_t>(addr);
    hi = lo + size;
    return true;
#endif
}

// The calling thread's kernel thread id on Linux, 0 elsewhere. Async-signal-safe.
long currentThreadId() {
#if defined(__linux__)
    return static_cast<long>(::syscall(SYS_gettid));
#else
    return 0;
#endif
}

void registerStack(int slot, int kind) {
    uintptr_t lo = 0, hi = 0;
    if (!currentStackBounds(lo, hi))
        return;
    StackSlot &s = gStacks[slot];
    s.lowering.store(nullptr, std::memory_order_release);
    s.loweringKind.store(kLoweringDemand, std::memory_order_release);
    s.lo.store(lo, std::memory_order_release);
    s.hi.store(hi, std::memory_order_release);
    s.tid.store(currentThreadId(), std::memory_order_release);
    s.kind.store(kind, std::memory_order_release);
}

// Builds the sorted runtime index from 03's table (kEngineSymbols included:
// eco_jit_resolve and the resolver __eco_jit_resolver). Not in the handler.
void buildIndex() {
    if (gIndex.load(std::memory_order_acquire))
        return;
    using eco::jit::SymbolEntry;
    const struct {
        const SymbolEntry *entries;
        size_t count;
    } groups[] = {{eco::jit::kArchiveSymbols, eco::jit::kArchiveSymbolCount},
                  {eco::jit::kLibcSymbols, eco::jit::kLibcSymbolCount},
                  {eco::jit::kEngineSymbols, eco::jit::kEngineSymbolCount}};
    size_t n = 0;
    for (const auto &g : groups)
        for (size_t i = 0; i < g.count; ++i)
            n += g.entries[i].address != nullptr;
    auto *index = new IndexEntry[n ? n : 1];
    size_t k = 0;
    for (const auto &g : groups)
        for (size_t i = 0; i < g.count; ++i)
            if (g.entries[i].address)
                index[k++] = {reinterpret_cast<uintptr_t>(g.entries[i].address), g.entries[i].name};
    std::sort(index, index + k, [](const IndexEntry &a, const IndexEntry &b) {
        return a.addr < b.addr;
    });
    gIndexCount.store(k, std::memory_order_release);
    gIndex.store(index, std::memory_order_release);
}

// The index entry at or below `pc`, or null.
const IndexEntry *nearestExport(uintptr_t pc) {
    const IndexEntry *index = gIndex.load(std::memory_order_acquire);
    const size_t count = gIndexCount.load(std::memory_order_acquire);
    if (!index || count == 0)
        return nullptr;
    size_t a = 0, b = count;   // the first entry with addr > pc
    while (a < b) {
        const size_t m = a + (b - a) / 2;
        if (index[m].addr <= pc)
            a = m + 1;
        else
            b = m;
    }
    return a > 0 ? &index[a - 1] : nullptr;
}

void crashHandler(int sig, siginfo_t *si, void *ucv);

bool isReporter(const struct sigaction &a) {
    return (a.sa_flags & SA_SIGINFO) && a.sa_sigaction == &crashHandler;
}

// Installs the reporter for every crash signal, keeping the action found as
// the previous one unless it is the reporter itself (never chain to itself).
void installHandlers() {
    struct sigaction mine;
    std::memset(&mine, 0, sizeof mine);
    mine.sa_sigaction = &crashHandler;
    mine.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&mine.sa_mask);
    for (int sig : kSignals)
        sigaddset(&mine.sa_mask, sig);
#if defined(__linux__)
    // SYS_014: no sample interrupts a crash report.
    sigaddset(&mine.sa_mask, eco::jit::kTierSampleSignal);
#endif
    for (int sig : kSignals) {
        struct sigaction cur;
        if (sigaction(sig, nullptr, &cur) != 0)
            continue;
        if (!isReporter(cur))
            gPrev[sig] = cur;
        sigaction(sig, &mine, nullptr);
    }
}

#if defined(__linux__)
// The slot the thread `tid` registered, or -1. Its stack bounds then only
// choose the overflow wording; a thread that registered nothing (the GC
// helpers, the service threads, the cache writer) is never given another
// thread's slot, however close its stack lies to that one's.
int slotForThread(long tid) {
    for (int i = 0; i < kMaxStackSlots; ++i) {
        const StackSlot &s = gStacks[i];
        if (s.kind.load(std::memory_order_acquire) != kKindNone &&
            s.tid.load(std::memory_order_acquire) == tid)
            return i;
    }
    return -1;
}
#else
// The slot whose stack holds `sp`: first exactly, then (an overflow just
// below a stack) within kOverflowBelow under its low end. -1 when none.
// Where no thread id is recorded (macOS): an unregistered thread whose stack
// lies just below a registered one is given that one's slot.
int slotForSp(uintptr_t sp) {
    for (int i = 0; i < kMaxStackSlots; ++i) {
        const StackSlot &s = gStacks[i];
        if (s.kind.load(std::memory_order_acquire) == kKindNone)
            continue;
        const uintptr_t lo = s.lo.load(std::memory_order_acquire);
        const uintptr_t hi = s.hi.load(std::memory_order_acquire);
        if (lo <= sp && sp < hi)
            return i;
    }
    for (int i = 0; i < kMaxStackSlots; ++i) {
        const StackSlot &s = gStacks[i];
        if (s.kind.load(std::memory_order_acquire) == kKindNone)
            continue;
        const uintptr_t lo = s.lo.load(std::memory_order_acquire);
        if (lo > kOverflowBelow && lo - kOverflowBelow <= sp && sp < lo)
            return i;
    }
    return -1;
}
#endif

// Sleeps `ms` milliseconds; async-signal-safe.
void sleepMs(int ms) {
    timespec t{ms / 1000, static_cast<long>(ms % 1000) * 1000000L};
    while (::nanosleep(&t, &t) != 0 && errno == EINTR) {
    }
}

// Restores the previous action of `sig` and raises it: it stays pending while
// the handler blocks it and reaches that action as soon as the handler returns.
void endBy(int sig) {
    sigaction(sig, &gPrev[sig], nullptr);
    raise(sig);
}

// Appends "<name>+0x<off> [where]" for `addr`, looked up at `lookup` (a
// return address is looked up one byte back, inside the call), and returns
// the JIT range or export found.
void describe(Line &l, uintptr_t addr, uintptr_t lookup, const JitCodeRange **jitOut,
              const IndexEntry **exportOut) {
    const JitCodeRange *r = findJitCode(lookup);
    if (jitOut)
        *jitOut = r;
    if (r) {
        l.strMax(r->name, kMaxSymbolBytes);
        l.str("+0x");
        l.hex(addr - r->start);
        l.str((r->flags & kJitCodeNoFrame) ? " [jit stub]" : " [jit]");
        return;
    }
    const IndexEntry *e = nearestExport(lookup);
    if (exportOut)
        *exportOut = e;
    if (e && lookup - e->addr <= kNearestExportMax) {
        l.strMax(e->name, kMaxSymbolBytes);
        l.str("+0x");
        l.hex(addr - e->addr);
        l.str(" [eco-run, nearest export]");
        return;
    }
    if (exportOut)
        *exportOut = nullptr;
    l.str("??");
}

// One frame line: "eco-run:   #<i> 0x<16 hex> <name>+0x<off> [where]".
void frameLine(int i, uintptr_t addr, uintptr_t lookup, const JitCodeRange **jitOut = nullptr,
               const IndexEntry **exportOut = nullptr) {
    Line l;
    l.str("eco-run:   #");
    l.dec(static_cast<uint64_t>(i));
    l.str(" 0x");
    l.hex(addr, 16);
    l.str(" ");
    describe(l, addr, lookup, jitOut, exportOut);
    l.str("\n");
    l.flush();
}

// True when `words` words at `p` lie inside [floor, hi).
bool readable(uintptr_t p, uintptr_t floor, uintptr_t hi, uintptr_t words) {
    return p >= floor && p <= hi && hi - p >= words * sizeof(uintptr_t);
}

void crashHandler(int sig, siginfo_t *si, void *ucv) {
    const int savedErrno = errno;
    // 1-2. One report per process. A thread that crashes while another one
    //    reports lets it finish, so the report is whole and the first crash's
    //    signal ends the process; only if that has not happened in time does
    //    this one end it, by its own signal.
    if (gReporting.exchange(true)) {
        for (int ms = 0; ms < kReportWaitMs && !gReportDone.load(std::memory_order_acquire); ++ms)
            sleepMs(1);
        for (int ms = 0; ms < kEndWaitMs; ++ms)
            sleepMs(1);
        endBy(sig);
        errno = savedErrno;
        return;
    }

    // 3. The interrupted registers.
    uintptr_t pc = 0, sp = 0, fp = 0;
    bool haveRegisters = false;
    auto *uc = static_cast<ucontext_t *>(ucv);
#if defined(__linux__) && defined(__x86_64__)
    pc = static_cast<uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]);
    sp = static_cast<uintptr_t>(uc->uc_mcontext.gregs[REG_RSP]);
    fp = static_cast<uintptr_t>(uc->uc_mcontext.gregs[REG_RBP]);
    haveRegisters = true;
#elif defined(__linux__) && defined(__aarch64__)
    pc = static_cast<uintptr_t>(uc->uc_mcontext.pc);
    sp = static_cast<uintptr_t>(uc->uc_mcontext.sp);
    fp = static_cast<uintptr_t>(uc->uc_mcontext.regs[29]);
    haveRegisters = true;
#elif defined(__APPLE__) && defined(__arm64__)
    pc = static_cast<uintptr_t>(__darwin_arm_thread_state64_get_pc(uc->uc_mcontext->__ss));
    sp = static_cast<uintptr_t>(__darwin_arm_thread_state64_get_sp(uc->uc_mcontext->__ss));
    fp = static_cast<uintptr_t>(__darwin_arm_thread_state64_get_fp(uc->uc_mcontext->__ss));
    haveRegisters = true;
#elif defined(__APPLE__) && defined(__x86_64__)
    pc = static_cast<uintptr_t>(uc->uc_mcontext->__ss.__rip);
    sp = static_cast<uintptr_t>(uc->uc_mcontext->__ss.__rsp);
    fp = static_cast<uintptr_t>(uc->uc_mcontext->__ss.__rbp);
    haveRegisters = true;
#else
    (void)uc;
#endif
    const uintptr_t faultAddr = reinterpret_cast<uintptr_t>(si ? si->si_addr : nullptr);
    // A fault the kernel raised (not kill or raise) has a meaningful address.
    const bool kernelFault = si && si->si_code > 0 &&
                             (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE);

#if defined(__linux__)
    const int slot = slotForThread(currentThreadId());
#else
    const int slot = haveRegisters ? slotForSp(sp) : -1;
#endif
    const StackSlot *stack = slot >= 0 ? &gStacks[slot] : nullptr;
    const int kind = stack ? stack->kind.load(std::memory_order_acquire) : kKindNone;
    const uintptr_t lo = stack ? stack->lo.load(std::memory_order_acquire) : 0;
    const uintptr_t hi = stack ? stack->hi.load(std::memory_order_acquire) : 0;
    const bool guest = gGuestStarted.load(std::memory_order_acquire);
    bool overflow = false, probably = false;
    if (kernelFault && (sig == SIGSEGV || sig == SIGBUS)) {
        if (stack)
            overflow = (lo > kOverflowBelow ? faultAddr >= lo - kOverflowBelow : true) &&
                       faultAddr < lo + kOverflowAbove;
        else if (haveRegisters)
            overflow = probably =
                (faultAddr > sp ? faultAddr - sp : sp - faultAddr) <= kOverflowAbove;
    }

    // 4. The first line.
    {
        Line l;
        if (kind == kKindCompile) {
            l.str("eco-run: internal error: fatal signal ");
            l.dec(static_cast<uint64_t>(sig));
            l.str(" (");
            l.str(signalName(sig));
            l.str(") on a JIT compile thread");
            if (const char *f = stack->lowering.load(std::memory_order_acquire)) {
                l.str(" while lowering ");
                l.strMax(f, kMaxNameBytes);
                if (const char *mark =
                        loweringMark(stack->loweringKind.load(std::memory_order_acquire))) {
                    l.str(" (");
                    l.str(mark);
                    l.str(")");
                }
            }
            if (overflow)
                l.str("; stack overflow");
        } else if (overflow && (guest || kind == kKindProgram)) {
            l.str("eco-run: ");
            l.str(gProgramName);
            l.str(probably ? ": probably stack overflow (fatal signal " : ": stack overflow (fatal signal ");
            l.dec(static_cast<uint64_t>(sig));
            l.str(" (");
            l.str(signalName(sig));
            l.str(")); the program stack is 64 MiB");
        } else if (guest) {
            l.str("eco-run: ");
            l.str(gProgramName);
            l.str(": fatal signal ");
            l.dec(static_cast<uint64_t>(sig));
            l.str(" (");
            l.str(signalName(sig));
            l.str(")");
            if (kernelFault) {
                l.str(", fault address 0x");
                l.hex(faultAddr);
            }
        } else {
            l.str("eco-run: internal error: fatal signal ");
            l.dec(static_cast<uint64_t>(sig));
            l.str(" (");
            l.str(signalName(sig));
            l.str(") before the program started");
            if (overflow)
                l.str(probably ? "; probably stack overflow" : "; stack overflow");
        }
        l.str("\n");
        l.flush();
    }

    // 5-7. The backtrace.
    {
        Line l;
        l.str("eco-run: backtrace (frame pointers; frames without one are not shown):\n");
        l.flush();
    }
    if (haveRegisters) {
        const JitCodeRange *jit0 = nullptr;
        const IndexEntry *export0 = nullptr;
        frameLine(0, pc, pc, &jit0, &export0);
        if (!stack) {
            Line l;
            l.str("eco-run:   (no further frames: this thread's stack bounds are not known)\n");
            l.flush();
        } else {
            const uintptr_t floor = std::max(sp, lo);
            int frame = 1;
            // Frame 0 without a frame of its own (a stub or lazy entry, or the
            // first byte of a function whose prologue has not run): its caller's
            // return address is the word at sp, and fp is still the caller's.
            const bool noFrame = (jit0 && ((jit0->flags & kJitCodeNoFrame) || pc == jit0->start)) ||
                                 (!jit0 && export0 && pc == export0->addr);
            if (noFrame && readable(sp, floor, hi, 1)) {
                const uintptr_t ret = reinterpret_cast<const uintptr_t *>(sp)[0];
                if (ret >= kLowestCode)
                    frameLine(frame++, ret, ret - 1);
            }
#if defined(__x86_64__)
            constexpr uintptr_t kRecordAlign = 8;
#else
            constexpr uintptr_t kRecordAlign = 16;
#endif
            while (frame < kMaxFrames) {
                if (fp % kRecordAlign != 0 || !readable(fp, floor, hi, 2))
                    break;
                const uintptr_t next = reinterpret_cast<const uintptr_t *>(fp)[0];
                const uintptr_t ret = reinterpret_cast<const uintptr_t *>(fp)[1];
                // No code lives in the first 64 KiB: the word is not a return address, so the
                // register was not a frame pointer (C++ code built without frame pointers).
                if (ret < kLowestCode)
                    break;
                frameLine(frame++, ret, ret - 1);
                if (next <= fp)
                    break;
                fp = next;
            }
        }
    }

    // 7b. Compile threads parked by sub-plan 06 after an LLVM fatal error.
    for (int i = kFirstCompileSlot; i < kMaxStackSlots; ++i) {
        const StackSlot &s = gStacks[i];
        if (!s.parked.load(std::memory_order_acquire))
            continue;
        Line l;
        l.str("eco-run: compile thread ");
        l.dec(static_cast<uint64_t>(i));
        l.str(": parked after LLVM error: ");
        l.strMax(s.parkedReason, sizeof s.parkedReason);
        if (const char *f = s.lowering.load(std::memory_order_acquire)) {
            l.str(" (while lowering ");
            l.strMax(f, kMaxNameBytes);
            if (const char *mark = loweringMark(s.loweringKind.load(std::memory_order_acquire))) {
                l.str(", ");
                l.str(mark);
            }
            l.str(")");
        }
        l.str("\n");
        l.flush();
    }
    // 8. End by this signal: the previous action (02's statistics handler, or
    //    the default) gets it as soon as this returns.
    gReportDone.store(true, std::memory_order_release);
    endBy(sig);
    errno = savedErrno;
}

} // namespace

void installCrashReporter(const char *programName) {
    if (gInstalled.exchange(true))
        return;
    size_t n = 0;
    if (programName)
        for (; programName[n] && n < sizeof gProgramName - 1; ++n)
            gProgramName[n] = programName[n];
    if (programName)
        gProgramName[n] = '\0';
    buildIndex();
    gStacks[0].used.store(true, std::memory_order_release);
    registerStack(0, kKindMain);
    stack_t ss;
    std::memset(&ss, 0, sizeof ss);
    ss.ss_sp = gMainAltStack;
    ss.ss_size = sizeof gMainAltStack;
    sigaltstack(&ss, nullptr);
    installHandlers();
}

void rearmCrashReporter() {
    if (gInstalled.load())
        installHandlers();
}

void markGuestStarted() { gGuestStarted.store(true, std::memory_order_release); }

void prepareCrashReporterThread(CrashThreadKind kind) {
    if (!gInstalled.load() || tSlot >= 0)
        return;
    int slot = -1;
    if (kind == CrashThreadKind::Program) {
        slot = kProgramSlot;
        gStacks[slot].used.store(true, std::memory_order_release);
    } else {
        for (int i = kFirstCompileSlot; i < kMaxStackSlots; ++i) {
            bool expected = false;
            if (gStacks[i].used.compare_exchange_strong(expected, true)) {
                slot = i;
                break;
            }
        }
        if (slot < 0)
            return;   // unregistered: frame 0 only
    }
    StackSlot &s = gStacks[slot];
    void *alt = ::mmap(nullptr, kAltStackBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
                       -1, 0);
    if (alt != MAP_FAILED) {
        stack_t ss;
        std::memset(&ss, 0, sizeof ss);
        ss.ss_sp = alt;
        ss.ss_size = kAltStackBytes;
        if (sigaltstack(&ss, nullptr) == 0) {
            s.altStack = alt;
        } else {
            ::munmap(alt, kAltStackBytes);
        }
    }
    registerStack(slot, kind == CrashThreadKind::Program ? kKindProgram : kKindCompile);
    tSlot = slot;
}

void forgetCrashReporterThread() {
    if (tSlot < 0)
        return;
    StackSlot &s = gStacks[tSlot];
    s.kind.store(kKindNone, std::memory_order_release);
    s.tid.store(0, std::memory_order_release);
    s.lowering.store(nullptr, std::memory_order_release);
    s.loweringKind.store(kLoweringDemand, std::memory_order_release);
    s.lo.store(0, std::memory_order_release);
    s.hi.store(0, std::memory_order_release);
    if (s.altStack) {
        stack_t ss;
        std::memset(&ss, 0, sizeof ss);
        ss.ss_flags = SS_DISABLE;
        sigaltstack(&ss, nullptr);
        ::munmap(s.altStack, kAltStackBytes);
        s.altStack = nullptr;
    }
    s.used.store(false, std::memory_order_release);
    tSlot = -1;
}

void noteCrashReporterLowering(const char *functionName, CrashLoweringKind kind) {
    if (tSlot < kFirstCompileSlot)
        return;
    StackSlot &s = gStacks[tSlot];
    if (functionName) {
        s.loweringKind.store(static_cast<uint8_t>(kind), std::memory_order_release);
        s.lowering.store(functionName, std::memory_order_release);
    } else {
        s.lowering.store(nullptr, std::memory_order_release);
        s.loweringKind.store(kLoweringDemand, std::memory_order_release);
    }
}

void noteCrashReporterParked(const char *reason) {
    if (tSlot < kFirstCompileSlot || !reason)
        return;
    StackSlot &s = gStacks[tSlot];
    size_t n = 0;
    for (; reason[n] && n < sizeof s.parkedReason - 1; ++n)
        s.parkedReason[n] = reason[n];
    s.parkedReason[n] = '\0';
    s.parked.store(true, std::memory_order_release);
}

} // namespace eco::run

#else // _WIN32: no crash reporter (D11 item 4).

namespace eco::run {
void installCrashReporter(const char *) {}
void rearmCrashReporter() {}
void markGuestStarted() {}
void prepareCrashReporterThread(CrashThreadKind) {}
void forgetCrashReporterThread() {}
void noteCrashReporterLowering(const char *, CrashLoweringKind) {}
void noteCrashReporterParked(const char *) {}
} // namespace eco::run

#endif
