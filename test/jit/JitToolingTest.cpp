// eco-run's tooling (plans/eco-run-jit-15-tooling-and-release.md, review round 2026-12-17):
// JitTooling/*. The code map's keys, and the crash reporter in the cases the eco-run script cannot
// reach deterministically: a crash on an unregistered thread whose stack lies just below a
// registered one (R1), two threads crashing at once (R3), and the parked-thread line after an LLVM
// fatal error in a speculative job (R5). Every case runs in a forked child: the crash reporter
// installs process-wide signal handlers, and the code map lives until the process ends.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/jit/EcoLazyEngine.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/jit/EcoRunDriver.h"
#include "../../runtime/src/jit/JitCodeMap.h"
#include "../../runtime/src/jit/JitCrashReport.h"
#include "../../runtime/src/jit/JitTooling.h"

#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MemoryBuffer.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;

#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if !defined(_WIN32)

// Runs `scenario` in a forked child and fails with its stderr when it does not exit 0.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

// The crash signals with their default actions, so the reporter chains to the default (what the
// test binary's parent set does not leak into the child's outcome).
void defaultCrashActions() {
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP})
        std::signal(sig, SIG_DFL);
}

// Fails unless the child ended by `sig`.
void expectSignal(const ForkedChild::ChildResult &r, int sig, const char *what) {
    if (!WIFSIGNALED(r.status) || WTERMSIG(r.status) != sig)
        TEST_FAIL(std::string(what) + ": status " + std::to_string(r.status) + ", not signal " +
                  std::to_string(sig) + ": " + r.stderrText);
}

eco::jit::JitObject oneFunction(const std::string &object, const std::string &name, uint64_t at) {
    eco::jit::JitObject o;
    o.name = object;
    o.code.push_back({at, at + 64});
    o.symbols.push_back(eco::jit::JitSymbol{name, at, 64, true});
    return o;
}

// codeMapKeysPerProcess (R8): two code-map listeners each publish one object; destroying the
// first retires its segment only, so the second one's function is still found.
void testCodeMapKeysPerProcess() {
    inChild([] {
        eco::run::ToolingOptions t;
        auto l1 = eco::run::makeCodeMapListener(t);
        auto l2 = eco::run::makeCodeMapListener(t);
        const uint64_t a1 = 0x7e0000001000, a2 = 0x7e0000002000;
        l1->objectLinked(oneFunction("o1", "f1", a1));
        l2->objectLinked(oneFunction("o2", "f2", a2));
        const eco::run::JitCodeRange *r1 = eco::run::findJitCode(a1 + 8);
        const eco::run::JitCodeRange *r2 = eco::run::findJitCode(a2 + 8);
        CHILD_CHECK(r1 && std::strcmp(r1->name, "f1") == 0);
        CHILD_CHECK(r2 && std::strcmp(r2->name, "f2") == 0);
        l1.reset();
        CHILD_CHECK(eco::run::findJitCode(a1 + 8) == nullptr);
        r2 = eco::run::findJitCode(a2 + 8);
        CHILD_CHECK(r2 && std::strcmp(r2->name, "f2") == 0);
        l2.reset();
        CHILD_CHECK(eco::run::findJitCode(a2 + 8) == nullptr);
        return 0;
    });
}

#endif // !_WIN32

#if defined(__linux__)

std::atomic<bool> gRegistered{false};

