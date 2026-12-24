//===- JitCrashReport.cpp - eco-run's crash report ------------------------===//
//
// The report is written by a signal handler, on the thread that crashed, while
// the other threads go on running. Two rules follow from that.
//
// The handler may have interrupted any code, such as the memory allocator, so
// it uses only what is safe in that position: system calls that may be made in
// a signal handler, formatting code of its own, and loads of memory that must
// not be freed meanwhile. The thread slots, the runtime index and the JIT code
// map are never freed, and the stack it reads is that of its own thread if the
// slot it finds is that thread's. A name given to `noteCrashReporterLowering`
// belongs to the caller, who must keep it valid. The handler also never reads a
// `thread_local` variable of the runtime, because the first access to one may
// allocate memory, as on macOS. So what the handler needs to know about a
// thread is copied into the thread's slot beforehand. A slot here is a record
// of a registered thread, not the function slot of `EcoSlot.h`. The handler
// finds the slot by the kernel's thread id on Linux, and by the stack pointer
// elsewhere.
//
// Several threads may crash at nearly the same time. The first one to enter the
// handler writes the report, and the others wait for it, so that the report is
// whole and the first crash normally decides how the process ends. The wait is
// limited, in case the report never finishes. The crash signals are blocked in the
// handler, so a fault inside it makes the kernel end the process at once.
//
// The backtrace follows frame records: the pairs of words, the caller's frame
// pointer and the return address, that functions compiled with frame pointers
// keep on the stack. Any word may be damaged after a crash, so each record is read
// only if it lies between the stack pointer and the top of the registered stack.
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
/// The crash signals: those the reporter handles. Only 64-bit Arm includes SIGTRAP.
constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP};
#else
/// The crash signals: those the reporter handles.
constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
#endif

/// The number of thread slots. Slot 0 is the main thread's, and those from
/// `kFirstCompileSlot` on are shared out among the threads of kind `Compile`.
constexpr int kMaxStackSlots = 64;
/// The index of the program thread's slot.
constexpr int kProgramSlot = 1;
/// The index of the first slot for a thread of kind `Compile`.
constexpr int kFirstCompileSlot = 2;
/// The size in bytes of each alternate signal stack.
constexpr size_t kAltStackBytes = 64 * 1024;
/// The largest number of frames that a backtrace shows, frame 0 included.
constexpr int kMaxFrames = 128;
/// How far below the low end of a stack, in bytes, a fault still counts as an
/// overflow of that stack.
constexpr uintptr_t kOverflowBelow = 1024 * 1024;
/// How far above the low end of a stack, in bytes, a fault still counts as an
/// overflow. For a thread without a slot, it is instead how far from the stack
/// pointer, on either side, a fault counts as a probable overflow.
constexpr uintptr_t kOverflowAbove = 64 * 1024;
/// How far above a runtime symbol, in bytes, an address may lie and still be
/// shown with that symbol's name.
constexpr uintptr_t kNearestExportMax = 64 * 1024;
/// The largest number of bytes shown of a name given to
/// `noteCrashReporterLowering`.
constexpr size_t kMaxNameBytes = 200;
/// The largest number of bytes shown of the symbol name in a frame line.
constexpr size_t kMaxSymbolBytes = 300;
/// The lowest value accepted as a return address. The backtrace takes it that no
/// code lies in the first 64 KiB of the address space.
constexpr uintptr_t kLowestCode = 64 * 1024;
/// How many 1 ms sleeps a second crashing thread makes, at most, while it waits
/// for the report to be finished.
constexpr int kReportWaitMs = 5000;
/// How many 1 ms sleeps that thread then makes to let the first crash end the
/// process, before it raises its own signal.
constexpr int kEndWaitMs = 1000;

