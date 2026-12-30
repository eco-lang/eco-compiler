// Tests of what `eco-run` uses to name JIT code when a program crashes, and of how it reads its level options.
//
// When a program crashes in JIT code, `eco-run` can print a report with a backtrace. The backtrace takes the names of
// JIT functions from the *code map*, a table of their addresses. The *crash reporter* is the component whose signal
// handler prints the report. A fault in either would normally go unnoticed until a program crashed. Several of the
// cases that matter depend on which thread crashes, and when. A script that runs `eco-run` cannot arrange them
// reliably, so these tests call the components directly.
//
// The reporter's signal handlers belong to the process and what the code map publishes is never freed. Every case but
// `cliOptLevel` therefore runs its scenario in a forked child, and most of these children are meant to die by SIGSEGV.
// The parent then looks for pieces of text in what the child wrote to stderr. The cases with a program load a small one
// from MLIR text in this file. The JIT compiles it in *units*, here of one function each, and names a function's
// compiled body with a prefix: `kLazyBodyPrefix` for the first one (tier 0) and `kHotBodyPrefix` for the one that
// tiering makes later, at a higher level (tier 1).
//
// What the tests establish:
//
// - `cliOptLevel`: the level that `parseCommandLine` records for seven command lines, and that the usage text names
//   `--optimize`.
// - `codeMapKeysPerProcess`: destroying one code-map listener hides its function and leaves the other listener's.
// - `crashTwoThreads`: when a second thread crashes while the first one's report is blocked, the process still ends by
//   the first signal, three pieces of the first report are there, and `SIGABRT`, the second signal, is not named.
// - `crashUnregisteredBelowStack`: a crash on a thread that is not registered is not blamed on a registered one whose
//   stack lies directly above.
// - `loweringMarks`: the report shows what a compile thread was lowering and why, both for the thread that crashed and
//   for a parked one. A thread is *parked* when it is stopped for ever after an LLVM fatal error.
// - `parkedOnlyWhenParked`: a thread that was not parked after such an error is not reported as parked.
// - `parkedListed`: a thread that was parked is listed, with the function it was lowering.
// - `tierBodiesInCodeMap`: the code map names both the tier-0 and the tier-1 body of two functions.
// - `tierCrashInHot` and `tierCrashInColdAfterRedirect`: the first two frames of a backtrace name the bodies that were
//   running, of tier 1 in one case and of tier 0 in the other.
//
// `test/main.cpp` leaves the suite out on macOS. On Windows only `cliOptLevel` is registered. All but the first three
// cases need Linux, and `parkedListed` and the three `tier` cases x86-64 as well. A `tier` case prints SKIP and passes
// if tiering is off for one of the reasons that `loadTierChild` lists.
//
// Among what is not tested: a stack overflow, the perf map, jitdump, registration with a debugger, a full code map,
// more compile threads than the reporter has room for, and the level at which a run really starts, which also depends
// on tiering.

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

/// Checks `cond` in a forked child's scenario. If it is false, prints its text and line on stderr and returns 1 from
/// the enclosing function, which must return an `int`. That is why it is a macro.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if !defined(_WIN32)

/// Runs `scenario` in a forked child, and fails with the child's stderr unless the child exits with status 0.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

/// Gives the crash signals their default actions.
///
/// Called in a child before the crash reporter is installed. The reporter passes a signal on to the action it replaced,
/// so without this an action inherited from the test process could decide how the child ends.
void defaultCrashActions() {
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP})
        std::signal(sig, SIG_DFL);
}

/// Fails unless the child with the result `r` was ended by the signal `sig`. The message starts with `what`, which must
/// not be null, and ends with the child's stderr.
void expectSignal(const ForkedChild::ChildResult &r, int sig, const char *what) {
    if (!WIFSIGNALED(r.status) || WTERMSIG(r.status) != sig)
        TEST_FAIL(std::string(what) + ": status " + std::to_string(r.status) + ", not signal " +
                  std::to_string(sig) + ": " + r.stderrText);
}

/// Returns a description of a linked object named `object`, whose only symbol is the function `name`, 64 bytes of code
/// at the address `at`. Nothing is placed at that address.
eco::jit::JitObject oneFunction(const std::string &object, const std::string &name, uint64_t at) {
    eco::jit::JitObject o;
    o.name = object;
    o.code.push_back({at, at + 64});
    o.symbols.push_back(eco::jit::JitSymbol{name, at, 64, true});
    return o;
}