// crashUnregisteredBelowStack (R1): thread A, registered as a compile thread, runs on a stack
// whose low end is the high end of thread B's stack; B is never registered and raises SIGSEGV.
// The report must not give B's crash to A's slot: an unregistered thread gets frame 0 only and
// the "before the program started" wording, never "on a JIT compile thread".
void testCrashUnregisteredBelowStack() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        alarm(60);
        defaultCrashActions();
        eco::run::installCrashReporter("below");
        constexpr size_t kStack = 2u << 20;
        auto *base = static_cast<char *>(::mmap(nullptr, 2 * kStack, PROT_READ | PROT_WRITE,
                                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        if (base == MAP_FAILED)
            return 2;
        pthread_attr_t aa, ba;
        pthread_attr_init(&aa);
        pthread_attr_init(&ba);
        pthread_attr_setstack(&aa, base + kStack, kStack);   // A: the upper half
        pthread_attr_setstack(&ba, base, kStack);            // B: right below A's low end
        pthread_t a, b;
        if (pthread_create(
                &a, &aa,
                [](void *) -> void * {
                    eco::run::prepareCrashReporterThread(eco::run::CrashThreadKind::Compile);
                    gRegistered.store(true);
                    for (;;)
                        ::pause();
                },
                nullptr) != 0)
            return 3;
        while (!gRegistered.load())
            std::this_thread::sleep_for(1ms);
        if (pthread_create(
                &b, &ba,
                [](void *) -> void * {
                    ::raise(SIGSEGV);
                    return nullptr;
                },
                nullptr) != 0)
            return 4;
        pthread_join(b, nullptr);
        return 5;   // not reached: B's signal ends the process
    });
    expectSignal(r, SIGSEGV, "a crash on an unregistered thread");
    if (r.stderrText.find("JIT compile thread") != std::string::npos)
        TEST_FAIL("an unregistered thread's crash was given to a compile thread's slot: " + r.stderrText);
    if (r.stderrText.find("eco-run: internal error: fatal signal 11 (SIGSEGV) before the program "
                          "started\n") == std::string::npos ||
        r.stderrText.find("(no further frames: this thread's stack bounds are not known)") ==
            std::string::npos)
        TEST_FAIL("wrong report for an unregistered thread: " + r.stderrText);
}

// The child of loweringMarks: a compile-kind thread marks itself as lowering `f` for `kind`.
// Without `parked` that thread crashes (the first line carries the mark); with it the thread
// marks itself parked and the main thread crashes (the parked list carries the mark).
int loweringMarkScenario(eco::run::CrashLoweringKind kind, bool parked) {
    alarm(60);
    defaultCrashActions();
    eco::run::installCrashReporter("marks");
    eco::run::markGuestStarted();
    static std::atomic<bool> ready;
    ready.store(false);
    std::thread t([kind, parked] {
        eco::run::prepareCrashReporterThread(eco::run::CrashThreadKind::Compile);
        eco::run::noteCrashReporterLowering(parked ? "g" : "f", kind);
        if (!parked)
            ::raise(SIGSEGV);
        eco::run::noteCrashReporterParked("injected");
        ready.store(true);
        for (;;)
            ::pause();
    });
    while (!ready.load())
        std::this_thread::sleep_for(1ms);
    ::raise(SIGSEGV);
    return 5;   // not reached
}

// loweringMarks (plans/eco-run-tiering-08-tooling.md): the compile-thread first line and the
// parked line say why the unit was being lowered: nothing for a demand lowering, (speculative),
// (tier-up).
void testLoweringMarks() {
    struct Row {
        eco::run::CrashLoweringKind kind;
        const char *first, *parked;
    };
    const Row rows[] = {
        {eco::run::CrashLoweringKind::Demand, "while lowering f\n", "injected (while lowering g)\n"},
        {eco::run::CrashLoweringKind::Speculative, "while lowering f (speculative)\n",
         "injected (while lowering g, speculative)\n"},
        {eco::run::CrashLoweringKind::TierUp, "while lowering f (tier-up)\n",
         "injected (while lowering g, tier-up)\n"},
    };
    for (const Row &row : rows) {
        const eco::run::CrashLoweringKind kind = row.kind;
        ForkedChild::ChildResult a =
            ForkedChild::runInChild([kind] { return loweringMarkScenario(kind, false); });
        expectSignal(a, SIGSEGV, "a crash on a marked compile thread");
        const std::string first =
            std::string("eco-run: internal error: fatal signal 11 (SIGSEGV) on a JIT compile thread ") +
            row.first;
        if (a.stderrText.find(first) == std::string::npos)
            TEST_FAIL("no first line ending '" + std::string(row.first) + "': " + a.stderrText);
        ForkedChild::ChildResult b =
            ForkedChild::runInChild([kind] { return loweringMarkScenario(kind, true); });
        expectSignal(b, SIGSEGV, "a crash beside a parked compile thread");
        if (b.stderrText.find(std::string(": parked after LLVM error: ") + row.parked) ==
            std::string::npos)
            TEST_FAIL("no parked line ending '" + std::string(row.parked) + "': " + b.stderrText);
    }
}

