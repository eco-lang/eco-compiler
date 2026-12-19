// Unit tests for `eco::runProgram` (runtime/src/platform/ProgramStart.cpp), the two parts of process setup, and
// `EcoRunner::Options::programThread` (plans/eco-run-jit-02-program-start.md, "Tests", PS-1 to PS-11), and for the
// signal storm test hook of the start sequence (plans/eco-run-tiering-04-mutator-signals.md, PS-12 and PS-13).
//
// Unless a case says otherwise the hooks are fakes that append their name to `g_record`, so the sequence is what is
// tested. Each case runs in a spawned child (the PlatformServices isolated suite), so heap, thread, signal-handler
// and environment state do not leak between cases.

#include "ProgramStartTest.hpp"

#include "../../elm-kernel/src/KernelExports.h"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/codegen/EcoRunner.hpp"
#include "../../runtime/src/platform/ProgramStart.hpp"
#include "../../runtime/src/platform/SignalReserve.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../TestSuite.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>
#include <string>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <pthread.h>
#include <unistd.h>
#endif

// The Eco kernel's aggregate GC-root registrar, linked whole into the test binary (EcoKernel_MVar).
extern "C" void Eco_Kernel_register_all_gc_roots();

namespace {

// The names of the fake hooks, in the order they ran.
std::vector<std::string> g_record;

// An identity of the calling thread that can be compared across threads.
#if defined(_WIN32)
using ThreadId = DWORD;
ThreadId currentThread() { return GetCurrentThreadId(); }
bool sameThread(ThreadId a, ThreadId b) { return a == b; }
#else
using ThreadId = pthread_t;
ThreadId currentThread() { return pthread_self(); }
bool sameThread(ThreadId a, ThreadId b) { return pthread_equal(a, b) != 0; }
#endif

// What the fake hooks observe, for the checks after the run.
struct Seen {
    int exitCodeBeforeMain = -1;    // eco_get_exit_code() inside beforeMain
    bool heapInMain = false;        // whether callMain ran with a thread heap
    ThreadId mainThread{};          // the thread callMain ran on
    uint64_t majorsAfterMain = 0;   // major_gc_count as afterMain read it
};
Seen g_seen;

// Configures the fake hooks' outcomes.
struct Behaviour {
    bool stackMapOk = true;
    bool beforeMainOk = true;
    bool mainOk = true;
    int exitCode = 0;        // what callMain records with eco_set_exit_code (0: nothing)
    int64_t mainValue = 0;   // what callMain stores
    void (*mainBody)() = nullptr;
};

// The fake hooks, each recording its name.
void fakeRoots() { g_record.push_back("roots"); }
void fakeGlobals() { g_record.push_back("globals"); }
void fakeEffects() { g_record.push_back("effects"); }

bool fakeStackMap(void *c) {
    g_record.push_back("stackmap");
    return static_cast<Behaviour *>(c)->stackMapOk;
}

bool fakeBeforeMain(void *c) {
    g_record.push_back("before");
    g_seen.exitCodeBeforeMain = eco_get_exit_code();
    return static_cast<Behaviour *>(c)->beforeMainOk;
}

bool fakeCallMain(void *c, int64_t *v) {
    auto &b = *static_cast<Behaviour *>(c);
    g_record.push_back("main");
    g_seen.heapInMain = Elm::Allocator::instance().getCurrentThreadHeap() != nullptr;
    g_seen.mainThread = currentThread();
    if (b.mainBody) b.mainBody();
    if (b.exitCode != 0) eco_set_exit_code(b.exitCode);
    *v = b.mainValue;
    return b.mainOk;
}

void fakeAfterMain(void *) {
    g_record.push_back("after");
    g_seen.majorsAfterMain = Elm::Allocator::instance().getCombinedStats().major_gc_count;
}

// Hooks with every field set to a fake, on the calling thread.
eco::ProgramHooks fakeHooks(Behaviour &b) {
    eco::ProgramHooks h;
    h.context = &b;
    h.registerKernelGcRoots = &fakeRoots;
    h.installStackMap = &fakeStackMap;
    h.initGlobals = &fakeGlobals;
    h.registerEffectManagers = &fakeEffects;
    h.beforeMain = &fakeBeforeMain;
    h.callMain = &fakeCallMain;
    h.afterMain = &fakeAfterMain;
    h.newThread = false;
    h.honourExitMajorGc = false;
    return h;
}

bool hasThreadHeap() { return Elm::Allocator::instance().getCurrentThreadHeap() != nullptr; }

// Discards the heap and reinstalls the environment's configuration, as `EcoRunner::reset` does.
void resetHeap() {
    uint32_t jitter = 0;
    const Elm::HeapConfig cfg = Elm::Allocator::environmentConfig(Elm::HeapConfig(), jitter);
    Elm::AllocatorTestAccess::reset(Elm::Allocator::instance(), &cfg);
}

std::string joined(const std::vector<std::string> &v) {
    std::string s;
    for (const auto &x : v) s += (s.empty() ? "" : ",") + x;
    return s;
}

// PS-1: a calling-thread run calls every hook once, in the order of HEAP_104.
void testOrder() {
    g_record.clear();
    Behaviour b;
    eco::ProgramHooks h = fakeHooks(b);
    eco_set_exit_code(7);
    const ThreadId self = currentThread();
    const eco::ProgramResult r = eco::runProgram(h);
    if (joined(g_record) != "roots,stackmap,globals,effects,before,main,after")
        TEST_FAIL("order was " + joined(g_record));
    TEST_ASSERT(r.status == eco::ProgramStatus::Ran);
    TEST_ASSERT(g_seen.exitCodeBeforeMain == 0);
    TEST_ASSERT(g_seen.heapInMain);
    TEST_ASSERT(!hasThreadHeap());
    TEST_ASSERT(!r.onNewThread);
    TEST_ASSERT(sameThread(g_seen.mainThread, self));
}

// PS-2: the exit code is the one main recorded, and the main value is what callMain stored.
void testExitCodeAndValue() {
    g_record.clear();
    Behaviour b;
    b.exitCode = 3;
    b.mainValue = 41;
    const eco::ProgramResult r = eco::runProgram(fakeHooks(b));
    TEST_ASSERT(r.status == eco::ProgramStatus::Ran);
    TEST_ASSERT(r.exitCode == 3);
    TEST_ASSERT(r.mainValue == 41);
}

// One frame of about 4 KiB that the compiler cannot drop or turn into a loop: the buffer is volatile, both of its
// ends are written (so every stack page is touched), and it is read after the recursive call.
__attribute__((noinline)) int64_t deepFrames(int64_t n) {
    volatile char buf[4096];
    buf[0] = static_cast<char>(n);
    buf[sizeof(buf) - 1] = static_cast<char>(n >> 8);
    if (n == 0) return 0;
    const int64_t r = deepFrames(n - 1);
    return r + 1 + (buf[0] - static_cast<char>(n)) + (buf[sizeof(buf) - 1] - static_cast<char>(n >> 8));
}

int64_t g_depthReached = 0;
size_t g_mainStackSize = 0;

// Recurses 10,000 frames of 4 KiB (about 40 MiB: more than glibc's 8 MiB main stack and musl's 128 KiB thread
// default), and records the running thread's stack size where the platform tells it.
void deepMainBody() {
    g_depthReached = deepFrames(10000);
#if defined(__linux__)
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) == 0) {
        pthread_attr_getstacksize(&attr, &g_mainStackSize);
        pthread_attr_destroy(&attr);
    }
