// Hosts leave the order of a program's start, and what happens when a step fails, to `eco::runProgram`. A step moved,
// skipped or run twice could still let most programs work, and show up only as a rare collector fault. These tests
// check that sequence directly. They also cover the process setup beside it, `eco::initProgramProcess` and
// `eco::installExitStatistics`, and running a program on a thread of its own through
// `EcoRunner::Options::programThread`.
//
// `runProgram` takes the steps that differ between hosts as hooks, which are function pointers. Most cases pass fakes:
// `fakeHooks` builds a set in which each hook appends its name to `g_record`. A `Behaviour` says what the fakes return
// and do, and `g_seen` keeps what they observed. No compiled Elm code runs, except that PS-9 and PS-10 compile and run
// a small hand-written MLIR module. State left in the process matters to many cases, such as the heap, signal handlers
// and environment variables, so they rely on the isolated suite to run each in a spawned child.
//
// What the cases check:
// - PS-1: the order of the hooks, each called once; the exit code is reset before `beforeMain`; `main` has a heap,
//   which is gone after the run; and the run stays on the calling thread when no new one is asked for.
// - PS-2: the result carries the recorded exit code and the main value.
// - PS-3: with `newThread`, `main` runs on another thread and can recurse through about 40 MiB of stack. On Linux and
//   macOS the size of that stack is checked too.
// - PS-4, PS-5: a stack-map or `beforeMain` hook that fails ends the run there, without a heap left.
// - PS-6: after a `callMain` that fails, `afterMain` still runs and the result's exit code is 0.
// - PS-7: each of the four required hooks, when missing, is refused before any hook is called.
// - PS-8: runs with real kernel registrars can be repeated after a heap reset. With GC statistics compiled in, the
//   major collection at the end of a run happens if the host honours `ECO_GC_EXIT_MAJOR`, and not if it does not.
// - PS-9, PS-10: with `programThread`, a program can recurse deeply, and prints to the caller's print destination.
// - PS-11: `initProgramProcess` leaves the handler and flags of SIGTERM alone, and `installExitStatistics` replaces the
//   handler if GC statistics are compiled in.
// - PS-12, PS-13: the signal storm, a test hook of `ProgramStart.hpp` that sends the program's thread a stream of
//   signals. Three runs in one process that ask for it are stormed. A run that finds a foreign handler is not, and
//   neither are runs that do not ask or that give an invalid rate.
//
// PS-9 and PS-10 are not registered on macOS, PS-11 not on Windows, and PS-12 and PS-13 only where
// `ECO_SIGNAL_STORM_HOOK` is 1.
//
// Among what is not tested: a null `beforeMain` or `afterMain`, hooks that throw, a new thread that cannot be created,
// a program that calls `exit`, the statistics that are printed at exit, and any stdio or SIGPIPE effect of
// `initProgramProcess`.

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

/// Registers the GC roots of the Eco kernel for the calling thread's heap. The Eco kernel defines it.
extern "C" void Eco_Kernel_register_all_gc_roots();