#endif // __linux__

#if !defined(_WIN32)

// crashTwoThreads (R3): thread A crashes while stderr is a full pipe, so its report blocks in the
// first write; then the main thread crashes with SIGABRT. The parent drains the pipe only after
// both crashed. The first crash must decide the end (SIGSEGV), its report must be whole, and the
// second crash must print nothing.
void testCrashTwoThreads() {
    int fds[2];
    if (::pipe(fds) != 0)
        TEST_FAIL("pipe failed");
    std::fflush(stdout);
    std::fflush(stderr);
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::close(fds[0]);
        ::dup2(fds[1], 2);
        ::close(fds[1]);
        alarm(60);
        defaultCrashActions();
        eco::run::installCrashReporter("two");
        eco::run::markGuestStarted();
        // Fill the pipe: 4096-byte writes are atomic, so the filler is whole lines.
        char block[4096];
        for (size_t i = 0; i < sizeof block; i += 8)
            std::memcpy(block + i, "filler.\n", 8);
        const int flags = ::fcntl(2, F_GETFL);
        ::fcntl(2, F_SETFL, flags | O_NONBLOCK);
        while (::write(2, block, sizeof block) == static_cast<ssize_t>(sizeof block)) {
        }
        ::fcntl(2, F_SETFL, flags);
        std::thread first([] { ::raise(SIGSEGV); });
        std::this_thread::sleep_for(300ms);
        ::raise(SIGABRT);
        first.join();
        ::_exit(5);   // not reached
    }
    ::close(fds[1]);
    std::this_thread::sleep_for(1500ms);
    std::string text;
    char buf[4096];
    ssize_t n;
    while ((n = ::read(fds[0], buf, sizeof buf)) > 0)
        text.append(buf, static_cast<size_t>(n));
    ::close(fds[0]);
    int status = 0;
    if (::waitpid(pid, &status, 0) != pid)
        TEST_FAIL("waitpid failed");
    std::string report;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        end = end == std::string::npos ? text.size() : end + 1;
        if (text.compare(at, end - at, "filler.\n") != 0)
            report.append(text, at, end - at);
        at = end;
    }
    ForkedChild::ChildResult r;
    r.status = status;
    r.stderrText = report;
    expectSignal(r, SIGSEGV, "two crashes: the first one's signal");
    if (report.find("eco-run: two: fatal signal 11 (SIGSEGV)\n") == std::string::npos ||
        report.find("eco-run: backtrace (frame pointers") == std::string::npos ||
        report.find("eco-run:   #0 0x") == std::string::npos)
        TEST_FAIL("the first crash's report is not whole: " + report);
    if (report.find("SIGABRT") != std::string::npos)
        TEST_FAIL("the second crash printed: " + report);
}

#endif // !_WIN32

#if defined(__linux__)

// main calls @g only when @flag is not zero (it is zero): g is speculated (06 Plan) and never run.
const char *kUncalledG = R"mlir(
module {
  llvm.mlir.global internal @flag(0 : i64) : i64
  llvm.func @g(%x: i64) -> i64 {
    %c = llvm.mlir.constant(42 : i64) : i64
    %r = llvm.add %x, %c : i64
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %p = llvm.mlir.addressof @flag : !llvm.ptr
    %f = llvm.load volatile %p : !llvm.ptr -> i64
    %zero = llvm.mlir.constant(0 : i64) : i64
    %on = llvm.icmp "ne" %f, %zero : i64
    llvm.cond_br %on, ^call, ^skip
  ^call:
    %five = llvm.mlir.constant(5 : i64) : i64
    %r = llvm.call @g(%five) : (i64) -> i64
    llvm.return %r : i64
  ^skip:
    %k = llvm.mlir.constant(11 : i64) : i64
    llvm.return %k : i64
  }
}
)mlir";