#elif defined(__APPLE__)
    g_mainStackSize = pthread_get_stacksize_np(pthread_self());
#endif
}

// PS-3: with newThread, main runs on a thread of its own with kProgramStackSize bytes of stack.
void testDeepRecursionOnNewThread() {
    g_record.clear();
    Behaviour b;
    b.mainBody = &deepMainBody;
    eco::ProgramHooks h = fakeHooks(b);
    h.newThread = true;
    const ThreadId self = currentThread();
    const eco::ProgramResult r = eco::runProgram(h);
    TEST_ASSERT(r.status == eco::ProgramStatus::Ran);
    TEST_ASSERT(r.onNewThread);
    TEST_ASSERT(g_depthReached == 10000);
    TEST_ASSERT(!sameThread(g_seen.mainThread, self));
#if defined(__linux__) || defined(__APPLE__)
    TEST_ASSERT(g_mainStackSize >= eco::kProgramStackSize);
#endif
}

// PS-4: a failing stack-map hook stops the run before any compiled code, and the thread heap is gone.
void testStackMapFailure() {
    g_record.clear();
    Behaviour b;
    b.stackMapOk = false;
    const eco::ProgramResult r = eco::runProgram(fakeHooks(b));
    TEST_ASSERT(r.status == eco::ProgramStatus::StackMapFailed);
    if (joined(g_record) != "roots,stackmap") TEST_FAIL("record was " + joined(g_record));
    TEST_ASSERT(!hasThreadHeap());
}