/// Checks that two code-map listeners in one process do not disturb each other's code.
///
/// Each listener is told of one object, and both functions are found by an address inside them. After the first
/// listener is destroyed, its function is no longer found and the second one's still is. After the second is destroyed,
/// its function is not found either. Two listeners that gave their objects the same key would fail this, because
/// destroying one retires every segment with its keys.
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

/// Set by thread A of `testCrashUnregisteredBelowStack`, in the child, once it has registered with the reporter.
std::atomic<bool> gRegistered{false};

/// Checks that a crash on a thread that is not registered is not taken for one on a registered thread.
///
/// Thread A registers as a compile thread. The stack of thread B, which never registers, ends exactly where A's begins,
/// so B runs at addresses that an overflow of A's stack would reach. A reporter that looked for the crashing thread by
/// its stack address, and allowed for overflows, would take B for A. B raises SIGSEGV. The child must end by that
/// signal. Its report must not mention a JIT compile thread, must say that the crash came before the program started,
/// since the child never calls `markGuestStarted`, and must say that there are no further frames because the thread's
/// stack is not known.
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

/// Runs the child of `testLoweringMarks`, which is meant to end by SIGSEGV.
///
/// A thread registers as a compile thread and records that it is lowering a function, for the reason `kind`. Without
/// `parked` the function is `f`, and that thread crashes. With `parked` the function is `g`, the thread records that it
/// is parked, for the reason "injected", and the main thread crashes. Returns 5 if the crash did not end the process.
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

/// Checks that a report says why a compile thread was lowering a function: nothing for a first call, `speculative` for
/// work done ahead of one, and `tier-up` for tiering.
///
/// For each of the three reasons there are two children, both of which must end by SIGSEGV. In one the compile thread
/// itself crashes, and the first line of the report must end with the function and the mark. In the other the main
/// thread crashes, and the line for the parked thread must end with them.
void testLoweringMarks() {
    // `first` is the end of the report's first line, and `parked` the end of the line for the parked thread.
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

/// Checks that the first of two crashes decides how the process ends.
///
/// The child's stderr is a pipe that is already full, so the report of the first crash, a SIGSEGV on another thread,
/// blocks in its first write. The main thread raises SIGABRT 300 ms later. The parent starts to read the pipe 1.5 s
/// after the fork, which is meant to be after both crashes, but nothing confirms that the second one has happened by
/// then. If it has not, the case can pass without having tested two crashes at once.
///
/// The child must end by SIGSEGV. Its report must contain the first line, the heading of the backtrace and the start of
/// frame 0, and must not contain the text `SIGABRT`. Anything else the second crash might print is not looked for.
///
/// The case forks by itself, because `ForkedChild::runInChild` reads the child's stderr from the start.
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
        // Fill the pipe. On Linux a write of 4096 bytes to a pipe is atomic, so the filler consists of whole lines,
        // which the parent can take out again.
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

/// A program, as MLIR text, whose `main` calls `g` only if `flag` is not zero. Nothing changes `flag` from zero, so `g`
/// is not called, but speculation may lower it. The call is conditional, so `g` is in a unit of its own.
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

/// The program of `kUncalledG` with another `g`, which LLVM cannot compile.
///
/// `g` calls an AVX-512 intrinsic, and the JIT compiles for `x86-64-v3`, which has no AVX-512. LLVM finds that it
/// cannot select an instruction only in the back end, where it reports a fatal error. That is the stage in which a
/// thread doing speculative work can be parked.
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

/// Returns hooks that register the engine's threads with the crash reporter and keep it told what each compile thread
/// is lowering and why. `eco-run` gives its engine hooks that do the same.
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

/// Handles an LLVM fatal error by calling `parkSpeculativeFatal`, as the handler of `eco-run` does, and by raising
/// SIGSEGV if that returns. The crash report then shows whether the thread is wrongly recorded as parked. Never
/// returns.
void preludeThenCrash(void *, const char *reason, bool) {
    eco::run::ToolingOptions t;   // crashReport on
    eco::run::parkSpeculativeFatal(t, reason);
    ::raise(SIGSEGV);
    for (;;)
        ::pause();
}

/// Runs the child of the two parked cases, which is meant to end by SIGSEGV.
///
/// Loads the program `mlir` under the crash reporter, with two compile threads and speculation, and waits for the
/// speculative lowering of `g` to meet an LLVM fatal error. The program itself is not run. With `beforeBackend` the
/// hook that announces the unit raises the error. That is before the back end, where a thread is not parked, so
/// `preludeThenCrash` crashes on it. Without `beforeBackend` the program must bring about the error in the back end;
/// the thread is parked, and the main thread then crashes.
///
/// Returns 2 if the load failed, 3 if with `beforeBackend` the process was still there after 20 s, 4 if without it the
/// engine did not count exactly one such error within about 20 s, and 5 if the last crash did not end the process.
///
/// Speculation needs a second CPU. If only one is available, `g` is not lowered and the result is 3 or 4.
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
        std::this_thread::sleep_for(20s);   // The crash should end the process sooner.
        return 3;
    }
    for (int i = 0; i < 20000 && p->lazyTotals().specFatal == 0; ++i)
        std::this_thread::sleep_for(1ms);
    if (p->lazyTotals().specFatal != 1)
        return 4;
    ::raise(SIGSEGV);
    return 5;
}