/// The value of `StackSlot::kind` for a slot that describes no thread.
constexpr int kKindNone = 0;
/// The value of `StackSlot::kind` for the thread that installed the reporter.
constexpr int kKindMain = 1;
/// The value of `StackSlot::kind` for a thread of kind `CrashThreadKind::Program`.
constexpr int kKindProgram = 2;
/// The value of `StackSlot::kind` for a thread of kind `CrashThreadKind::Compile`.
constexpr int kKindCompile = 3;

/// The value of `StackSlot::loweringKind` while no unit is recorded, and for a
/// unit that gets no mark.
constexpr uint8_t kLoweringDemand = static_cast<uint8_t>(CrashLoweringKind::Demand);

/// Returns the report's mark for `kind`, a `CrashLoweringKind`, or null if it has
/// none. The mark is a string literal. Safe in a signal handler.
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

// An atomic with a lock could deadlock in the handler, which may have interrupted
// the thread that holds the lock.
static_assert(std::atomic<uintptr_t>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);
static_assert(std::atomic<uint8_t>::is_always_lock_free);
static_assert(std::atomic<int>::is_always_lock_free);
static_assert(std::atomic<size_t>::is_always_lock_free);
static_assert(std::atomic<const char *>::is_always_lock_free);
static_assert(std::atomic<long>::is_always_lock_free);

/// What the crash handler knows about one registered thread.
///
/// The thread itself fills in the slot, and the handler may read it on any thread.
/// `kind` is stored last when a thread registers and cleared first when it leaves,
/// so the bounds and the thread id count only while `kind` is not `kKindNone`.
/// Slots live as long as the process.
struct StackSlot {
    std::atomic<uintptr_t> lo{0}, hi{0};   ///< The stack is [lo, hi).
    std::atomic<long> tid{0};              ///< The kernel's thread id on Linux, 0 elsewhere.
    std::atomic<int> kind{kKindNone};      ///< One of the `kKind` constants.
    /// The name last given to `noteCrashReporterLowering`, or null. Not owned: the
    /// caller must keep it valid for as long as that function says.
    std::atomic<const char *> lowering{nullptr};
    /// A `CrashLoweringKind`: the reason given with that name.
    std::atomic<uint8_t> loweringKind{0};
    std::atomic<bool> parked{false};   ///< Set after `parkedReason` is written, and never cleared.
    char parkedReason[160] = {};
    /// Whether a thread has taken the slot. It can be true while `kind` is
    /// `kKindNone`, for example during registration.
    std::atomic<bool> used{false};
    /// The alternate signal stack that `prepareCrashReporterThread` mmap'ed, or
    /// null. The slot owns it until `forgetCrashReporterThread` unmaps it. Only
    /// the slot's own thread uses this member.
    void *altStack = nullptr;
};

/// The address and name of one symbol of the runtime, the kernels or the C
/// library, for naming addresses outside JIT code. The name is static.
struct IndexEntry {
    uintptr_t addr;
    const char *name;
};

/// The action to restore for each crash signal after a report, by signal number.
/// Not synchronised: the handler may read it while `installHandlers` writes it.
struct sigaction gPrev[NSIG];
/// Whether `installCrashReporter` has been called.
std::atomic<bool> gInstalled{false};
/// Whether `markGuestStarted` has been called.
std::atomic<bool> gGuestStarted{false};
/// Whether a thread has begun a report. Never cleared, so there is one report at most.
std::atomic<bool> gReporting{false};
/// Whether that report has been written.
std::atomic<bool> gReportDone{false};
/// The program's name as the report shows it.
char gProgramName[256] = "program";
/// The slots of the registered threads.
StackSlot gStacks[kMaxStackSlots];
/// The alternate signal stack of the thread that installed the reporter.
alignas(16) char gMainAltStack[kAltStackBytes];
/// The runtime index: `gIndexCount` entries sorted by address, or null before it
/// is built. It is never freed.
std::atomic<const IndexEntry *> gIndex{nullptr};
/// The number of entries in `gIndex`, stored before it.
std::atomic<size_t> gIndexCount{0};

/// The index of the slot that `prepareCrashReporterThread` gave the calling
/// thread, or -1. The crash handler must not read it.
thread_local int tSlot = -1;

