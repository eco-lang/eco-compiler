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
            root, eco::jit::currentLoweringReason() == eco::jit::LowerReason::Speculative);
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
            eco::run::noteCrashReporterLowering(root, spec);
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
#endif
#if defined(__linux__) && defined(__x86_64__)
    suite.add(Testing::TestCase("JitTooling/parkedListed", testParkedListed));
#endif
    (void)suite;
}