/// Checks that a thread is not reported as parked if an LLVM fatal error did not park it.
///
/// The error comes in a speculative job, before the back end. There the thread might hold a lock that the other threads
/// need, so it must not be parked. The child must end by SIGSEGV, with a report that puts the crash on a compile thread
/// lowering `g` speculatively. The word `parked` must not appear anywhere in the child's stderr.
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

/// Checks that a thread parked by an LLVM fatal error in the back end is listed when another thread crashes later.
///
/// The child must end by SIGSEGV. Its report must have a line for a compile thread, and at or after it the text
/// `parked after LLVM error` and the mark for a speculative lowering of `g`. The reason that LLVM gave is not checked.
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

/// The program of the three `tier` cases, as MLIR text. What `main` does depends on `calls`, which it reads and raises
/// by one on each call:
///
/// - at 0 it calls `probe(1)` and returns 2;
/// - at 1 it calls `probe(0)`, which crashes by loading from address 0;
/// - at any other value it calls `spin`, which loops until `go` is not zero and then loads from the address `go` - 1.
///   That is address 0, and a crash, if `go` is 1.
///
/// `main` does something with the result of each call before it returns, so no call is a tail call, and its frame is
/// still on the stack when a callee crashes. `probe` and `spin` are marked `noinline` to keep frames of their own.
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

/// A listener that records the code symbols of every object it is told of, except symbols without a size.
///
/// It must be registered after the code-map listener. It then shows whether the code map already had each symbol when
/// the later listeners were told of it. A mutex guards the record, because objects arrive on the threads that link them
/// while the test reads.
struct RecordingListener final : eco::jit::JitObjectListener {
    /// One recorded symbol.
    struct Symbol {
        std::string object, name;
        uint64_t address = 0;
        bool mapped = false;   ///< Whether the code map gave this name for `address` when the object arrived.
    };
    std::mutex mutex;
    std::vector<Symbol> symbols;   ///< Guarded by `mutex`.
    void objectLinked(const eco::jit::JitObject &object) override {
        std::lock_guard<std::mutex> lock(mutex);
        for (const eco::jit::JitSymbol &s : object.symbols) {
            if (!s.code || s.size == 0)
                continue;
            const eco::run::JitCodeRange *r = eco::run::findJitCode(s.address);
            symbols.push_back({object.name, s.name, s.address, r && s.name == r->name});
        }
    }
    /// Returns a copy of what has been recorded so far. May be called while objects arrive.
    std::vector<Symbol> snapshot() {
        std::lock_guard<std::mutex> lock(mutex);
        return symbols;
    }
};

/// The program of a `tier` case with the listeners that its engine points to.
///
/// The program is the last member so that it is destroyed before the listeners. The cases keep their `TierChild` in a
/// static variable of the child, which ends without destroying it.
struct TierChild {
    std::unique_ptr<eco::jit::JitObjectListener> codeMap;
    RecordingListener recorder;
    std::optional<eco::jit::LinkedProgram> program;   ///< Empty until `loadTierChild` has loaded it.
};

/// Loads `kTierCrash` into `c`, under the crash reporter and with the two listeners of `c`, and tells the engine that
/// main is about to start.
///
/// Tiering is in forced mode: a unit that may tier is queued for tier 1 without having to be found hot. The base level
/// is 0 and speculation is off. Environment variables put each function in a unit of its own, give every function a
/// frame pointer, which the backtrace needs, and turn off copies of small functions in other units. Four variables for
/// tiering, the call census and the unit log are cleared, so that the caller's settings of these do not count. Some of
/// the variables set or cleared here are read only once in a process, so a change made here to one that the test
/// process read before the fork has no effect.
///
/// Returns 0 if the program is ready. Returns 77, which makes the case a skip, if the load turned tiering off because
/// the build has not recorded that the public libunwind locks its cache, or because the process cannot use the barrier
/// that tier-1 code needs to be published while the program runs. It would also return 77 for `TierOff::Timer`, a
/// reason that a load with the default detector, as here, does not give. Returns 2 if the load failed, and 3 if tiering
/// is off for another reason.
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