/// One line of the report, built without the C library's formatting functions.
/// It is written with one system call, or more if the system accepts only a
/// part or a signal interrupts the call.
///
/// Text that does not fit is dropped. The line always ends in a newline.
struct Line {
    /// The most text a line can hold. The buffer has one byte more, for the newline.
    static constexpr size_t kText = 511;
    char buf[kText + 1];
    size_t n = 0;   ///< The number of bytes used in `buf`.

    /// Appends the string `s`, which must not be null.
    void str(const char *s) {
        while (*s && n < kText)
            buf[n++] = *s++;
    }
    /// Appends the string `s`, which must not be null, cut to `max` bytes.
    void strMax(const char *s, size_t max) {
        for (size_t i = 0; i < max && s[i] && n < kText; ++i)
            buf[n++] = s[i];
    }
    /// Appends `v` in hexadecimal, with leading zeros up to `minDigits` digits, 16
    /// at most.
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
    /// Appends `v` in decimal.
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
    /// Writes the line to standard error, adding the newline if it is missing, and
    /// empties it. If writing fails, the rest of the line is dropped.
    void flush() {
        if (n == 0 || buf[n - 1] != '\n')
            buf[n++] = '\n';   // The other members leave n <= kText, so it fits.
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

/// Returns the name of the signal `sig` if it is one of the six in the switch,
/// or "SIGNAL" for any other. The name is a string literal.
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

/// Sets `lo` and `hi` to the bounds of the calling thread's stack, [lo, hi), and
/// returns true, or returns false and leaves them alone if they cannot be found.
/// Not for use in a signal handler.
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

/// Returns the kernel's id of the calling thread on Linux, and 0 elsewhere. Safe in
/// a signal handler.
long currentThreadId() {
#if defined(__linux__)
    return static_cast<long>(::syscall(SYS_gettid));
#else
    return 0;
#endif
}

/// Describes the calling thread in slot `slot`, as one of kind `kind`, a `kKind`
/// constant. Leaves the slot as it is if the stack's bounds cannot be found.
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

/// Builds the runtime index from the three arrays of `JitSymbolTable.h`, unless it
/// exists. Not for use in a signal handler.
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

/// Returns the entry of the runtime index with the highest address not above `pc`,
/// or null if there is none. The entry is never freed. Safe in a signal handler.
const IndexEntry *nearestExport(uintptr_t pc) {
    const IndexEntry *index = gIndex.load(std::memory_order_acquire);
    const size_t count = gIndexCount.load(std::memory_order_acquire);
    if (!index || count == 0)
        return nullptr;
    size_t a = 0, b = count;   // Searches for the first entry above pc.
    while (a < b) {
        const size_t m = a + (b - a) / 2;
        if (index[m].addr <= pc)
            a = m + 1;
        else
            b = m;
    }
    return a > 0 ? &index[a - 1] : nullptr;
}

/// Handles the crash signal `sig`: writes the report, or waits while another thread
/// writes it, and then arranges for `sig` to reach the previous action.
///
/// `si` and `ucv` are what the system passes to a handler installed with
/// SA_SIGINFO; `ucv` is the `ucontext_t` with the interrupted registers. `si` may be
/// null, but `ucv` must not be.
void crashHandler(int sig, siginfo_t *si, void *ucv);

/// Returns whether `a` is the reporter's own action.
bool isReporter(const struct sigaction &a) {
    return (a.sa_flags & SA_SIGINFO) && a.sa_sigaction == &crashHandler;
}

/// Installs `crashHandler` for every crash signal and keeps the action it replaces in
/// `gPrev`, unless that is the reporter itself, which must not pass a signal to
/// itself. A signal whose action cannot be read is left alone.
void installHandlers() {
    struct sigaction mine;
    std::memset(&mine, 0, sizeof mine);
    mine.sa_sigaction = &crashHandler;
    mine.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&mine.sa_mask);
    for (int sig : kSignals)
        sigaddset(&mine.sa_mask, sig);
#if defined(__linux__)
    // The signal of tiering's sampler is blocked too, so that it does not
    // interrupt the handler on the thread that crashed.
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
/// Returns the index of the slot that the thread with kernel id `tid` registered, or
/// -1. Safe in a signal handler.
///
/// A thread that ends without `forgetCrashReporterThread` leaves its id in its slot,
/// and a later thread with the same id can be taken for it.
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
/// Returns the index of the slot whose stack contains `sp` or, failing that, of one
/// whose low end is at most `kOverflowBelow` above `sp`, as after an overflow. -1 if
/// there is none. Safe in a signal handler.
///
/// It serves systems where no thread id is recorded. A thread that did not register
/// can be taken for another one if its stack lies just below that one's.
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

/// Sleeps for at least `ms` milliseconds, unless `nanosleep` fails for another reason
/// than a signal. Safe in a signal handler.
void sleepMs(int ms) {
    timespec t{ms / 1000, static_cast<long>(ms % 1000) * 1000000L};
    while (::nanosleep(&t, &t) != 0 && errno == EINTR) {
    }
}

/// Restores the previous action of `sig` and raises `sig` for the calling thread.
///
/// Called in the handler, where `sig` is blocked, it returns, and the signal reaches
/// that action as soon as the handler has returned.
void endBy(int sig) {
    sigaction(sig, &gPrev[sig], nullptr);
    raise(sig);
}

/// Appends to `l` a description of `addr`: `<name>+0x<offset> [<where>]`, or `??` if
/// neither a JIT range nor a runtime symbol close enough is found for it.
///
/// The symbol is the one found for `lookup`. For a return address `lookup` is one
/// byte less, which is inside the call, because the call may be the last
/// instruction of its function.
///
/// If `jitOut` is not null, it receives the JIT range found, or null. If `exportOut`
/// is not null and there is no JIT range, it receives the index entry used, or null;
/// with a JIT range it is not written. What they point to is never freed.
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

/// Writes the report's line for frame `i`: its number, `addr` in 16 digits, and what
/// `describe` gives for it. The other parameters are those of `describe`.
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

/// Returns whether the `words` words that start at `p` lie inside [floor, hi).
bool readable(uintptr_t p, uintptr_t floor, uintptr_t hi, uintptr_t words) {
    return p >= floor && p <= hi && hi - p >= words * sizeof(uintptr_t);
}

void crashHandler(int sig, siginfo_t *si, void *ucv) {
    const int savedErrno = errno;
    // Not the first crash. Let the first one's report be finished and its signal end
    // the process; use this thread's signal only if that takes too long.
    if (gReporting.exchange(true)) {
        for (int ms = 0; ms < kReportWaitMs && !gReportDone.load(std::memory_order_acquire); ++ms)
            sleepMs(1);
        for (int ms = 0; ms < kEndWaitMs; ++ms)
            sleepMs(1);
        endBy(sig);
        errno = savedErrno;
        return;
    }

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
    // On Linux `si_code` is positive if the kernel raised the signal for a fault, and
    // not if `kill` or `raise` sent it. Only a fault has a fault address.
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
            // The size repeats `eco::kProgramStackSize` of `ProgramStart.hpp`.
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
            // A stub, or a function at its first instruction, has no frame record yet:
            // the frame pointer is still the caller's, so the walk below would leave
            // the caller out. On x86-64 the word at sp is the return address into it.
            // The same word is read on arm64, where a call leaves the address in the
            // link register instead.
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
                // Not a return address, so there is no usable frame record at `fp`. Code compiled
                // without frame pointers can cause this.
                if (ret < kLowestCode)
                    break;
                frameLine(frame++, ret, ret - 1);
                if (next <= fp)
                    break;
                fp = next;
            }
        }
    }

    // The number shown is the index of the slot, not the engine's number of the thread.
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
            return;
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

#else // _WIN32: there is no crash reporter, so these definitions do nothing.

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