// The same, but @g uses an AVX-512 intrinsic the pinned x86-64-v3 target cannot select: the
// backend reports an LLVM fatal error inside the backend stage (JitSpec/FatalParks), where 06
// parks the thread.
const char *kBackendFatalG = R"mlir(
module {
  llvm.mlir.global internal @flag(0 : i64) : i64
  llvm.func @g(%x: i64) -> i64 {
    %v = llvm.mlir.constant(dense<1> : vector<32xi16>) : vector<32xi16>
    %r = llvm.call_intrinsic "llvm.x86.avx512.pmul.hr.sw.512"(%v, %v) : (vector<32xi16>, vector<32xi16>) -> vector<32xi16>
    %e = llvm.mlir.constant(0 : i64) : i64
    %s = llvm.extractelement %r[%e : i64] : vector<32xi16>
    %z = llvm.zext %s : i16 to i64
    %t = llvm.add %x, %z : i64
    llvm.return %t : i64
  }
  llvm.func @main() -> i64 {
    %p = llvm.mlir.addressof @flag : !llvm.ptr
    %f = llvm.load volatile %p : !llvm.ptr -> i64
    %zero = llvm.mlir.constant(0 : i64) : i64
    %on = llvm.icmp "ne" %f, %zero : i64
    llvm.cond_br %on, ^call, ^skip
  ^call:
    %five = llvm.mlir.constant(5 : i64) : i64
    %r = llvm.call @g(%five) : (i64) -> i64
    llvm.return %r : i64
  ^skip:
    %k = llvm.mlir.constant(11 : i64) : i64
    llvm.return %k : i64
  }
}
)mlir";

// The crash reporter's compile-thread hooks, as eco-run sets them (EcoRunDriver.cpp).
eco::jit::CompileThreadHooks reporterHooks() {
    eco::jit::CompileThreadHooks h;
    h.threadStarted = [] {
        eco::run::prepareCrashReporterThread(eco::run::CrashThreadKind::Compile);
    };
    h.threadEnding = [] { eco::run::forgetCrashReporterThread(); };
    h.unitBegins = [](const char *root) {
        eco::run::noteCrashReporterLowering(
            root, eco::run::crashLoweringKindFor(eco::jit::currentLoweringReason()));
    };
    h.unitEnds = [] { eco::run::noteCrashReporterLowering(nullptr); };
    return h;
}

// eco-run's prelude, then a crash on this thread if the prelude returned (the thread was not
// parked): the report then lists the threads marked parked.
void preludeThenCrash(void *, const char *reason, bool) {
    eco::run::ToolingOptions t;   // crashReport on
    eco::run::parkSpeculativeFatal(t, reason);
    ::raise(SIGSEGV);
    for (;;)
        ::pause();
}

// The child of both parked cases: loads `mlir` with speculation Plan and two compile threads
// under the crash reporter, then waits. `beforeBackend` makes g's speculative job raise an LLVM
// fatal error in unitBegins, before the backend stage, where 06 does not park.
int parkedScenario(const char *mlir, bool beforeBackend) {
    alarm(60);
    defaultCrashActions();
    eco::run::installCrashReporter("parked");
    eco::run::markGuestStarted();
    llvm::remove_fatal_error_handler();
    llvm::install_fatal_error_handler(&preludeThenCrash);
    eco::jit::LoadOptions o;
    o.optLevel = 0;
    o.jitThreads = 2;
    o.speculate = eco::jit::SpeculatePolicy::Plan;
    o.fatalPrefix = "JitTooling: ";
    o.compileThreadHooks = reporterHooks();
    if (beforeBackend)
        o.compileThreadHooks.unitBegins = [](const char *root) {
            const bool spec =
                eco::jit::currentLoweringReason() == eco::jit::LowerReason::Speculative;
            eco::run::noteCrashReporterLowering(
                root, eco::run::crashLoweringKindFor(eco::jit::currentLoweringReason()));
            if (spec && std::string(root) == "g")
                llvm::report_fatal_error("JitTooling test: a fatal error before the backend");
        };
    auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(mlir, "jit-tooling"), o);
    if (!p) {
        std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
        return 2;
    }
    p->engine->markMainStarted();
    if (beforeBackend) {
        std::this_thread::sleep_for(20s);   // the fatal error's crash ends the process first
        return 3;
    }
    for (int i = 0; i < 20000 && p->lazyTotals().specFatal == 0; ++i)
        std::this_thread::sleep_for(1ms);
    if (p->lazyTotals().specFatal != 1)
        return 4;
    ::raise(SIGSEGV);   // on the main thread: the report lists the parked compile thread
    return 5;
}