// PS-5: a failing beforeMain stops the run; neither main nor afterMain runs.
void testBeforeMainFailure() {
    g_record.clear();
    Behaviour b;
    b.beforeMainOk = false;
    const eco::ProgramResult r = eco::runProgram(fakeHooks(b));
    TEST_ASSERT(r.status == eco::ProgramStatus::BeforeMainFailed);
    if (joined(g_record) != "roots,stackmap,globals,effects,before") TEST_FAIL("record was " + joined(g_record));
    TEST_ASSERT(!hasThreadHeap());
}

// PS-6: a failing callMain still runs afterMain; the result carries no exit code.
void testMainFailure() {
    g_record.clear();
    Behaviour b;
    b.mainOk = false;
    b.exitCode = 5;
    const eco::ProgramResult r = eco::runProgram(fakeHooks(b));
    TEST_ASSERT(r.status == eco::ProgramStatus::MainFailed);
    if (joined(g_record) != "roots,stackmap,globals,effects,before,main,after")
        TEST_FAIL("record was " + joined(g_record));
    TEST_ASSERT(!hasThreadHeap());
    TEST_ASSERT(r.exitCode == 0);
}

// PS-7: each required hook missing in turn gives BadHooks, with nothing called and no heap touched.
void testBadHooks() {
    for (int i = 0; i < 4; ++i) {
        g_record.clear();
        Behaviour b;
        eco::ProgramHooks h = fakeHooks(b);
        switch (i) {
            case 0: h.registerKernelGcRoots = nullptr; break;
            case 1: h.installStackMap = nullptr; break;
            case 2: h.registerEffectManagers = nullptr; break;
            case 3: h.callMain = nullptr; break;
        }
        const eco::ProgramResult r = eco::runProgram(h);
        TEST_ASSERT(r.status == eco::ProgramStatus::BadHooks);
        TEST_ASSERT(g_record.empty());
        TEST_ASSERT(!hasThreadHeap());
    }
}

// PS-8: runs with the real kernel registrars can be repeated after a heap reset, and the exit-time major
// collection happens exactly when the host honours ECO_GC_EXIT_MAJOR.
void testReuseAndExitMajor() {
    auto run = [](bool honour) {
        g_record.clear();
        Behaviour b;
        eco::ProgramHooks h = fakeHooks(b);
        h.registerKernelGcRoots = &Eco_Kernel_register_all_gc_roots;
        h.registerEffectManagers = &eco_register_all_effect_managers;
        h.honourExitMajorGc = honour;
        return eco::runProgram(h);
    };
    TEST_ASSERT(run(false).status == eco::ProgramStatus::Ran);
    resetHeap();
    TEST_ASSERT(run(false).status == eco::ProgramStatus::Ran);
#if ENABLE_GC_STATS
    setenv("ECO_GC_EXIT_MAJOR", "1", 1);
    resetHeap();
    TEST_ASSERT(run(true).status == eco::ProgramStatus::Ran);
    {
        const uint64_t after = Elm::Allocator::instance().getCombinedStats().major_gc_count;
        if (after != g_seen.majorsAfterMain + 1)
            TEST_FAIL("honoured: " + std::to_string(g_seen.majorsAfterMain) + " majors after main, " +
                      std::to_string(after) + " after the run");
    }
    resetHeap();
    TEST_ASSERT(run(false).status == eco::ProgramStatus::Ran);
    {
        const uint64_t after = Elm::Allocator::instance().getCombinedStats().major_gc_count;
        if (after != g_seen.majorsAfterMain)
            TEST_FAIL("not honoured: " + std::to_string(g_seen.majorsAfterMain) + " majors after main, " +
                      std::to_string(after) + " after the run");
    }
    unsetenv("ECO_GC_EXIT_MAJOR");
#endif
}