namespace {

/// The names of the fake hooks called since the vector was last cleared, in call order.
std::vector<std::string> g_record;

#if defined(_WIN32)
/// The identity of a thread, to be compared with `sameThread`. It identifies the thread only while that exists.
using ThreadId = DWORD;
/// Returns the identity of the calling thread.
ThreadId currentThread() { return GetCurrentThreadId(); }
/// Returns whether `a` and `b` identify the same thread.
bool sameThread(ThreadId a, ThreadId b) { return a == b; }
#else
/// The identity of a thread, to be compared with `sameThread`. It identifies the thread only while that exists.
using ThreadId = pthread_t;
/// Returns the identity of the calling thread.
ThreadId currentThread() { return pthread_self(); }
/// Returns whether `a` and `b` identify the same thread.
bool sameThread(ThreadId a, ThreadId b) { return pthread_equal(a, b) != 0; }
#endif

/// What the fake hooks observed, for the checks after a run. A hook that is not called leaves its members as they were.
struct Seen {
    int exitCodeBeforeMain = -1;    ///< The process's exit code as `beforeMain` found it.
    bool heapInMain = false;        ///< Whether the thread that ran `callMain` had a heap.
    ThreadId mainThread{};          ///< The thread `callMain` ran on.
    uint64_t majorsAfterMain = 0;   ///< The count of major collections as `afterMain` read it.
};
/// The observations of the latest run. No case clears it between runs.
Seen g_seen;

/// What the fake hooks of a run do and return. By default they all succeed and the program does nothing.
struct Behaviour {
    bool stackMapOk = true;
    bool beforeMainOk = true;
    bool mainOk = true;
    int exitCode = 0;        ///< What `callMain` records with `eco_set_exit_code`; 0 records nothing.
    int64_t mainValue = 0;   ///< What `callMain` stores as the main value.
    void (*mainBody)() = nullptr;   ///< Called by `callMain` before it records the exit code; null for nothing.
};

/// Records "roots", as `registerKernelGcRoots`.
void fakeRoots() { g_record.push_back("roots"); }
/// Records "globals", as `initGlobals`.
void fakeGlobals() { g_record.push_back("globals"); }
/// Records "effects", as `registerEffectManagers`.
void fakeEffects() { g_record.push_back("effects"); }

/// Records "stackmap", as `installStackMap`. Returns `stackMapOk` of the `Behaviour` that `c` points to.
bool fakeStackMap(void *c) {
    g_record.push_back("stackmap");
    return static_cast<Behaviour *>(c)->stackMapOk;
}

/// Records "before", as `beforeMain`, and notes the exit code in `g_seen`. Returns `beforeMainOk` of the `Behaviour`
/// that `c` points to.
bool fakeBeforeMain(void *c) {
    g_record.push_back("before");
    g_seen.exitCodeBeforeMain = eco_get_exit_code();
    return static_cast<Behaviour *>(c)->beforeMainOk;
}

/// Records "main", as `callMain`, and acts out the `Behaviour` that `c` points to: calls its `mainBody`, records its
/// exit code, stores its main value in `*v` and returns `mainOk`. Notes the thread, and whether it has a heap, in
/// `g_seen`.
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

/// Records "after", as `afterMain`, and notes the number of major collections so far in `g_seen`.
void fakeAfterMain(void *) {
    g_record.push_back("after");
    g_seen.majorsAfterMain = Elm::Allocator::instance().getCombinedStats().major_gc_count;
}

/// Returns hooks that are all fakes acting as `b` says, for a run on the calling thread that ignores
/// `ECO_GC_EXIT_MAJOR`. They keep a pointer to `b`, which must last until the run returns.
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

/// Returns whether the calling thread has an Elm heap.
bool hasThreadHeap() { return Elm::Allocator::instance().getCurrentThreadHeap() != nullptr; }

/// Discards every heap and gives the allocator the environment's configuration, as `EcoRunner::reset` does.
void resetHeap() {
    uint32_t jitter = 0;
    const Elm::HeapConfig cfg = Elm::Allocator::environmentConfig(Elm::HeapConfig(), jitter);
    Elm::AllocatorTestAccess::reset(Elm::Allocator::instance(), &cfg);
}

/// Returns the elements of `v` joined by commas.
std::string joined(const std::vector<std::string> &v) {
    std::string s;
    for (const auto &x : v) s += (s.empty() ? "" : ",") + x;
    return s;
}

/// PS-1: checks a run on the calling thread. Every hook is called once, in order. `beforeMain` finds the exit code 0
/// although 7 was recorded before the run. `callMain` runs on this thread with a heap, which is gone after the run.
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

/// PS-2: checks that the result has the exit code that `main` recorded and the main value that `callMain` stored.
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

/// Recurses `n` deep, with a frame of a little over 4 KiB at each level, and returns `n`.
///
/// The buffer is volatile, written at both ends and read after the recursive call, so that the compiler keeps the
/// frames and does not turn the recursion into a loop. Writing both ends also touches the stack all the way down.
__attribute__((noinline)) int64_t deepFrames(int64_t n) {
    volatile char buf[4096];
    buf[0] = static_cast<char>(n);
    buf[sizeof(buf) - 1] = static_cast<char>(n >> 8);
    if (n == 0) return 0;
    const int64_t r = deepFrames(n - 1);
    return r + 1 + (buf[0] - static_cast<char>(n)) + (buf[sizeof(buf) - 1] - static_cast<char>(n >> 8));
}

/// The depth that `deepMainBody` reached.
int64_t g_depthReached = 0;
/// The stack size, in bytes, of the thread `deepMainBody` ran on; 0 where it is not known.
size_t g_mainStackSize = 0;

/// Recurses 10,000 deep through about 40 MiB of stack, and records the depth reached and, on Linux and macOS, the size
/// of the thread's stack.
///
/// That is more than the usual 8 MiB of a main thread and the 128 KiB musl gives other threads by default, and less
/// than `eco::kProgramStackSize`.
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

/// PS-3: checks that with `newThread` `main` runs on another thread and completes a recursion of about 40 MiB. On Linux
/// and macOS it also checks that the thread's stack has at least `eco::kProgramStackSize` bytes.
///
/// A stack too small for the recursion ends the process instead of failing an assertion.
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

/// PS-4: checks that a failing `installStackMap` ends the run with `StackMapFailed`. No later hook is called, so
/// neither `initGlobals` nor `callMain`, the hooks meant to run compiled code, and the thread has no heap afterwards.
void testStackMapFailure() {
    g_record.clear();
    Behaviour b;
    b.stackMapOk = false;
    const eco::ProgramResult r = eco::runProgram(fakeHooks(b));
    TEST_ASSERT(r.status == eco::ProgramStatus::StackMapFailed);
    if (joined(g_record) != "roots,stackmap") TEST_FAIL("record was " + joined(g_record));
    TEST_ASSERT(!hasThreadHeap());
}

/// PS-5: checks that a failing `beforeMain` ends the run with `BeforeMainFailed`. Neither `callMain` nor `afterMain` is
/// called, and the thread has no heap afterwards.
void testBeforeMainFailure() {
    g_record.clear();
    Behaviour b;
    b.beforeMainOk = false;
    const eco::ProgramResult r = eco::runProgram(fakeHooks(b));
    TEST_ASSERT(r.status == eco::ProgramStatus::BeforeMainFailed);
    if (joined(g_record) != "roots,stackmap,globals,effects,before") TEST_FAIL("record was " + joined(g_record));
    TEST_ASSERT(!hasThreadHeap());
}

/// PS-6: checks that after a failing `callMain` `afterMain` is still called, and that the result is `MainFailed` with
/// exit code 0, although 5 was recorded. The thread has no heap afterwards.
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

/// PS-7: checks that a run with any one of the four required hooks missing gives `BadHooks`, calls no hook and leaves
/// the thread without a heap.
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

/// PS-8: checks that runs with real registrars of kernel roots and effect managers succeed again after a heap reset.
///
/// With GC statistics compiled in, it also sets `ECO_GC_EXIT_MAJOR` and compares the number of major collections after
/// the run with the number `afterMain` saw: one more if the host honours the variable, the same if it does not. A host
/// that honours it while it is unset is not tried.
void testReuseAndExitMajor() {
    // Runs a program that does nothing, with the real registrars and `honour` as `honourExitMajorGc`.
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

/// The program of PS-9 and PS-10, as MLIR in which `%N%` stands for a depth.
///
/// Its `deep` recurses to that depth with a buffer of 4 KiB in each frame, volatile so that the frames are kept. `main`
/// prints the depth reached and returns 0.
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

/// Returns `kDeepModule` with `depth` filled in.
std::string deepModule(int depth) {
    std::string s = kDeepModule;
    const std::string key = "%N%";
    s.replace(s.find(key), key.size(), std::to_string(depth));
    return s;
}

/// PS-9: checks that with `programThread` `EcoRunner` completes a program that recurses through about 40 MiB of stack,
/// more than the usual 8 MiB of a main thread, and that the captured output has the depth.
void testRunnerProgramThreadDeepRecursion() {
    eco::EcoRunner::Options o;
    o.programThread = true;
    eco::EcoRunner runner(o);
    runner.reset();
    const eco::RunResult r = runner.run(deepModule(10000));
    if (!r.success) TEST_FAIL("run failed: " + r.errorMessage);
    if (r.output.find("10000") == std::string::npos) TEST_FAIL("output was: " + r.output);
}

/// PS-10: checks that with `programThread` and without capture the program prints to the calling thread's print
/// destination, and that the calling thread still has that destination afterwards.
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
/// PS-11: checks the action of SIGTERM, the one signal looked at. `initProgramProcess` leaves its handler and flags as
/// they were. `installExitStatistics` replaces the handler if GC statistics are compiled in, and otherwise leaves it.
///
/// The new action must have `SA_NODEFER` and neither `SA_SIGINFO` nor `SA_ONSTACK`, as `eco::installExitStatistics`
/// promises to a host that chains to it. Other flags and the signal mask are not checked.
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

/// What `stormedMainBody` found.
struct StormSeen {
    bool pipeOk = false;         ///< Whether the data came through the pipe whole and unchanged.
    uint64_t handledInMain = 0;  ///< `eco::testSignalStormHandled()` at the end of the body.
};
/// The findings of the latest stormed run. PS-12 clears it before each.
StormSeen g_storm;

/// Returns the lines of the file at `path`, or none if it cannot be read.
std::vector<std::string> linesOf(const std::string &path) {
    std::vector<std::string> out;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) out.push_back(line);
    return out;
}

/// Returns the number after `key`, such as "sent=", in the report line `line`, or -1 if no space followed by `key` is
/// in it.
long long reportField(const std::string &line, const std::string &key) {
    const auto at = line.find(" " + key);
    if (at == std::string::npos) return -1;
    return std::atoll(line.c_str() + at + 1 + key.size());
}

/// Acts as the `main` of a stormed run. Waits until 200 signals have been handled, sleeps once more, writes 64 KiB to a
/// pipe that a second thread drains, and puts what it found in `g_storm`.
///
/// The wait has no limit of its own, so that a slow sender does not fail an assertion. In a process that has had no
/// storm it never ends. If the pipe cannot be made, `g_storm` is left as it was.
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

/// Returns the current action of the storm's signal, `kSampleSignal`.
struct sigaction sampleSignalAction() {
    struct sigaction sa {};
    ::sigaction(eco::platform::kSampleSignal, nullptr, &sa);
    return sa;
}

/// PS-12: checks three stormed runs in one process, as a host that runs many programs makes them, and then a run that
/// finds another handler on the signal.
///
/// In each stormed run the hooks run in order, the main value arrives, and the data written to a pipe during the storm
/// arrives whole. The run adds one line to the report, which starts with this process's id, has equal counts of at
/// least 200 signals sent and handled, and contains ` argv=` and `--isolated-child`, one of this process's arguments.
/// Afterwards the signal is reserved and its action has the flags of `kSampleSignalFlags`. Signals can also interrupt
/// the sleeps of the body, whose length is not checked.
///
/// The run that finds the other handler succeeds, reports that it was skipped, and leaves that handler in place.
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
        h.newThread = run != 1;   // A new thread, the calling thread, and a new thread again.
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

/// PS-13: checks that a run is not stormed if `ECO_TEST_SIGNAL_STORM_HZ` is unset, or has one of six values that are
/// not a rate from 1 to 100000. The signal then keeps its default action and is not reserved, no signal is handled, and
/// no report is written.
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