// parkedOnlyWhenParked (R5): an LLVM fatal error in a speculative job before the backend stage is
// not absorbed (06 does not park the thread), so a crash report must not list the thread as
// parked.
void testParkedOnlyWhenParked() {
    ForkedChild::ChildResult r =
        ForkedChild::runInChild([] { return parkedScenario(kUncalledG, /*beforeBackend=*/true); });
    expectSignal(r, SIGSEGV, "a crash after a fatal error 06 does not absorb");
    if (r.stderrText.find("on a JIT compile thread while lowering g (speculative)") ==
        std::string::npos)
        TEST_FAIL("no compile-thread report: " + r.stderrText);
    if (r.stderrText.find("parked") != std::string::npos)
        TEST_FAIL("a thread 06 did not park is listed as parked: " + r.stderrText);
}

#endif // __linux__

#if defined(__linux__) && defined(__x86_64__)

// parkedListed (R5): a fatal error inside the backend stage of a speculative job parks the thread,
// and a later crash on another thread lists it as parked, with the reason and the function.
void testParkedListed() {
    ForkedChild::ChildResult r = ForkedChild::runInChild(
        [] { return parkedScenario(kBackendFatalG, /*beforeBackend=*/false); });
    expectSignal(r, SIGSEGV, "a crash after a parked fatal error");
    const size_t at = r.stderrText.find("eco-run: compile thread ");
    if (at == std::string::npos ||
        r.stderrText.find(": parked after LLVM error: ", at) == std::string::npos ||
        r.stderrText.find("(while lowering g, speculative)", at) == std::string::npos)
        TEST_FAIL("the parked thread is not listed: " + r.stderrText);
}

#endif

#if defined(__linux__) && defined(__x86_64__)

// The program of the tier cases (plans/eco-run-tiering-08-tooling.md). `main` reads @calls and
// stores it back plus one: on its first call (0) it calls probe(1); on its second (1) it calls
// probe(0), which loads through address 0; from 2 on it calls spin(), which loops until @go is
// not zero and then loads through address @go - 1. No call is in tail position, so `main`'s
// frame stays in the backtrace at any level.
const char *kTierCrash = R"mlir(
module {
  llvm.mlir.global external @calls(0 : i64) : i64
  llvm.mlir.global external @go(0 : i64) : i64
  llvm.func @probe(%a: i64) -> i64 attributes {passthrough = ["noinline"]} {
    %zero = llvm.mlir.constant(0 : i64) : i64
    %bad = llvm.icmp "eq" %a, %zero : i64
    llvm.cond_br %bad, ^load, ^ok
  ^load:
    %p = llvm.inttoptr %a : i64 to !llvm.ptr
    %v = llvm.load volatile %p : !llvm.ptr -> i64
    llvm.return %v : i64
  ^ok:
    llvm.return %a : i64
  }
  llvm.func @spin() -> i64 attributes {passthrough = ["noinline"]} {
    %zero = llvm.mlir.constant(0 : i64) : i64
    %one = llvm.mlir.constant(1 : i64) : i64
    %ga = llvm.mlir.addressof @go : !llvm.ptr
    llvm.br ^head
  ^head:
    %g = llvm.load volatile %ga : !llvm.ptr -> i64
    %wait = llvm.icmp "eq" %g, %zero : i64
    llvm.cond_br %wait, ^head, ^crash
  ^crash:
    %a = llvm.sub %g, %one : i64
    %p = llvm.inttoptr %a : i64 to !llvm.ptr
    %v = llvm.load volatile %p : !llvm.ptr -> i64
    llvm.return %v : i64
  }
  llvm.func @main() -> i64 {
    %zero = llvm.mlir.constant(0 : i64) : i64
    %one = llvm.mlir.constant(1 : i64) : i64
    %ca = llvm.mlir.addressof @calls : !llvm.ptr
    %n = llvm.load volatile %ca : !llvm.ptr -> i64
    %n1 = llvm.add %n, %one : i64
    llvm.store volatile %n1, %ca : i64, !llvm.ptr
    %first = llvm.icmp "eq" %n, %zero : i64
    llvm.cond_br %first, ^warm, ^later
  ^warm:
    %w = llvm.call @probe(%one) : (i64) -> i64
    %w1 = llvm.add %w, %one : i64
    llvm.return %w1 : i64
  ^later:
    %second = llvm.icmp "eq" %n, %one : i64
    llvm.cond_br %second, ^hot, ^cold
  ^hot:
    %h = llvm.call @probe(%zero) : (i64) -> i64
    %h1 = llvm.add %h, %one : i64
    llvm.store volatile %h1, %ca : i64, !llvm.ptr
    llvm.return %h1 : i64
  ^cold:
    %s = llvm.call @spin() : () -> i64
    %s1 = llvm.add %s, %one : i64
    llvm.store volatile %s1, %ca : i64, !llvm.ptr
    llvm.return %s1 : i64
  }
}
)mlir";