// The PS-9/PS-10 module: `deep` recurses %N% frames of 4 KiB each, and main prints the depth reached.
const char *kDeepModule = R"mlir(
module {
  llvm.func @deep(%n: i64) -> i64 {
    %c0 = llvm.mlir.constant(0 : i64) : i64
    %c1 = llvm.mlir.constant(1 : i64) : i64
    %size = llvm.mlir.constant(4096 : i64) : i64
    %buf = llvm.alloca %size x i8 : (i64) -> !llvm.ptr
    llvm.store volatile %n, %buf : i64, !llvm.ptr
    %done = llvm.icmp "eq" %n, %c0 : i64
    llvm.cond_br %done, ^base, ^rec
  ^base:
    llvm.return %c0 : i64
  ^rec:
    %m = llvm.sub %n, %c1 : i64
    %r = llvm.call @deep(%m) : (i64) -> i64
    %back = llvm.load volatile %buf : !llvm.ptr -> i64
    %zero = llvm.sub %back, %n : i64
    %r1 = llvm.add %r, %c1 : i64
    %s = llvm.add %r1, %zero : i64
    llvm.return %s : i64
  }

  func.func @main() -> i64 {
    %n = arith.constant %N% : i64
    %r = llvm.call @deep(%n) : (i64) -> i64
    eco.dbg %r : i64
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
)mlir";

std::string deepModule(int depth) {
    std::string s = kDeepModule;
    const std::string key = "%N%";
    s.replace(s.find(key), key.size(), std::to_string(depth));
    return s;
}

// PS-9: with programThread, EcoRunner runs a recursion of about 40 MiB, which overflows the 8 MiB main stack.
void testRunnerProgramThreadDeepRecursion() {
    eco::EcoRunner::Options o;
    o.programThread = true;
    eco::EcoRunner runner(o);
    runner.reset();
    const eco::RunResult r = runner.run(deepModule(10000));
    if (!r.success) TEST_FAIL("run failed: " + r.errorMessage);
    if (r.output.find("10000") == std::string::npos) TEST_FAIL("output was: " + r.output);
}

// PS-10: with programThread and no capture, the program prints to the calling thread's print destination, and
// that destination is unchanged afterwards.
void testRunnerProgramThreadCarriesStream() {
    eco::EcoRunner::Options o;
    o.programThread = true;
    o.captureOutput = false;
    eco::EcoRunner runner(o);
    runner.reset();
    std::ostringstream s;
    eco_set_output_stream(&s);
    const eco::RunResult r = runner.run(deepModule(10));
    const void *after = eco_get_output_stream();
    eco_set_output_stream(nullptr);
    if (!r.success) TEST_FAIL("run failed: " + r.errorMessage);
    if (s.str().find("10") == std::string::npos) TEST_FAIL("stream got: " + s.str());
    TEST_ASSERT(after == &s);
}

#if !defined(_WIN32)
// PS-11: initProgramProcess installs no signal handler; installExitStatistics installs the statistics handler
// with exactly the flags a later handler chains to (SA_NODEFER, no SA_SIGINFO, no SA_ONSTACK).
void testStatisticsHandlersSeparate() {
    struct sigaction before{}, mid{}, after{};
    sigaction(SIGTERM, nullptr, &before);
    eco::initProgramProcess();
    sigaction(SIGTERM, nullptr, &mid);
    TEST_ASSERT(mid.sa_handler == before.sa_handler);
    TEST_ASSERT(mid.sa_flags == before.sa_flags);
    eco::installExitStatistics();
    sigaction(SIGTERM, nullptr, &after);
#if ENABLE_GC_STATS
    TEST_ASSERT(after.sa_handler != before.sa_handler);
    TEST_ASSERT((after.sa_flags & SA_NODEFER) != 0);
    TEST_ASSERT((after.sa_flags & SA_SIGINFO) == 0);
    TEST_ASSERT((after.sa_flags & SA_ONSTACK) == 0);
#else
    TEST_ASSERT(after.sa_handler == before.sa_handler);
#endif
}
#endif

}  // namespace

#if ECO_SIGNAL_STORM_HOOK

// What the body of PS-12's main found.
struct StormSeen {
    bool pipeOk = false;
    uint64_t handledInMain = 0;
};
StormSeen g_storm;

// The lines of `path`, or none when it cannot be read.
std::vector<std::string> linesOf(const std::string &path) {
    std::vector<std::string> out;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) out.push_back(line);
    return out;
}

// The number after `key` ("sent=") in a report line, or -1.
long long reportField(const std::string &line, const std::string &key) {
    const auto at = line.find(" " + key);
    if (at == std::string::npos) return -1;
    return std::atoll(line.c_str() + at + 1 + key.size());
}