/// Returns the number of the unit that holds the function `name`, which must be a function of the program of `e`: for
/// any other name the result is the unit of its first function. `main` is called `eco_main` here.
uint32_t tierUnitOf(const eco::jit::LazyEngine &e, const std::string &name) {
    return e.plan().index.functions[e.plan().index.byName.lookup(name)].unit;
}

/// Waits until the units of all the functions `names` are at tier 1, which means that calls through their stubs now
/// reach the tier-1 bodies. Returns false if that has not happened after 60,000 looks, 1 ms apart.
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

/// Returns whether the child with the result `r` found tiering off for a reason that makes the case `name` a skip. If
/// so, it also prints a SKIP line with the child's stderr, which gives the reason.
bool tierSkipped(const ForkedChild::ChildResult &r, const char *name) {
    if (WIFEXITED(r.status) && WEXITSTATUS(r.status) == 77) {
        std::printf("SKIP JitTooling/%s: %s", name, r.stderrText.c_str());
        return true;
    }
    return false;
}

/// Returns the line for frame `n` of the crash report `report`, without its newline, or "" if there is none.
std::string frameLine(const std::string &report, int n) {
    const std::string key = "eco-run:   #" + std::to_string(n) + " 0x";
    const size_t at = report.find(key);
    if (at == std::string::npos)
        return "";
    return report.substr(at, report.find('\n', at) - at);
}

/// Returns whether `line`, a frame line of a crash report, puts the frame in the JIT function named exactly `name`. A
/// frame in a stub does not count.
bool frameIs(const std::string &line, const std::string &name) {
    return line.find(" " + name + "+0x") != std::string::npos &&
           line.size() >= 6 && line.compare(line.size() - 6, 6, " [jit]") == 0;
}

/// Checks that the code map names both bodies of `eco_main` and `probe` once their units are at tier 1.
///
/// Each function must have been announced with exactly one tier-0 and one tier-1 body. For each body, the code map must
/// have named it when the listener after the code map's was told of it, and must still name it at the end. The tier-1
/// bodies must be in objects whose names start with `eco-hot-`, and the tier-0 bodies must not. No other symbol is
/// checked. The child must exit with status 0, unless the case is skipped.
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

/// Checks that a crash in tier-1 code is reported with the names of the tier-1 bodies.
///
/// `main` is called once, and again when it and `probe` are at tier 1. The second call crashes in `probe`. The child
/// must end by SIGSEGV, with a first line that gives fault address 0, and frames 0 and 1 must be the tier-1 bodies of
/// `probe` and `eco_main`. The case is passed without these checks if it is skipped.
void testTierCrashInHot() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        static TierChild c;
        if (int rc = loadTierChild(c))
            return rc;
        CHILD_CHECK(c.program->entry() == 2);
        CHILD_CHECK(waitHot(*c.program->engine, {"eco_main", "probe"}));
        c.program->entry();   // Calls `probe(0)`, which crashes.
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

/// Checks that code still running in a tier-0 body is reported as that body after its function has moved to tier 1.
///
/// `main` calls `spin`, which loops in its tier-0 body. A helper thread waits until `spin` and `eco_main` are at tier
/// 1, so that new calls would reach their tier-1 bodies, and only then lets `spin` go on and crash. The child must end
/// by SIGSEGV, and frames 0 and 1 must be the tier-0 bodies of `spin` and `eco_main`. The case is passed without these
/// checks if it is skipped.
///
/// `loadTierChild` has already let the tier-1 work on `main` begin. The case relies on entering `main` before that work
/// is done, and nothing makes sure of it.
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
        *reinterpret_cast<volatile int64_t *>((*globals)[0]) = 2;   // Makes `main` call `spin`.
        auto *go = reinterpret_cast<std::atomic<int64_t> *>((*globals)[1]);
        std::thread helper([&e, go] {
            if (!waitHot(e, {"eco_main", "spin"})) {
                std::fprintf(stderr, "spin never became hot\n");
                ::_exit(6);
            }
            go->store(1);
        });
        helper.detach();
        c.program->entry();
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

/// Checks the level that `parseCommandLine` records in `Options::optLevel` for seven command lines, in the test
/// process.
///
/// It is 0 without a level option and 2 for `--optimize`. If there are several such options, `--optimize` and `-O<n>`
/// alike, the last one counts. An `--optimize` after `--` belongs to the program and changes nothing. The usage text
/// must also contain `--optimize`. How a run uses the recorded level is not checked here.
void testCliOptLevel() {
    // `args` is the command line without the program name, and `want` the level that must be recorded.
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