// Records every object event: the object's name and its code symbols, and whether the code map
// (the listener before this one) already names each symbol when this listener is told.
struct RecordingListener final : eco::jit::JitObjectListener {
    struct Symbol {
        std::string object, name;
        uint64_t address = 0;
        bool mapped = false;
    };
    std::mutex mutex;
    std::vector<Symbol> symbols;
    void objectLinked(const eco::jit::JitObject &object) override {
        std::lock_guard<std::mutex> lock(mutex);
        for (const eco::jit::JitSymbol &s : object.symbols) {
            if (!s.code || s.size == 0)
                continue;
            const eco::run::JitCodeRange *r = eco::run::findJitCode(s.address);
            symbols.push_back({object.name, s.name, s.address, r && s.name == r->name});
        }
    }
    std::vector<Symbol> snapshot() {
        std::lock_guard<std::mutex> lock(mutex);
        return symbols;
    }
};

// What the tier cases keep alive for the child's whole life.
struct TierChild {
    std::unique_ptr<eco::jit::JitObjectListener> codeMap;
    RecordingListener recorder;
    std::optional<eco::jit::LinkedProgram> program;
};

// Loads kTierCrash with tiering forced (every unit hot at its publication), one function per
// unit, under the crash reporter and a code-map listener. Returns 0, 77 when tiering resolved
// off for a reason of the host (the case prints SKIP), or a failure code.
int loadTierChild(TierChild &c) {
    alarm(120);
    defaultCrashActions();
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    setenv("ECO_FP_LEAF", "0", 1);
    setenv("ECO_SPLIT_IMPORT_LEAF_MAX_OPS", "0", 1);
    for (const char *v : {"ECO_RUN_TIER", "ECO_RUN_TIER_HOT_MS", "ECO_CALL_CENSUS", "ECO_RUN_UNIT_LOG"})
        unsetenv(v);
    eco::run::installCrashReporter("tier");
    eco::run::markGuestStarted();
    eco::run::ToolingOptions t;
    c.codeMap = eco::run::makeCodeMapListener(t);
    eco::jit::LoadOptions o;
    o.optLevel = 0;
    o.jitThreads = 2;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.tier = eco::jit::TierPolicy::On;
    o.tierHotNs = 0;
    o.fatalPrefix = "JitTooling: ";
    o.compileThreadHooks = reporterHooks();
    o.engine.objectListeners.push_back(c.codeMap.get());
    o.engine.objectListeners.push_back(&c.recorder);
    auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(kTierCrash, "jit-tooling"), o);
    if (!p) {
        std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
        return 2;
    }
    c.program.emplace(std::move(*p));
    if (c.program->tier != eco::jit::TierPolicy::On) {
        const eco::jit::TierOff why = c.program->tierOff;
        std::fprintf(stderr, "tier: off (%s)\n", eco::jit::tierOffName(why));
        return why == eco::jit::TierOff::Platform || why == eco::jit::TierOff::CoreSync ||
                       why == eco::jit::TierOff::Timer
                   ? 77
                   : 3;
    }
    c.program->engine->markMainStarted();
    return 0;
}

uint32_t tierUnitOf(const eco::jit::LazyEngine &e, const std::string &name) {
    return e.plan().index.functions[e.plan().index.byName.lookup(name)].unit;
}

// Waits (at most 60 s) until every unit of `names` is Hot: its slots were redirected.
bool waitHot(const eco::jit::LazyEngine &e, std::initializer_list<const char *> names) {
    for (int i = 0; i < 60000; ++i) {
        bool all = true;
        for (const char *n : names)
            all = all && e.tierState(tierUnitOf(e, n)) == eco::jit::TierState::Hot;
        if (all)
            return true;
        std::this_thread::sleep_for(1ms);
    }
    return false;
}