// The body of the stormed main: it waits until the handler has run 200 times, however long the
// sender takes, sleeps once more, and pushes 64 KiB through a pipe that a second thread drains.
void stormedMainBody() {
    while (eco::testSignalStormHandled() < 200) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    int fds[2];
    if (::pipe(fds) != 0) return;
    constexpr size_t kTotal = 64 * 1024;
    std::string got;
    std::thread reader([&] {
        sigset_t all;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, nullptr);
        char buf[1024];
        for (;;) {
            const ssize_t n = ::read(fds[0], buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            got.append(buf, static_cast<size_t>(n));
        }
    });
    std::string data(kTotal, 'x');
    for (size_t i = 0; i < kTotal; ++i) data[i] = static_cast<char>('a' + i % 23);
    FILE *out = ::fdopen(fds[1], "w");
    bool wroteAll = false;
    if (out) {
        std::setvbuf(out, nullptr, _IONBF, 0);
        wroteAll = std::fwrite(data.data(), 1, kTotal, out) == kTotal && std::ferror(out) == 0;
        std::fclose(out);
    } else {
        ::close(fds[1]);
    }
    reader.join();
    ::close(fds[0]);
    g_storm.pipeOk = wroteAll && got == data;
    g_storm.handledInMain = eco::testSignalStormHandled();
}

struct sigaction sampleSignalAction() {
    struct sigaction sa {};
    ::sigaction(eco::platform::kSampleSignal, nullptr, &sa);
    return sa;
}

// PS-12: with ECO_TEST_SIGNAL_STORM_HZ set, every run in the process is stormed (an in-process host
// runs many programs), the program is unharmed, each run reports one line with handled = sent, and
// the signal stays reserved.
void testSignalStorm() {
    const std::string dir = (std::filesystem::temp_directory_path() /
                             ("eco-program-start-storm-" + std::to_string(::getpid()))).string();
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    setenv("ECO_TEST_SIGNAL_STORM_HZ", "2000", 1);
    setenv("ECO_TEST_SIGNAL_STORM_REPORT", dir.c_str(), 1);
    TEST_ASSERT(eco_signal_reserved(eco::platform::kSampleSignal) == 0);

    for (int run = 0; run < 3; ++run) {
        if (run > 0) resetHeap();
        g_record.clear();
        g_storm = StormSeen{};
        Behaviour b;
        b.mainBody = &stormedMainBody;
        b.mainValue = 11 + run;
        eco::ProgramHooks h = fakeHooks(b);
        h.newThread = run != 1;   // on a thread of its own, on the calling thread, and again
        const eco::ProgramResult r = eco::runProgram(h);
        TEST_ASSERT(r.status == eco::ProgramStatus::Ran);
        TEST_ASSERT(r.mainValue == 11 + run);
        if (joined(g_record) != "roots,stackmap,globals,effects,before,main,after")
            TEST_FAIL("record was " + joined(g_record));
        TEST_ASSERT(g_storm.pipeOk);
        TEST_ASSERT(g_storm.handledInMain >= 200);

        const std::vector<std::string> lines = linesOf(dir + "/storm.txt");
        if (lines.size() != static_cast<size_t>(run + 1))
            TEST_FAIL("after run " + std::to_string(run) + " the report has " + std::to_string(lines.size()) +
                      " lines");
        const std::string &line = lines.back();
        const long long sent = reportField(line, "sent="), handled = reportField(line, "handled=");
        std::cout << "  " << line << std::endl;
        if (std::atoll(line.c_str()) != static_cast<long long>(::getpid()))
            TEST_FAIL("the line does not start with this pid: " + line);
        if (handled < 200 || sent != handled)
            TEST_FAIL("run " + std::to_string(run) + ": " + line);
        TEST_ASSERT(line.find(" argv=") != std::string::npos);
        TEST_ASSERT(line.find("--isolated-child") != std::string::npos);

        TEST_ASSERT(eco_signal_reserved(eco::platform::kSampleSignal) == 1);
        const struct sigaction sa = sampleSignalAction();
        TEST_ASSERT((sa.sa_flags & eco::platform::kSampleSignalFlags) == eco::platform::kSampleSignalFlags);
    }

    // A run that finds somebody else's handler is not stormed, and says so.
    struct sigaction foreign {};
    foreign.sa_handler = [](int) {};
    sigemptyset(&foreign.sa_mask);
    TEST_ASSERT(::sigaction(eco::platform::kSampleSignal, &foreign, nullptr) == 0);
    resetHeap();
    {
        g_record.clear();
        Behaviour b;
        TEST_ASSERT(eco::runProgram(fakeHooks(b)).status == eco::ProgramStatus::Ran);
        const std::vector<std::string> lines = linesOf(dir + "/storm.txt");
        TEST_ASSERT(lines.size() == 4);
        if (lines.back().find(" skipped argv=") == std::string::npos) TEST_FAIL("not skipped: " + lines.back());
        TEST_ASSERT(sampleSignalAction().sa_handler == foreign.sa_handler);
    }
    unsetenv("ECO_TEST_SIGNAL_STORM_HZ");
    unsetenv("ECO_TEST_SIGNAL_STORM_REPORT");
    std::filesystem::remove_all(dir);
}