// Runs a tier case's child; true when the case was skipped (tiering is off on this host).
bool tierSkipped(const ForkedChild::ChildResult &r, const char *name) {
    if (WIFEXITED(r.status) && WEXITSTATUS(r.status) == 77) {
        std::printf("SKIP JitTooling/%s: %s", name, r.stderrText.c_str());
        return true;
    }
    return false;
}

// The `#<n>` line of a report, or "".
std::string frameLine(const std::string &report, int n) {
    const std::string key = "eco-run:   #" + std::to_string(n) + " 0x";
    const size_t at = report.find(key);
    if (at == std::string::npos)
        return "";
    return report.substr(at, report.find('\n', at) - at);
}

// Whether `line` is a frame in the function named exactly `name` and tagged [jit].
bool frameIs(const std::string &line, const std::string &name) {
    return line.find(" " + name + "+0x") != std::string::npos &&
           line.size() >= 6 && line.compare(line.size() - 6, 6, " [jit]") == 0;
}

// tierBodiesInCodeMap: after the tier work the code map names both bodies of every tiered
// function, each at its own address; tier-1 objects are named eco-hot-<head> and were in the
// code map when the next listener heard of them. Nothing is asserted about other names.
void testTierBodiesInCodeMap() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        static TierChild c;
        if (int rc = loadTierChild(c))
            return rc;
        eco::jit::LazyEngine &e = *c.program->engine;
        CHILD_CHECK(c.program->entry() == 2);
        CHILD_CHECK(waitHot(e, {"eco_main", "probe"}));
        const std::string hot = eco::kHotBodyPrefix, body = eco::kLazyBodyPrefix;
        for (const char *f : {"eco_main", "probe"}) {
            int hotSeen = 0, bodySeen = 0;
            for (const RecordingListener::Symbol &s : c.recorder.snapshot()) {
                const bool isHot = s.name == hot + f, isBody = s.name == body + f;
                if (!isHot && !isBody)
                    continue;
                (isHot ? hotSeen : bodySeen) += 1;
                CHILD_CHECK(s.mapped);
                const eco::run::JitCodeRange *range = eco::run::findJitCode(s.address);
                CHILD_CHECK(range && s.name == range->name);
                CHILD_CHECK((s.object.rfind("eco-hot-", 0) == 0) == isHot);
            }
            CHILD_CHECK(hotSeen == 1 && bodySeen == 1);
        }
        c.program->finishForExit();
        return 0;
    });
    if (tierSkipped(r, "tierBodiesInCodeMap"))
        return;
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

// tierCrashInHot: a crash in tier-1 code, entered through redirected slots, names the tier-1
// bodies.
void testTierCrashInHot() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        static TierChild c;
        if (int rc = loadTierChild(c))
            return rc;
        CHILD_CHECK(c.program->entry() == 2);
        CHILD_CHECK(waitHot(*c.program->engine, {"eco_main", "probe"}));
        c.program->entry();   // probe(0): ends the process
        return 5;
    });
    if (tierSkipped(r, "tierCrashInHot"))
        return;
    expectSignal(r, SIGSEGV, "a crash in tier-1 code");
    if (r.stderrText.find("eco-run: tier: fatal signal 11 (SIGSEGV), fault address 0x0\n") ==
        std::string::npos)
        TEST_FAIL("wrong first line: " + r.stderrText);
    if (!frameIs(frameLine(r.stderrText, 0), std::string(eco::kHotBodyPrefix) + "probe") ||
        !frameIs(frameLine(r.stderrText, 1), std::string(eco::kHotBodyPrefix) + "eco_main"))
        TEST_FAIL("the frames do not name the tier-1 bodies: " + r.stderrText);
}

// tierCrashInColdAfterRedirect: `spin` runs in its tier-0 body while its unit is tiered and its
// slot redirected; only then a helper thread lets it crash. The live frame is still named as the
// tier-0 body.
void testTierCrashInColdAfterRedirect() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        static TierChild c;
        if (int rc = loadTierChild(c))
            return rc;
        eco::jit::LazyEngine &e = *c.program->engine;
        auto globals = e.jit().lookupAll({"calls", "go"});
        if (!globals) {
            std::fprintf(stderr, "lookup: %s\n", llvm::toString(globals.takeError()).c_str());
            return 4;
        }
        *reinterpret_cast<volatile int64_t *>((*globals)[0]) = 2;   // main calls spin()
        auto *go = reinterpret_cast<std::atomic<int64_t> *>((*globals)[1]);
        std::thread helper([&e, go] {
            if (!waitHot(e, {"eco_main", "spin"})) {
                std::fprintf(stderr, "spin never became hot\n");
                ::_exit(6);
            }
            go->store(1);
        });
        helper.detach();
        c.program->entry();   // spins in tier-0 code, then crashes there
        return 5;
    });
    if (tierSkipped(r, "tierCrashInColdAfterRedirect"))
        return;
    expectSignal(r, SIGSEGV, "a crash in tier-0 code after its slot was redirected");
    if (!frameIs(frameLine(r.stderrText, 0), std::string(eco::kLazyBodyPrefix) + "spin") ||
        !frameIs(frameLine(r.stderrText, 1), std::string(eco::kLazyBodyPrefix) + "eco_main"))
        TEST_FAIL("the frames do not name the tier-0 bodies: " + r.stderrText);
}

#endif

// eco-run's level (plans/eco-run-jit-09-cli.md, 2026-12-18): -O0 by default as `eco`'s dev mode,
// --optimize is -O2, and the later of --optimize and -O<n> wins.
void testCliOptLevel() {
    struct Row {
        std::vector<const char *> args;
        unsigned want;
    };
    const Row rows[] = {
        {{"p.mlir"}, 0},
        {{"--optimize", "p.mlir"}, 2},
        {{"p.mlir", "--optimize"}, 2},
        {{"--optimize", "-O1", "p.mlir"}, 1},
        {{"-O1", "--optimize", "p.mlir"}, 2},
        {{"-O3", "--optimize", "-O0", "p.mlir"}, 0},
        {{"p.mlir", "--", "--optimize"}, 0},
    };
    for (const Row &row : rows) {
        std::vector<const char *> argv{"eco-run"};
        argv.insert(argv.end(), row.args.begin(), row.args.end());
        eco::run::Options o;
        eco::run::Command command;
        std::string error;
        std::string shown;
        for (const char *a : row.args)
            shown += std::string(" ") + a;
        if (!eco::run::parseCommandLine(static_cast<int>(argv.size()), argv.data(), o, command, error))
            TEST_FAIL("eco-run" + shown + ": " + error);
        if (o.optLevel != row.want)
            TEST_FAIL("eco-run" + shown + ": -O" + std::to_string(o.optLevel) + ", not -O" +
                      std::to_string(row.want));
    }
    if (eco::run::usageText().find("--optimize") == std::string::npos)
        TEST_FAIL("--help does not name --optimize");
}

} // namespace

void registerJitToolingTests(Testing::TestSuite &suite) {
    suite.add(Testing::TestCase("JitTooling/cliOptLevel", testCliOptLevel));
#if !defined(_WIN32)
    suite.add(Testing::TestCase("JitTooling/codeMapKeysPerProcess", testCodeMapKeysPerProcess));
    suite.add(Testing::TestCase("JitTooling/crashTwoThreads", testCrashTwoThreads));
#endif
#if defined(__linux__)
    suite.add(Testing::TestCase("JitTooling/crashUnregisteredBelowStack",
                                testCrashUnregisteredBelowStack));
    suite.add(Testing::TestCase("JitTooling/parkedOnlyWhenParked", testParkedOnlyWhenParked));
    suite.add(Testing::TestCase("JitTooling/loweringMarks", testLoweringMarks));
#endif
#if defined(__linux__) && defined(__x86_64__)
    suite.add(Testing::TestCase("JitTooling/parkedListed", testParkedListed));
    suite.add(Testing::TestCase("JitTooling/tierBodiesInCodeMap", testTierBodiesInCodeMap));
    suite.add(Testing::TestCase("JitTooling/tierCrashInHot", testTierCrashInHot));
    suite.add(Testing::TestCase("JitTooling/tierCrashInColdAfterRedirect",
                                testTierCrashInColdAfterRedirect));
#endif
    (void)suite;
}