// PS-13: without the variable, and with a value that is not a rate, a run installs nothing,
// reserves nothing and writes no report.
void testNoSignalStormByDefault() {
    const std::string dir = (std::filesystem::temp_directory_path() /
                             ("eco-program-start-nostorm-" + std::to_string(::getpid()))).string();
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    unsetenv("ECO_TEST_SIGNAL_STORM_HZ");
    setenv("ECO_TEST_SIGNAL_STORM_REPORT", dir.c_str(), 1);
    const char *values[] = {nullptr, "", "0", "-5", "100001", "12x", "fast"};
    bool first = true;
    for (const char *v : values) {
        if (v) setenv("ECO_TEST_SIGNAL_STORM_HZ", v, 1);
        if (!first) resetHeap();
        first = false;
        g_record.clear();
        Behaviour b;
        TEST_ASSERT(eco::runProgram(fakeHooks(b)).status == eco::ProgramStatus::Ran);
        TEST_ASSERT(sampleSignalAction().sa_handler == SIG_DFL);
        TEST_ASSERT(eco_signal_reserved(eco::platform::kSampleSignal) == 0);
        TEST_ASSERT(eco::testSignalStormHandled() == 0);
        TEST_ASSERT(!std::filesystem::exists(dir + "/storm.txt"));
    }
    unsetenv("ECO_TEST_SIGNAL_STORM_HZ");
    unsetenv("ECO_TEST_SIGNAL_STORM_REPORT");
    std::filesystem::remove_all(dir);
}

#endif // ECO_SIGNAL_STORM_HOOK

void registerProgramStartTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
    suite.add(Testing::TestCase("program-start/PS-1 order", testOrder));
    suite.add(Testing::TestCase("program-start/PS-2 exit code and value", testExitCodeAndValue));
    suite.add(Testing::TestCase("program-start/PS-3 deep recursion on the new thread", testDeepRecursionOnNewThread));
    suite.add(Testing::TestCase("program-start/PS-4 stack map failure", testStackMapFailure));
    suite.add(Testing::TestCase("program-start/PS-5 beforeMain failure", testBeforeMainFailure));
    suite.add(Testing::TestCase("program-start/PS-6 main failure", testMainFailure));
    suite.add(Testing::TestCase("program-start/PS-7 bad hooks", testBadHooks));
    suite.add(Testing::TestCase("program-start/PS-8 reuse and exit major", testReuseAndExitMajor));
#if !defined(__APPLE__)   // TEMP(mac-jit-sigbus): EcoRunner's JIT link fails on macOS ("no address for
                          // __eco_body.eco_main"); with the JIT suites in test/main.cpp
    suite.add(Testing::TestCase("program-start/PS-9 programThread deep recursion", testRunnerProgramThreadDeepRecursion));
    suite.add(Testing::TestCase("program-start/PS-10 programThread carries the caller's stream",
                                testRunnerProgramThreadCarriesStream));
#endif
#if !defined(_WIN32)
    suite.add(Testing::TestCase("program-start/PS-11 statistics handlers are separate", testStatisticsHandlersSeparate));
#endif
#if ECO_SIGNAL_STORM_HOOK
    suite.add(Testing::TestCase("program-start/PS-12 the signal storm hook storms every run", testSignalStorm));
    suite.add(Testing::TestCase("program-start/PS-13 no signal storm unless asked", testNoSignalStormByDefault));
#endif
}
