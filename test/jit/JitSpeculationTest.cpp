// The lazy JIT lowers part of a program ahead of its first call, on other threads. This is speculation, and it must
// never show in what the program does. A mistake in it could give a wrong result, lower a unit twice, hang the exit, or
// end a run because of code that the run never needed. These tests look for such mistakes.
//
// The JIT works on units, normally of one or more functions. The first of them is the unit's head. Lowering a unit
// makes its object, and publishing it links the object. A unit lowered ahead is held, unlinked, until its first call.
// A first call that finds the unit still being lowered joins that job, which means that it waits for it. The policy
// `Plan` lowers units ahead in the order of the unit plan, and `Refs` lowers what other units refer to.
// `EcoSpeculation.h` and `EcoUnitScheduler.h` have the full rules.
//
// The fixtures are MLIR programs. Nine tests use `many_units_2000.mlir`: 2,000 functions, each a unit of its own, which
// `main` reaches through a table. `main` calls 50 of them and returns 1667225. The other programs are defined below.
// Every test but `CgroupMemory` runs in a forked child. Those that load a program need one, because a process can have
// only one started engine, and some tests end the process. Several tests read the unit log, CSV files in which the
// engine records what it did.
//
// What the tests check:
//
// - `CancelStopsLowering`: a cancelled lowering gives `LoweringCancelled`, and one that ends all the same gives the
//   object of an undisturbed lowering.
// - `HeldHit`, `Joined`: first calls use held units, and join a running job.
// - `Budget`, `Priority`, `Off`: the limit on held bytes, the nice value of the threads, and the settings that turn
//   speculation off.
// - `ExitCancels`: `finishForExit` accounts for every speculative job that began.
// - `SameBytes`: `produceHeld` gives the same objects as lowering a unit without a cancel flag.
// - `FailureUncalled`, `FatalParks`: a failed job, and an LLVM fatal error inside the backend, for a unit that is never
//   called, leave the program's result as it should be.
// - `FatalOnDemandEnds125`, `FatalBackendOnDemandEnds125`, `FatalBeforeBackendEnds125`: the fatal errors that do end
//   the run, with status 125 and a message.
// - `CgroupMemory`: `cgroupMemoryHeadroom` on a made-up tree of files.
// - `Seeds`: units given to `seedSpeculation` get the first speculative jobs, in order.
// - `RefsGraph`, `RefsWrappersGraph`, `RefsDeepGraph`, `RefsDeepEdgeKinds`: the lists of references between units.
// - `RefsRun`: the result of a run under `Refs`, its count of first calls, and that no unit is lowered twice.
// - `RefsWrappersRun`, `RefsDeepRun`: some units that a run under `Refs` must, or must not, begin to lower ahead.
//
// The tests that wait for speculation do not skip themselves where there is none. They fail on a machine with one CPU,
// where the JIT is not lazy (`lazyUnsupportedReason`), and where too little memory is free for a speculative job to
// start. On Windows only `CgroupMemory` is registered, and on macOS the test program leaves the suite out.
//
// Among what is not tested: the reach and the quiet window as limits, the limit on free memory, a first call that joins
// a job which then fails without a fatal error, and speculation together with tiering or with a cache.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/codegen/EcoPipeline.h"
#include "../../runtime/src/codegen/EcoSplit.h"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/codegen/EcoUnitPlan.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/jit/EcoSpeculation.h"

#include "mlir/IR/MLIRContext.h"
#include "mlir/Parser/Parser.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/TargetSelect.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;
using eco::jit::LowerReason;
using eco::jit::SpeculatePolicy;

/// The value that `main` of `many_units_2000.mlir` returns.
constexpr int64_t kManyUnitsResult = 1667225;

/// Returns the contents of the file `path`, or an empty string if it cannot be opened.
std::string readFile(const std::string &path) {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/// Returns the text of `many_units_2000.mlir`, read once. The reference is valid until the process exits.
const std::string &manyUnits() {
    static const std::string text = readFile(std::string(REPO_ROOT) + "/test/jit/many_units_2000.mlir");
    return text;
}

/// A program with a function, `@bad`, that cannot be lowered, because its inline assembly is not an instruction.
///
/// `main` calls `@bad` only if `@flag` is not zero, and `@flag` is 0, so it returns 11 without the call. The load of
/// `@flag` is volatile, so the compiler cannot drop the call.
const char *kFailureUncalled = R"mlir(
module {
  llvm.mlir.global internal @flag(0 : i64) : i64
  llvm.func @bad() -> i64 {
    llvm.inline_asm has_side_effects "eco_not_an_instruction", "" : () -> ()
    %r = llvm.mlir.constant(7 : i64) : i64
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %p = llvm.mlir.addressof @flag : !llvm.ptr
    %f = llvm.load volatile %p : !llvm.ptr -> i64
    %zero = llvm.mlir.constant(0 : i64) : i64
    %on = llvm.icmp "ne" %f, %zero : i64
    llvm.cond_br %on, ^call, ^skip
  ^call:
    %r = llvm.call @bad() : () -> i64
    llvm.return %r : i64
  ^skip:
    %k = llvm.mlir.constant(11 : i64) : i64
    llvm.return %k : i64
  }
}
)mlir";

/// A program whose `main` returns `@g(5)`, which is 47.
///
/// The call depends on a volatile load of `@flag`, which is 1. That makes it uncertain to the unit plan, so `@g` is not
/// put in the unit of `main` and gets one of its own.
const char *kCallsG = R"mlir(
module {
  llvm.mlir.global internal @flag(1 : i64) : i64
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
    llvm.return %zero : i64
  }
}
)mlir";

/// Returns a program with a function, `@big`, of an addition and then 2,499 multiplications, each of the result of the
/// operation before.
///
/// The size is meant to make lowering `@big` at -O2 last long enough to be cancelled part of the way through.
std::string bigUnitModule() {
    std::string m = "module {\n  llvm.func @big(%x: i64) -> i64 {\n";
    m += "    %v0 = llvm.add %x, %x : i64\n";
    for (int i = 1; i < 2500; ++i) {
        m += "    %c" + std::to_string(i) + " = llvm.mlir.constant(" + std::to_string(i * 7 + 3) +
             " : i64) : i64\n";
        m += "    %v" + std::to_string(i) + " = llvm.mul %v" + std::to_string(i - 1) + ", %c" +
             std::to_string(i) + " : i64\n";
    }
    m += "    llvm.return %v2499 : i64\n  }\n";
    m += "  llvm.func @main() -> i64 {\n    %a = llvm.mlir.constant(1 : i64) : i64\n"
         "    %r = llvm.call @big(%a) : (i64) -> i64\n    llvm.return %r : i64\n  }\n}\n";
    return m;
}

/// Loads the program `mlir`, whose text is copied, with the settings `o`, and returns it with its engine started.
///
/// The messages of the engine start with "JitSpec: ", whatever `o` says. Throws `std::runtime_error` if the load fails.
eco::jit::LinkedProgram load(const std::string &mlir, eco::jit::LoadOptions o) {
    o.fatalPrefix = "JitSpec: ";
    auto linked = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(mlir, "jit-spec"), o);
    if (!linked) TEST_FAIL("loadProgram: " + llvm::toString(linked.takeError()));
    return std::move(*linked);
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Runs `scenario` in a forked child and returns what the child wrote to stderr.
///
/// Throws `std::runtime_error`, with that text, if the child does not exit with status 0. An alarm kills a child that
/// is still running after 120 seconds, which counts as such a failure.
std::string inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild([&] {
        alarm(120);
        return scenario();
    });
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
    return r.stderrText;
}
#endif

/// Checks `cond` in a scenario that runs in a child. If it is false, prints it with its line to stderr and returns 1
/// from the enclosing function or lambda, which must return `int`. A failure therefore becomes the child's exit status.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

/// Waits until `cond` returns true, and returns whether it did so within about `limit`. It is called at once and then
/// every 2 ms or so, on the calling thread.
bool waitFor(const std::function<bool()> &cond, std::chrono::milliseconds limit) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!cond()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

/// Returns the rows of the CSV file `path`, the header first, each as its fields. Lines that start with `#` are left
/// out.
///
/// Fields are split at every comma, because quoting is not supported. A file that cannot be opened gives no rows.
std::vector<std::vector<std::string>> readCsv(const std::string &path) {
    std::ifstream in(path);
    std::vector<std::vector<std::string>> rows;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line[0] == '#') continue;
        std::vector<std::string> fields;
        std::stringstream ss(line);
        std::string f;
        while (std::getline(ss, f, ',')) fields.push_back(f);
        if (!line.empty() && line.back() == ',') fields.push_back("");
        rows.push_back(fields);
    }
    return rows;
}

/// Returns the path of `name` in a scratch directory for this process, which it creates.
///
/// Nothing removes the directory. The path has the process id in it, so a child is given the path that its parent got.
std::string scratch(const std::string &name) {
    std::string d = std::filesystem::temp_directory_path().string() + "/eco-jit-spec-" +
                    std::to_string(::getpid());
    std::filesystem::create_directories(d);
    return d + "/" + name;
}

/// Returns the rows of `<prefix>.events.csv`, the timeline of a unit log, without the header. The result is empty if
/// there is no such file.
///
/// A row normally has 12 fields. The tests use these:
///
/// - 0: in a `spec` or `call:` row, the number of the unit.
/// - 1: what the row is about. `spec` is a speculative job, and `exit` is the first `finishForExit`. A row
///   `call:<function>` is a unit published for a first call of that function, given by its index.
/// - 8: in the `exit` row, the pieces of work in flight when the exit began.
/// - 9: in a `spec` row that says `held`, and in a `call:` row, the size of the unit's object, in bytes.
/// - 11: in a `spec` row, how the job ended, such as `held`. In a `call:` row, what speculation did for the unit:
///   `held`, `joined`, `failed` or `none`.
std::vector<std::vector<std::string>> events(const std::string &prefix) {
    auto rows = readCsv(prefix + ".events.csv");
    if (!rows.empty()) rows.erase(rows.begin());
    return rows;
}

/// Returns the nice value of the calling thread on Linux, and 0 elsewhere.
int currentNice() {
#if defined(__linux__)
    errno = 0;
    return getpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid));
#else
    return 0;
#endif
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks what `lowerUnitModule` returns for the unit of `@big` at -O2 when its cancel flag is set.
///
/// With the flag set before the call, it is `LoweringCancelled`. Then another thread sets the flag 0, 1, 5 and 20 ms
/// after it starts, once each. Each time the result must be `LoweringCancelled` or an object with the bytes of an
/// undisturbed lowering, and at least one of the four must be cancelled. Building the unit's module comes first and is
/// not cancelled, so the flag can be set before the lowering has begun. Nothing checks that one was stopped midway.
void testCancelStopsLowering() {
    inChild([] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        llvm::InitializeNativeTargetAsmParser();
        mlir::DialectRegistry registry;
        eco::registerRequiredDialects(registry);
        mlir::MLIRContext ctx(registry);
        eco::loadRequiredDialects(ctx);
        auto module = mlir::parseSourceString<mlir::ModuleOp>(bigUnitModule(), &ctx);
        CHILD_CHECK(module);
        CHILD_CHECK(mlir::succeeded(
            eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(), nullptr)));
        eco::prepareSplitSource(*module);
        auto plan = eco::buildUnitPlan(*module, 0);
        CHILD_CHECK(plan);
        auto facts = eco::buildSplitFacts(*module, true, 64, 0);
        CHILD_CHECK(facts);
        const uint32_t big = plan->index.functions[plan->index.byName.lookup("big")].unit;
        eco::ObjectLoweringOptions lo;
        lo.optLevel = 2;
        const eco::UnitRequest req = eco::unitRequestFor(*plan, big, lo);
        auto lowerWith = [&](const std::atomic<bool> *cancel) {
            auto m = eco::buildUnitModuleFor(*module, **facts, *plan, big);
            if (!m) {
                llvm::consumeError(m.takeError());
                std::fprintf(stderr, "cannot build the unit module\n");
                std::exit(1);
            }
            auto r = eco::lowerUnitModule(**m, req, nullptr, cancel);
            m->release()->erase();
            return r;
        };
        auto reference = lowerWith(nullptr);
        CHILD_CHECK(reference);
        const std::string refBytes = reference->object->getBuffer().str();
        std::atomic<bool> set{true};
        auto cancelled = lowerWith(&set);
        CHILD_CHECK(!cancelled);
        llvm::Error err = cancelled.takeError();
        CHILD_CHECK(err.isA<eco::LoweringCancelled>());
        llvm::consumeError(std::move(err));
        int stopped = 0;
        for (int delayMs : {0, 1, 5, 20}) {
            std::atomic<bool> flag{false};
            std::thread setter([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
                flag = true;
            });
            auto r = lowerWith(&flag);
            setter.join();
            if (r) {
                CHILD_CHECK(r->object->getBuffer().str() == refBytes);
            } else {
                llvm::Error e = r.takeError();
                CHILD_CHECK(e.isA<eco::LoweringCancelled>());
                llvm::consumeError(std::move(e));
                ++stopped;
            }
        }
        CHILD_CHECK(stopped >= 1);
        return 0;
    });
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that first calls use the units that were lowered ahead.
///
/// Under `Plan`, with one speculative thread, the test waits until every unit not yet published is held, and only then
/// runs `main`. The result must be right, with 50 first calls that use 50 held units. The unit log must have 50 `call:`
/// rows, all of them `held`.
void testHeldHit() {
    const std::string prefix = scratch("held");
    inChild([&] {
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = SpeculatePolicy::Plan;
        auto p = load(manyUnits(), o);
        CHILD_CHECK(p.speculate == SpeculatePolicy::Plan && p.speculativeThreads == 1);
        p.engine->markMainStarted();
        const auto before = p.lazyTotals();
        const uint64_t unpublished = before.units - before.unitsLowered;
        CHILD_CHECK(waitFor([&] { return p.lazyTotals().specLowered == unpublished; }, 30000ms));
        CHILD_CHECK(p.entry() == kManyUnitsResult);
        const auto t = p.lazyTotals();
        CHILD_CHECK(t.pauses == 50);
        CHILD_CHECK(t.specUsed == 50);
        p.finishForExit();
        int calls = 0;
        for (auto &row : events(prefix))
            if (row.size() == 12 && row[1].rfind("call:", 0) == 0) {
                ++calls;
                CHILD_CHECK(row[11] == "held");
            }
        CHILD_CHECK(calls == 50);
        return 0;
    });
}
#endif

/// The state shared by `joinedHook` and `testJoined`: whether the speculative job of `f0` has begun, and whether it may
/// go on.
std::atomic<bool> gJoinBegun{false}, gJoinRelease{false};
/// The number of speculative jobs of `f0` that have begun.
std::atomic<int> gJoinSpecBegins{0};
/// Holds a speculative job of `f0` at its start until `gJoinRelease` is set. It is a `CompileThreadHooks::unitBegins`,
/// and it blocks on purpose, although such a hook must not.
void joinedHook(const char *root) {
    if (std::string(root) == "f0" && eco::jit::currentLoweringReason() == LowerReason::Speculative) {
        ++gJoinSpecBegins;
        gJoinBegun = true;
        while (!gJoinRelease) std::this_thread::sleep_for(1ms);
    }
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that a first call joins the speculative job that is lowering its unit.
///
/// The job of `f0` is held at its start while `main` runs, whose first call is of `f0`. A helper thread lets the job go
/// on when the engine notes that a call has joined it, or after 30 seconds. The result must be right, and `f0` must be
/// lowered only once: one speculative job began, and the log has one `spec` row that says `held` and one `call:` row
/// that says `joined`, with none that says `none`.
void testJoined() {
    const std::string prefix = scratch("joined");
    inChild([&] {
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = SpeculatePolicy::Plan;
        o.compileThreadHooks.unitBegins = &joinedHook;
        auto p = load(manyUnits(), o);
        const auto &plan = p.engine->plan();
        const uint32_t f0 = plan.index.functions[plan.index.byName.lookup("f0")].unit;
        p.engine->markMainStarted();
        CHILD_CHECK(waitFor([] { return gJoinBegun.load(); }, 30000ms));
        std::thread releaser([&] {
            waitFor([&] { return p.engine->speculationNote(f0) == eco::jit::SpeculationNote::Joined; },
                    30000ms);
            gJoinRelease = true;
        });
        CHILD_CHECK(p.entry() == kManyUnitsResult);
        releaser.join();
        p.finishForExit();
        int specHeld = 0, joined = 0, demandLowered = 0;
        for (auto &row : events(prefix)) {
            if (row.size() != 12 || row[0] != std::to_string(f0)) continue;
            if (row[1] == "spec" && row[11] == "held") ++specHeld;
            if (row[1].rfind("call:", 0) == 0 && row[11] == "joined") ++joined;
            if (row[1].rfind("call:", 0) == 0 && row[11] == "none") ++demandLowered;
        }
        CHILD_CHECK(specHeld == 1 && joined == 1 && demandLowered == 0);
        CHILD_CHECK(gJoinSpecBegins == 1);
        return 0;
    });
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks the limit on the bytes of held units, with a limit of one byte and one speculative thread.
///
/// Any held unit reaches the limit, so no job may start while one is held. The test sees one unit lowered ahead, and
/// after 150 ms still only one. It then runs `main`, whose result must be right. The largest size of the held units at
/// any time must be above 0, and at most 1,024 bytes more than the largest object lowered ahead.
void testBudget() {
    const std::string prefix = scratch("budget");
    inChild([&] {
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = SpeculatePolicy::Plan;
        o.speculationHeldBytes = 1;
        auto p = load(manyUnits(), o);
        p.engine->markMainStarted();
        CHILD_CHECK(waitFor([&] { return p.lazyTotals().specLowered >= 1; }, 30000ms));
        std::this_thread::sleep_for(150ms);
        CHILD_CHECK(p.lazyTotals().specLowered == 1);
        CHILD_CHECK(p.entry() == kManyUnitsResult);
        p.finishForExit();
        uint64_t largest = 0;
        for (auto &row : events(prefix))
            if (row.size() == 12 && row[1] == "spec" && row[11] == "held")
                largest = std::max<uint64_t>(largest, std::stoull(row[9]));
        const auto t = p.lazyTotals();
        CHILD_CHECK(t.heldPeakBytes > 0);
        // The size of a held unit counts some names besides its object.
        CHILD_CHECK(t.heldPeakBytes <= largest + 1024);
        return 0;
    });
}
#endif

/// The nice values that `priorityHook` saw last: in a speculative job, and in any other work on a unit. -100 means none
/// yet.
std::atomic<int> gSpecNice{-100}, gOtherNice{-100};
/// Records the nice value of the calling compile thread. It is a `CompileThreadHooks::unitBegins`.
void priorityHook(const char *) {
    if (eco::jit::currentLoweringReason() == LowerReason::Speculative)
        gSpecNice = currentNice();
    else
        gOtherNice = currentNice();
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks the nice values of the compile threads in a child whose main thread has the nice value `startNice`.
///
/// The child keeps the value it inherits if that is higher, or if `startNice` is negative. The compile threads start
/// with the value of the main thread. A speculative job must run at that value plus `kSpeculativeNice`, but at most 19.
/// Other work must run at the unchanged value, which is checked for the latest piece of it when the load has ended and
/// when `main` has returned.
///
/// The expected values are those for Linux. Where the JIT is not lazy, which includes every other system, no
/// speculative job begins, and the test fails before it compares the nice value of one.
void priorityLeg(int startNice) {
    gSpecNice = -100;
    gOtherNice = -100;
    inChild([startNice] {
#if defined(__linux__)
        if (startNice >= 0 && startNice > currentNice())
            CHILD_CHECK(setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), startNice) == 0);
#endif
        const int processNice = currentNice();
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 3;
        o.speculate = SpeculatePolicy::Plan;
        o.compileThreadHooks.unitBegins = &priorityHook;
        auto p = load(manyUnits(), o);
        CHILD_CHECK(gOtherNice == processNice);
        p.engine->markMainStarted();
        CHILD_CHECK(waitFor([] { return gSpecNice != -100; }, 30000ms));
        CHILD_CHECK(gSpecNice == std::min(19, processNice + eco::jit::kSpeculativeNice));
        CHILD_CHECK(p.entry() == kManyUnitsResult);
        CHILD_CHECK(gOtherNice == processNice);
        return 0;
    });
}

/// Runs `priorityLeg` at the inherited nice value, and at 12, from which the full step would pass the highest value,
/// 19.
void testPriority() {
    priorityLeg(-1);
    priorityLeg(12);
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that the policy `Off`, a single compile thread and eager mode each leave a run without speculation.
///
/// In each case the loaded program must report the policy `Off` and no speculative thread, `main` must return the right
/// result, and the totals must show nothing lowered ahead. The unit log must have no `spec` and no `exit` row, but the
/// test does not check that the log was written.
void testOff() {
    struct Leg {
        const char *name;
        SpeculatePolicy speculate;
        unsigned threads;
        bool eager;
    };
    for (Leg leg : {Leg{"off", SpeculatePolicy::Off, 4, false}, Leg{"t1", SpeculatePolicy::Plan, 1, false},
                    Leg{"eager", SpeculatePolicy::Plan, 4, true}}) {
        const std::string prefix = scratch(std::string("off-") + leg.name);
        inChild([&] {
            setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
            eco::jit::LoadOptions o;
            o.optLevel = 0;
            o.jitThreads = leg.threads;
            o.speculate = leg.speculate;
            o.eager = leg.eager;
            auto p = load(manyUnits(), o);
            CHILD_CHECK(p.speculate == SpeculatePolicy::Off && p.speculativeThreads == 0);
            p.engine->markMainStarted();
            CHILD_CHECK(p.entry() == kManyUnitsResult);
            p.finishForExit();
            const auto t = p.lazyTotals();
            CHILD_CHECK(t.policy == 0 && t.specThreads == 0 && t.specLowered == 0);
            for (auto &row : events(prefix))
                CHILD_CHECK(row.size() < 2 || (row[1] != "spec" && row[1] != "exit"));
            return 0;
        });
    }
}
#endif

/// The number of speculative jobs that have begun, and the number of threads that have called the hook for their end.
std::atomic<int> gExitSpecBegins{0}, gExitThreadEnding{0};
/// The hold on one speculative job in `testExitCancels`: whether `exitBegins` should hold the next one, whether it has
/// one, and whether that may go on.
std::atomic<bool> gExitHolding{false}, gExitHoldTaken{false}, gExitRelease{false};
/// Counts the speculative jobs, and holds the first that begins after `gExitHolding` is set until `gExitRelease` is.
///
/// It is a `CompileThreadHooks::unitBegins`, and it blocks on purpose, although such a hook must not. It is there so
/// that a job is running when `finishForExit` starts, which holds if that is before the release.
void exitBegins(const char *) {
    if (eco::jit::currentLoweringReason() != LowerReason::Speculative) return;
    ++gExitSpecBegins;
    bool expected = false;
    if (gExitHolding && gExitHoldTaken.compare_exchange_strong(expected, true))
        while (!gExitRelease) std::this_thread::sleep_for(1ms);
}
/// Counts a thread that has done its work. It is a `CompileThreadHooks::threadEnding`.
void exitThreadEnding() { ++gExitThreadEnding; }

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks `finishForExit` while units are being lowered ahead at -O2.
///
/// Of the eight compile threads up to three speculate, fewer on a machine with few CPUs. Once 10 units are lowered
/// ahead, the next job to begin is held, and let go 100 ms after another thread was started to call `finishForExit`.
/// `main` never runs.
///
/// After that call at least one job must be cancelled, and the jobs that were lowered, cancelled or failed must add up
/// to those that began. The unit log must have an `exit` row. No compile thread may have ended, and 50 ms later that
/// and the counts of units lowered and jobs cancelled must be unchanged.
void testExitCancels() {
    const std::string prefix = scratch("exit");
    inChild([&] {
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        eco::jit::LoadOptions o;
        o.optLevel = 2;
        o.jitThreads = 8;
        o.speculate = SpeculatePolicy::Plan;
        o.compileThreadHooks.unitBegins = &exitBegins;
        o.compileThreadHooks.threadEnding = &exitThreadEnding;
        auto p = load(manyUnits(), o);
        // The load checks the program's external names on a thread of its own, which has ended by now.
        const int endedBeforeMain = gExitThreadEnding.load();
        CHILD_CHECK(endedBeforeMain == 1);
        p.engine->markMainStarted();
        CHILD_CHECK(waitFor([&] { return p.lazyTotals().specLowered >= 10; }, 30000ms));
        gExitHolding = true;
        CHILD_CHECK(waitFor([] { return gExitHoldTaken.load(); }, 30000ms));
        std::thread exiter([&] { p.finishForExit(); });
        std::this_thread::sleep_for(100ms);   // time for finishForExit to set the held job's flag
        gExitRelease = true;
        exiter.join();
        const auto t = p.lazyTotals();
        CHILD_CHECK(t.specCancelled >= 1);
        CHILD_CHECK(t.specCancelled + t.specLowered + t.specFailed == (uint32_t)gExitSpecBegins.load());
        bool sawExit = false;
        for (auto &row : events(prefix))
            if (row.size() == 12 && row[1] == "exit") {
                sawExit = true;
                CHILD_CHECK(std::stoul(row[8]) >= 1 || t.specCancelled > 0);
            }
        CHILD_CHECK(sawExit);
        CHILD_CHECK(gExitThreadEnding == endedBeforeMain);
        std::this_thread::sleep_for(50ms);
        const auto t2 = p.lazyTotals();
        CHILD_CHECK(t2.specLowered == t.specLowered && t2.specCancelled == t.specCancelled &&
                    t2.unitsLowered == t.unitsLowered);
        CHILD_CHECK(gExitThreadEnding == endedBeforeMain);
        return 0;
    });
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks, at -O0 and at -O2, that a unit's object does not depend on whether it could have been cancelled.
///
/// For each code unit of the program, the object from `produceHeld` with a cancel flag that is never set must have the
/// same bytes as the one from `buildUnitModule` and `lowerUnitModule` without a flag. The data unit is not compared.
void testSameBytes() {
    for (unsigned level : {0u, 2u}) {
        inChild([&] {
            eco::jit::LoadOptions o;
            o.optLevel = level;
            o.speculate = SpeculatePolicy::Off;
            auto p = load(manyUnits(), o);
            eco::jit::LazyEngine &e = *p.engine;
            std::atomic<bool> flag{false};
            for (uint32_t u = 0; u < e.plan().units.size(); ++u) {
                auto held = e.produceHeld(u, &flag);
                CHILD_CHECK(held);
                auto m = e.buildUnitModule(u);
                CHILD_CHECK(m);
                auto lowered = eco::lowerUnitModule(**m, e.request(u));
                m->release()->erase();
                CHILD_CHECK(lowered);
                CHILD_CHECK(held->lowered.object->getBuffer() == lowered->object->getBuffer());
            }
            return 0;
        });
    }
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that a speculative job that fails neither changes the result nor prints anything to stderr if the run never
/// calls its unit.
///
/// Once the job of `@bad` has failed, `main` must return 11, and the child must have written nothing to stderr.
void testFailureUncalled() {
    const std::string err = inChild([] {
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = SpeculatePolicy::Plan;
        auto p = load(kFailureUncalled, o);
        p.engine->markMainStarted();
        CHILD_CHECK(waitFor([&] { return p.lazyTotals().specFailed >= 1; }, 10000ms));
        CHILD_CHECK(p.entry() == 11);
        p.finishForExit();
        return 0;
    });
    if (!err.empty()) TEST_FAIL("a failed speculative unit printed: " + err);
}
#endif

/// A program with a function, `@g`, that makes LLVM report a fatal error in the backend at -O0.
///
/// `@g` uses an AVX-512 intrinsic, and the target CPU, `kEcoTargetCPU`, has no AVX-512 on x86-64. The error comes from
/// instruction selection. `main` calls `@g` only if `@flag` is not zero, and otherwise returns 11. `backendFatal` puts
/// the value of `@flag` in place of `%FLAG%`.
const char *kBackendFatal = R"mlir(
module {
  llvm.mlir.global internal @flag(%FLAG% : i64) : i64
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

/// Returns `kBackendFatal` with a `main` that calls `@g` if `called` is true, and does not otherwise.
std::string backendFatal(bool called) {
    std::string m = kBackendFatal;
    m.replace(m.find("%FLAG%"), 6, called ? "1" : "0");
    return m;
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that an LLVM fatal error in the backend, during a speculative job, does not end the run.
///
/// The engine absorbs it by parking the thread, which means stopping it for good. The test must see the count of such
/// errors at one, `main`, which does not call `@g`, must return 11, and `finishForExit` must return. A second error
/// counted later would not be noticed. On stderr there must be neither "JitSpec:" nor "LLVM ERROR". Other text is
/// allowed there, because LLVM may print lines of its own before the error.
void testFatalParks() {
    const std::string err = inChild([] {
        eco::jit::installDefaultFatalHandlers("JitSpec: ");
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = SpeculatePolicy::Plan;
        auto p = load(backendFatal(false), o);
        p.engine->markMainStarted();
        CHILD_CHECK(waitFor([&] { return p.lazyTotals().specFatal == 1; }, 10000ms));
        CHILD_CHECK(p.entry() == 11);
        p.finishForExit();
        std::_Exit(0);   // without destroying the engine, since a thread is still parked in it
    });
    if (err.find("JitSpec:") != std::string::npos || err.find("LLVM ERROR") != std::string::npos)
        TEST_FAIL("an absorbed fatal error printed: " + err);
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that the fatal error of `@g` ends the run if the program calls `@g`.
///
/// The speculative job of `@g` may have failed already when the call comes, may be running, or may not have begun. In
/// each case the unit is in the end lowered for the call, and an error there is not absorbed. The child must exit with
/// status 125, and its stderr must contain the message that names `g`.
void testFatalBackendOnDemandEnds125() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        alarm(60);
        eco::jit::installDefaultFatalHandlers("JitSpec: ");
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = SpeculatePolicy::Plan;
        auto p = load(backendFatal(true), o);
        p.engine->markMainStarted();
        (void)p.entry();
        return 0;
    });
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 125)
        TEST_FAIL("a backend fatal error on demand did not end with 125: " + std::to_string(r.status) +
                  ": " + r.stderrText);
    if (r.stderrText.find("JitSpec: cannot lower or link g: LLVM error: ") == std::string::npos)
        TEST_FAIL("wrong fatal line: " + r.stderrText);
}
#endif

/// The number of times `fatalHook` raised its error. Nothing reads it.
std::atomic<int> gFatalHookCalls{0};
/// Raises an LLVM fatal error at the start of a speculative job of `g`. It is a `CompileThreadHooks::unitBegins`.
void fatalHook(const char *root) {
    if (std::string(root) == "g" && eco::jit::currentLoweringReason() == LowerReason::Speculative) {
        ++gFatalHookCalls;
        llvm::report_fatal_error("JitSpec test: a fatal error in a speculative job");
    }
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that a fatal error in a speculative job ends the run if it comes before the backend has started.
///
/// There the thread may hold a lock of the MLIR context that all compile threads share. If it were parked with the
/// lock, other threads could wait for ever. The error is raised before the unit's module is built, and nothing calls
/// the unit, since `main` never runs. The child must exit with status 125, and its stderr must contain the message that
/// names `g`.
void testFatalBeforeBackendEnds125() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        alarm(60);
        eco::jit::installDefaultFatalHandlers("JitSpec: ");
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = SpeculatePolicy::Plan;
        o.compileThreadHooks.unitBegins = &fatalHook;
        auto p = load(backendFatal(false), o);
        p.engine->markMainStarted();
        waitFor([] { return false; }, 10000ms);   // the fatal error should end the process first
        return 0;
    });
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 125)
        TEST_FAIL("a fatal error before the backend did not end with 125: " + std::to_string(r.status));
    if (r.stderrText.find("JitSpec: cannot lower or link g: LLVM error: JitSpec test: a fatal error in a "
                          "speculative job") == std::string::npos)
        TEST_FAIL("wrong fatal line: " + r.stderrText);
}
#endif

/// Checks `cgroupMemoryHeadroom` on a made-up cgroup v2 tree of a root, `user.slice` and `user.slice/app.scope`.
///
/// Each expected value is for one path and one state of the files:
///
/// - `app.scope` has no limit, so the headroom of `user.slice` above it counts: 4000.
/// - The root has no `memory.max`, and a text without a line for cgroup v2 names no path: no limit, for both.
/// - `app.scope` has less headroom than `user.slice`, and the cgroup v2 line is not the first: 800.
/// - `app.scope` is over its limit: 0.
///
/// The test runs in the test process and removes its tree if all checks pass.
void testCgroupMemory() {
    namespace fs = std::filesystem;
    const fs::path root = scratch("cgroup-root");
    fs::remove_all(root);
    auto write = [](const fs::path &p, const std::string &text) {
        fs::create_directories(p.parent_path());
        std::ofstream(p) << text;
    };
    write(root / "memory.current", "100\n");
    write(root / "user.slice/memory.max", "5000\n");
    write(root / "user.slice/memory.current", "1000\n");
    write(root / "user.slice/app.scope/memory.max", "max\n");
    write(root / "user.slice/app.scope/memory.current", "700\n");
    TEST_ASSERT(eco::jit::cgroupMemoryHeadroom(root.string(), "0::/user.slice/app.scope\n") == 4000);
    TEST_ASSERT(eco::jit::cgroupMemoryHeadroom(root.string(), "0::/\n") == UINT64_MAX);
    TEST_ASSERT(eco::jit::cgroupMemoryHeadroom(root.string(), "12:memory:/x\n") == UINT64_MAX);
    write(root / "user.slice/app.scope/memory.max", "1500\n");
    TEST_ASSERT(eco::jit::cgroupMemoryHeadroom(root.string(), "1:name=systemd:/a\n0::/user.slice/app.scope\n") ==
                800);
    write(root / "user.slice/app.scope/memory.max", "500\n");
    TEST_ASSERT(eco::jit::cgroupMemoryHeadroom(root.string(), "0::/user.slice/app.scope\n") == 0);
    fs::remove_all(root);
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that a fatal error ends the run when it is raised as `@g` is lowered for a first call, without speculation.
///
/// A hook raises it before the unit's module is built. The child must exit with status 125, and its stderr must contain
/// the message that names `g`.
void testFatalOnDemandEnds125() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        alarm(60);
        eco::jit::installDefaultFatalHandlers("JitSpec: ");
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = SpeculatePolicy::Off;
        o.compileThreadHooks.unitBegins = [](const char *root) {
            if (std::string(root) == "g") llvm::report_fatal_error("JitSpec test: a demand fatal");
        };
        auto p = load(kCallsG, o);
        p.engine->markMainStarted();
        (void)p.entry();
        return 0;
    });
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 125)
        TEST_FAIL("a fatal error on demand did not end with 125: " + std::to_string(r.status));
    if (r.stderrText.find("JitSpec: cannot lower or link g: LLVM error: JitSpec test: a demand fatal") ==
        std::string::npos)
        TEST_FAIL("wrong fatal line: " + r.stderrText);
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that units given to `seedSpeculation` get speculative jobs before any others, and in the order given.
///
/// The seeds are the units of `f1777` and `f333`, in that order, given before `main` starts under `Plan` with one
/// speculative thread. Once three units are lowered ahead, the first two `spec` rows of the unit log must be the seeds.
/// The test does not read how their jobs ended.
void testSeeds() {
    const std::string prefix = scratch("seeds");
    inChild([&] {
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = SpeculatePolicy::Plan;
        auto p = load(manyUnits(), o);
        const auto &plan = p.engine->plan();
        const uint32_t u7 = plan.index.functions[plan.index.byName.lookup("f1777")].unit;
        const uint32_t u3 = plan.index.functions[plan.index.byName.lookup("f333")].unit;
        std::vector<uint32_t> seeds{u7, u3};
        p.engine->seedSpeculation(seeds);
        p.engine->markMainStarted();
        CHILD_CHECK(waitFor([&] { return p.lazyTotals().specLowered >= 3; }, 30000ms));
        p.finishForExit();
        std::vector<std::string> specUnits;
        for (auto &row : events(prefix))
            if (row.size() == 12 && row[1] == "spec") specUnits.push_back(row[0]);
        CHILD_CHECK(specUnits.size() >= 2);
        CHILD_CHECK(specUnits[0] == std::to_string(u7) && specUnits[1] == std::to_string(u3));
        return 0;
    });
}
#endif

/// A program whose `main` calls `@g` through a pointer that it loads from the global `@desc`, so not directly.
///
/// `@h` is named only by the global `@hdesc`, to which nothing refers.
const char *kClosureThroughGlobal = R"mlir(
module {
  llvm.func @g(%x: i64) -> i64 {
    %c = llvm.mlir.constant(1 : i64) : i64
    %r = llvm.add %x, %c : i64
    llvm.return %r : i64
  }
  llvm.func @h(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  llvm.mlir.global internal @desc() : !llvm.struct<(ptr, i64)> {
    %u = llvm.mlir.undef : !llvm.struct<(ptr, i64)>
    %f = llvm.mlir.addressof @g : !llvm.ptr
    %a = llvm.mlir.constant(1 : i64) : i64
    %s1 = llvm.insertvalue %f, %u[0] : !llvm.struct<(ptr, i64)>
    %s2 = llvm.insertvalue %a, %s1[1] : !llvm.struct<(ptr, i64)>
    llvm.return %s2 : !llvm.struct<(ptr, i64)>
  }
  llvm.mlir.global internal @hdesc() : !llvm.ptr {
    %f = llvm.mlir.addressof @h : !llvm.ptr
    llvm.return %f : !llvm.ptr
  }
  llvm.func @main() -> i64 {
    %d = llvm.mlir.addressof @desc : !llvm.ptr
    %fp = llvm.load %d : !llvm.ptr -> !llvm.ptr
    %x = llvm.mlir.constant(41 : i64) : i64
    %r = llvm.call %fp(%x) : !llvm.ptr, (i64) -> i64
    llvm.return %r : i64
  }
}
)mlir";

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that `buildUnitRefs` follows the initializer of a global.
///
/// There must be one list for each unit. The list of the unit of `main` must be sorted and hold the unit of `@g`, which
/// `main` reaches through `@desc`. It must not hold the unit of `@h`, if the pipeline has left `@h` in the module. The
/// pipeline normally erases it, because nothing reaches it, and that check is then skipped.
void testRefsGraph() {
    inChild([] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        mlir::DialectRegistry registry;
        eco::registerRequiredDialects(registry);
        mlir::MLIRContext ctx(registry);
        eco::loadRequiredDialects(ctx);
        auto module = mlir::parseSourceString<mlir::ModuleOp>(kClosureThroughGlobal, &ctx);
        CHILD_CHECK(module);
        CHILD_CHECK(mlir::succeeded(
            eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(), nullptr)));
        eco::prepareSplitSource(*module);
        auto plan = eco::buildUnitPlan(*module, 0);
        CHILD_CHECK(plan);
        auto facts = eco::buildSplitFacts(*module, false, 0, 0);
        CHILD_CHECK(facts);
        auto unitOf = [&](const char *n) {
            return plan->index.functions[plan->index.byName.lookup(n)].unit;
        };
        const uint32_t m = unitOf("eco_main"), g = unitOf("g");
        CHILD_CHECK(m != g);
        auto refs = eco::buildUnitRefs(**facts, *plan);
        CHILD_CHECK(refs.size() == plan->units.size());
        const auto &r = refs[m];
        CHILD_CHECK(std::find(r.begin(), r.end(), g) != r.end());
        if (plan->index.byName.count("h")) {
            const uint32_t h = unitOf("h");
            CHILD_CHECK(std::find(r.begin(), r.end(), h) == r.end());
        }
        CHILD_CHECK(std::is_sorted(r.begin(), r.end()));
        return 0;
    });
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks a whole run under `Refs`, in which the unit of `main` refers to all 2,000 functions through its table.
///
/// With one speculative thread, the test waits until 50 units are lowered ahead before it runs `main`. The result must
/// be right, with 50 first calls, and at least one unit lowered ahead must have been used. The unit log must show no
/// unit lowered twice, that is, both ahead and for a call, or more than once in either way.
void testRefsRun() {
    const std::string prefix = scratch("refs");
    inChild([&] {
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = SpeculatePolicy::Refs;
        auto p = load(manyUnits(), o);
        CHILD_CHECK(p.speculate == SpeculatePolicy::Refs && p.speculativeThreads == 1);
        p.engine->markMainStarted();
        CHILD_CHECK(waitFor([&] { return p.lazyTotals().specLowered >= 50; }, 30000ms));
        CHILD_CHECK(p.entry() == kManyUnitsResult);
        p.finishForExit();
        const auto t = p.lazyTotals();
        CHILD_CHECK(t.policy == 2 && t.pauses == 50 && t.specUsed >= 1);
        int lowered = 0;
        std::map<std::string, int> seen;
        for (auto &row : events(prefix))
            if (row.size() == 12 && ((row[1] == "spec" && row[11] == "held") ||
                                     (row[1].rfind("call:", 0) == 0 && row[11] == "none")))
                if (++seen[row[0]] > 1) ++lowered;
        CHILD_CHECK(lowered == 0);   // counts each such row of a unit after its first, whatever its name says
        return 0;
    });
}
#endif

/// A program whose `main` makes a closure of `@Target` that captures one Int, and would apply it if `@flag` were not 0.
///
/// The lowering makes two closure wrappers for `@Target`, functions that call it for a closure:
/// `__closure_wrapper_typed_Target_ri`, and `__closure_sat_Target_n1_ri` for a call that gives all the missing
/// arguments. Each is a unit of its own, and so is `@Target`. `main` refers to the wrappers and not to `@Target`.
const char *kClosureWrappers = R"mlir(
module {
  eco.global @keep
  llvm.mlir.global internal @flag(0 : i64) : i64
  func.func @Target(%a: i64, %b: i64) -> i64 {
    %s = arith.addi %a, %b : i64
    return %s : i64
  }
  func.func @main() -> i64 {
    %i5 = arith.constant 5 : i64
    %pap = "eco.papCreate"(%i5) {slot_kinds = array<i8: 1>, function = @Target,
      arity = 2 : i64, num_captured = 1 : i64, _result_kind = 1 : i8} : (i64) -> !eco.value
    eco.store_global %pap, @keep
    %p = llvm.mlir.addressof @flag : !llvm.ptr
    %f = llvm.load volatile %p : !llvm.ptr -> i64
    %z = arith.constant 0 : i64
    %on = arith.cmpi ne, %f, %z : i64
    %r = scf.if %on -> i64 {
      %k = eco.load_global @keep
      %v = "eco.papExtend"(%k, %i5) {slot_kinds = array<i8: 1>, remaining_arity = 1 : i64} : (!eco.value, i64) -> i64
      scf.yield %v : i64
    } else {
      scf.yield %z : i64
    }
    return %r : i64
  }
}
)mlir";

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that `buildSpeculationRefs` looks through units of closure wrappers alone, and that `buildUnitRefs` does not.
///
/// In the lists of `buildUnitRefs`, the unit of `main` must refer to both wrappers and not to `@Target`. In those of
/// `buildSpeculationRefs`, which must be sorted, no unit may refer to a wrapper, and `main` must refer to `@Target`. So
/// must each wrapper, so that a wrapper that is called leads to its target.
void testRefsWrappersGraph() {
    inChild([] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        mlir::DialectRegistry registry;
        eco::registerRequiredDialects(registry);
        mlir::MLIRContext ctx(registry);
        eco::loadRequiredDialects(ctx);
        auto module = mlir::parseSourceString<mlir::ModuleOp>(kClosureWrappers, &ctx);
        CHILD_CHECK(module);
        CHILD_CHECK(mlir::succeeded(
            eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(), nullptr)));
        eco::prepareSplitSource(*module);
        auto plan = eco::buildUnitPlan(*module, 0);
        CHILD_CHECK(plan);
        auto facts = eco::buildSplitFacts(*module, false, 0, 0);
        CHILD_CHECK(facts);
        for (const char *n : {"eco_main", "Target", "__closure_wrapper_typed_Target_ri",
                              "__closure_sat_Target_n1_ri"})
            CHILD_CHECK(plan->index.byName.count(n));
        auto unitOf = [&](const char *n) {
            return (int)plan->index.functions[plan->index.byName.lookup(n)].unit;
        };
        const int m = unitOf("eco_main"), t = unitOf("Target");
        const int w = unitOf("__closure_wrapper_typed_Target_ri"), s = unitOf("__closure_sat_Target_n1_ri");
        CHILD_CHECK(plan->units[w].members.size() == 1 && plan->units[s].members.size() == 1);
        CHILD_CHECK(t != m && t != w && t != s);
        auto has = [](const std::vector<uint32_t> &r, int u) {
            return std::find(r.begin(), r.end(), (uint32_t)u) != r.end();
        };
        const auto full = eco::buildUnitRefs(**facts, *plan);
        CHILD_CHECK(has(full[m], w) && has(full[m], s) && !has(full[m], t));
        const auto spec = eco::buildSpeculationRefs(**facts, *plan);
        CHILD_CHECK(spec.size() == plan->units.size());
        for (const auto &r : spec) {
            CHILD_CHECK(!has(r, w) && !has(r, s));
            CHILD_CHECK(std::is_sorted(r.begin(), r.end()));
        }
        CHILD_CHECK(has(spec[m], t));
        CHILD_CHECK(has(spec[w], t) && has(spec[s], t));
        return 0;
    });
}
#endif

/// Guards `gSpecRoots`, which the compile threads and the tests use at the same time.
std::mutex gSpecRootsMutex;
/// The heads of the units whose speculative jobs have begun, in the order in which `specRootsHook` recorded them.
std::vector<std::string> gSpecRoots;
/// Adds `root` to `gSpecRoots` if the calling thread begins a speculative job. It is a
/// `CompileThreadHooks::unitBegins`.
void specRootsHook(const char *root) {
    if (eco::jit::currentLoweringReason() == LowerReason::Speculative) {
        std::lock_guard<std::mutex> lock(gSpecRootsMutex);
        gSpecRoots.emplace_back(root);
    }
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that a run under `Refs` begins to lower `@Target` ahead without first beginning one of its wrappers.
///
/// If wrappers were not looked through, `@Target` would be offered only once a wrapper is held. So it is enough that no
/// wrapper has begun by the time `finishForExit` returns, which the test calls as soon as it sees the job of `@Target`.
/// It would not notice a wrapper that would have been offered later.
void testRefsWrappersRun() {
    inChild([&] {
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = SpeculatePolicy::Refs;
        o.compileThreadHooks.unitBegins = &specRootsHook;
        auto p = load(kClosureWrappers, o);
        CHILD_CHECK(p.speculate == SpeculatePolicy::Refs && p.speculativeThreads == 1);
        auto lowered = [](const std::string &n) {
            std::lock_guard<std::mutex> lock(gSpecRootsMutex);
            return std::find(gSpecRoots.begin(), gSpecRoots.end(), n) != gSpecRoots.end();
        };
        p.engine->markMainStarted();
        CHILD_CHECK(waitFor([&] { return lowered("Target"); }, 30000ms));
        p.finishForExit();   // `main` is never called: speculation needs only `markMainStarted`
        std::lock_guard<std::mutex> lock(gSpecRootsMutex);
        for (const std::string &root : gSpecRoots)
            CHILD_CHECK(root.rfind("__closure_", 0) != 0);
        return 0;
    });
}
#endif

/// A program with references of two kinds, calls and closures, at two steps from `main`.
///
/// `main` makes a closure of `@Target`, and calls `@Called` and applies the closure only if `@flag`, which is 0, is not
/// zero. In the same way `@Called` makes a closure of `@DeepTarget`, and calls `@Deeper` only if `@flag` is not zero.
/// The unit plan takes neither call as certain, so each of the five functions is a unit of its own, and so is each
/// closure wrapper.
const char *kDeepRefs = R"mlir(
module {
  eco.global @keep
  eco.global @keep2
  llvm.mlir.global internal @flag(0 : i64) : i64
  func.func @Target(%a: i64, %b: i64) -> i64 {
    %s = arith.addi %a, %b : i64
    return %s : i64
  }
  func.func @DeepTarget(%a: i64, %b: i64) -> i64 {
    %s = arith.subi %a, %b : i64
    return %s : i64
  }
  func.func @Deeper(%a: i64) -> i64 {
    %s = arith.muli %a, %a : i64
    return %s : i64
  }
  func.func @Called(%a: i64) -> i64 {
    %pap = "eco.papCreate"(%a) {slot_kinds = array<i8: 1>, function = @DeepTarget,
      arity = 2 : i64, num_captured = 1 : i64, _result_kind = 1 : i8} : (i64) -> !eco.value
    eco.store_global %pap, @keep2
    %p = llvm.mlir.addressof @flag : !llvm.ptr
    %f = llvm.load volatile %p : !llvm.ptr -> i64
    %z = arith.constant 0 : i64
    %on = arith.cmpi ne, %f, %z : i64
    %r = scf.if %on -> i64 {
      %d = func.call @Deeper(%a) : (i64) -> i64
      scf.yield %d : i64
    } else {
      scf.yield %a : i64
    }
    return %r : i64
  }
  func.func @main() -> i64 {
    %i5 = arith.constant 5 : i64
    %pap = "eco.papCreate"(%i5) {slot_kinds = array<i8: 1>, function = @Target,
      arity = 2 : i64, num_captured = 1 : i64, _result_kind = 1 : i8} : (i64) -> !eco.value
    eco.store_global %pap, @keep
    %p = llvm.mlir.addressof @flag : !llvm.ptr
    %f = llvm.load volatile %p : !llvm.ptr -> i64
    %z = arith.constant 0 : i64
    %on = arith.cmpi ne, %f, %z : i64
    %r = scf.if %on -> i64 {
      %c = func.call @Called(%f) : (i64) -> i64
      %k = eco.load_global @keep
      %v = "eco.papExtend"(%k, %c) {slot_kinds = array<i8: 1>, remaining_arity = 1 : i64} : (!eco.value, i64) -> i64
      scf.yield %v : i64
    } else {
      scf.yield %z : i64
    }
    return %r : i64
  }
}
)mlir";

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks the two graphs that `Refs` uses: one with every kind of reference, for the first step from a starting point,
/// and the deep graph, with the kinds of `kSpeculationDeepEdgeKinds`, for later steps.
///
/// - `main` must refer to `@Called` and `@Target` in the first graph, and in the deep one to `@Called` but not
///   `@Target`.
/// - `@Called` must refer to `@Deeper` and `@DeepTarget` in the first graph, and in the deep one to `@Deeper` alone.
/// - Both wrappers of `@DeepTarget` must refer to it in the deep graph, because they call it.
///
/// In both graphs the lists must be sorted, and none may hold a unit of closure wrappers.
void testRefsDeepGraph() {
    inChild([] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        mlir::DialectRegistry registry;
        eco::registerRequiredDialects(registry);
        mlir::MLIRContext ctx(registry);
        eco::loadRequiredDialects(ctx);
        auto module = mlir::parseSourceString<mlir::ModuleOp>(kDeepRefs, &ctx);
        CHILD_CHECK(module);
        CHILD_CHECK(mlir::succeeded(
            eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(), nullptr)));
        eco::prepareSplitSource(*module);
        auto plan = eco::buildUnitPlan(*module, 0);
        CHILD_CHECK(plan);
        auto facts = eco::buildSplitFacts(*module, false, 0, 0);
        CHILD_CHECK(facts);
        for (const char *n : {"eco_main", "Called", "Target", "DeepTarget", "Deeper",
                              "__closure_wrapper_typed_DeepTarget_ri", "__closure_sat_DeepTarget_n1_ri",
                              "__closure_wrapper_typed_Target_ri", "__closure_sat_Target_n1_ri"})
            CHILD_CHECK(plan->index.byName.count(n));
        auto unitOf = [&](const char *n) {
            return (int)plan->index.functions[plan->index.byName.lookup(n)].unit;
        };
        const int m = unitOf("eco_main"), c = unitOf("Called"), t = unitOf("Target"),
                  dt = unitOf("DeepTarget"), d = unitOf("Deeper");
        const int wrappers[] = {unitOf("__closure_wrapper_typed_DeepTarget_ri"),
                                unitOf("__closure_sat_DeepTarget_n1_ri"),
                                unitOf("__closure_wrapper_typed_Target_ri"),
                                unitOf("__closure_sat_Target_n1_ri")};
        for (int w : wrappers)
            CHILD_CHECK(plan->units[w].members.size() == 1);
        CHILD_CHECK(m != c && m != t && m != dt && m != d && c != dt && c != d && dt != d);
        auto has = [](const std::vector<uint32_t> &r, int u) {
            return std::find(r.begin(), r.end(), (uint32_t)u) != r.end();
        };
        const auto first = eco::buildSpeculationRefs(**facts, *plan);
        const auto deep = eco::buildSpeculationRefs(**facts, *plan, nullptr, eco::kSpeculationDeepEdgeKinds);
        CHILD_CHECK(first.size() == plan->units.size() && deep.size() == plan->units.size());
        for (const auto *graph : {&first, &deep})
            for (const auto &r : *graph) {
                for (int w : wrappers)
                    CHILD_CHECK(!has(r, w));
                CHILD_CHECK(std::is_sorted(r.begin(), r.end()));
            }
        CHILD_CHECK(has(first[m], c) && has(first[m], t));
        CHILD_CHECK(has(deep[m], c) && !has(deep[m], t));
        CHILD_CHECK(has(first[c], d) && has(first[c], dt));
        CHILD_CHECK((deep[c] == std::vector<uint32_t>{(uint32_t)d}));
        CHILD_CHECK(has(deep[wrappers[0]], dt) && has(deep[wrappers[1]], dt));
        return 0;
    });
}
#endif

/// A program whose `main` refers to four functions, each in another way.
///
/// It calls `@called` directly, and `@mismatched` through its address with another function type than its own. It
/// stores the address of `@taken`, and reaches `@viaGlobal` only through the initializer of the global `@desc`. The
/// calls are in a branch taken only if `@flag`, which is 0, is not zero, so none is certain to the unit plan.
const char *kEdgeKinds = R"mlir(
module {
  llvm.mlir.global internal @flag(0 : i64) : i64
  llvm.mlir.global internal @slot() : !llvm.ptr {
    %z = llvm.mlir.zero : !llvm.ptr
    llvm.return %z : !llvm.ptr
  }
  llvm.mlir.global internal @desc() : !llvm.ptr {
    %f = llvm.mlir.addressof @viaGlobal : !llvm.ptr
    llvm.return %f : !llvm.ptr
  }
  llvm.func @called(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  llvm.func @mismatched(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  llvm.func @taken(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  llvm.func @viaGlobal(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  llvm.func @main() -> i64 {
    %p = llvm.mlir.addressof @flag : !llvm.ptr
    %f = llvm.load volatile %p : !llvm.ptr -> i64
    %zero = llvm.mlir.constant(0 : i64) : i64
    %t = llvm.mlir.addressof @taken : !llvm.ptr
    %s = llvm.mlir.addressof @slot : !llvm.ptr
    llvm.store volatile %t, %s : !llvm.ptr, !llvm.ptr
    %on = llvm.icmp "ne" %f, %zero : i64
    llvm.cond_br %on, ^call, ^skip
  ^call:
    %a = llvm.call @called(%f) : (i64) -> i64
    %m = llvm.mlir.addressof @mismatched : !llvm.ptr
    %b = llvm.call %m(%f) : !llvm.ptr, (i64) -> i32
    %bx = llvm.zext %b : i32 to i64
    %d = llvm.mlir.addressof @desc : !llvm.ptr
    %fp = llvm.load %d : !llvm.ptr -> !llvm.ptr
    %c = llvm.call %fp(%f) : !llvm.ptr, (i64) -> i64
    %ab = llvm.add %a, %bx : i64
    %r = llvm.add %ab, %c : i64
    llvm.return %r : i64
  ^skip:
    llvm.return %zero : i64
  }
}
)mlir";

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks which kinds of reference the graphs follow, by the list of the unit of `main`.
///
/// With `kSpeculationDeepEdgeKinds` it must hold exactly the units of `@called` and `@mismatched`, the two functions
/// that `main` calls with the callee known at the call. With every kind it must hold exactly the units of all four
/// functions, both from `buildUnitRefs` and from `buildSpeculationRefs`.
void testRefsDeepEdgeKinds() {
    inChild([] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        mlir::DialectRegistry registry;
        eco::registerRequiredDialects(registry);
        mlir::MLIRContext ctx(registry);
        eco::loadRequiredDialects(ctx);
        auto module = mlir::parseSourceString<mlir::ModuleOp>(kEdgeKinds, &ctx);
        CHILD_CHECK(module);
        CHILD_CHECK(mlir::succeeded(
            eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(), nullptr)));
        eco::prepareSplitSource(*module);
        auto plan = eco::buildUnitPlan(*module, 0);
        CHILD_CHECK(plan);
        auto facts = eco::buildSplitFacts(*module, false, 0, 0);
        CHILD_CHECK(facts);
        for (const char *n : {"eco_main", "called", "mismatched", "taken", "viaGlobal"})
            CHILD_CHECK(plan->index.byName.count(n));
        auto unitOf = [&](const char *n) {
            return (uint32_t)plan->index.functions[plan->index.byName.lookup(n)].unit;
        };
        const uint32_t m = unitOf("eco_main");
        std::vector<uint32_t> all = {unitOf("called"), unitOf("mismatched"), unitOf("taken"),
                                     unitOf("viaGlobal")};
        std::vector<uint32_t> calls = {unitOf("called"), unitOf("mismatched")};
        std::sort(all.begin(), all.end());
        std::sort(calls.begin(), calls.end());
        CHILD_CHECK(eco::buildUnitRefs(**facts, *plan)[m] == all);
        CHILD_CHECK(eco::buildSpeculationRefs(**facts, *plan)[m] == all);
        CHILD_CHECK(eco::buildSpeculationRefs(**facts, *plan, nullptr, eco::kSpeculationDeepEdgeKinds)[m] ==
                    calls);
        return 0;
    });
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that a run under `Refs` follows a call and a closure from the unit of `main`, but only the call from the unit
/// of `@Called`.
///
/// The speculative jobs of `@Called` and `@Target`, one step from `main`, must begin, and so must that of `@Deeper`,
/// which `@Called` calls. That of `@DeepTarget`, of which `@Called` only makes a closure, must not, and neither may
/// that of any closure wrapper. The test watches for those for one more second, and once more after `finishForExit`. If
/// every step followed every kind, `@DeepTarget` would be offered two steps from `main`, as `@Deeper` is.
void testRefsDeepRun() {
    inChild([&] {
        {
            std::lock_guard<std::mutex> lock(gSpecRootsMutex);
            gSpecRoots.clear();
        }
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = SpeculatePolicy::Refs;
        o.compileThreadHooks.unitBegins = &specRootsHook;
        auto p = load(kDeepRefs, o);
        CHILD_CHECK(p.speculate == SpeculatePolicy::Refs && p.speculativeThreads == 1);
        auto lowered = [](const std::function<bool(const std::string &)> &match) {
            std::lock_guard<std::mutex> lock(gSpecRootsMutex);
            return std::any_of(gSpecRoots.begin(), gSpecRoots.end(), match);
        };
        auto named = [&](const char *n) {
            return lowered([n](const std::string &r) { return r == n; });
        };
        auto unwanted = [](const std::string &root) {
            return root == "DeepTarget" || root.rfind("__closure_", 0) == 0;
        };
        p.engine->markMainStarted();
        CHILD_CHECK(waitFor([&] { return named("Called") && named("Target") && named("Deeper"); },
                            30000ms));
        // `main` is never called, so there is no first call and the quiet window stops nothing. A unit that was
        // offered would therefore soon be lowered.
        CHILD_CHECK(!waitFor([&] { return lowered(unwanted); }, 1000ms));
        p.finishForExit();
        CHILD_CHECK(!lowered(unwanted));
        return 0;
    });
}
#endif

}  // namespace

void registerJitSpeculationTests(Testing::TestSuite& suite) {
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("JitSpec/CancelStopsLowering", testCancelStopsLowering));
    suite.add(Testing::TestCase("JitSpec/HeldHit", testHeldHit));
    suite.add(Testing::TestCase("JitSpec/Joined", testJoined));
    suite.add(Testing::TestCase("JitSpec/Budget", testBudget));
    suite.add(Testing::TestCase("JitSpec/Priority", testPriority));
    suite.add(Testing::TestCase("JitSpec/Off", testOff));
    suite.add(Testing::TestCase("JitSpec/ExitCancels", testExitCancels));
    suite.add(Testing::TestCase("JitSpec/SameBytes", testSameBytes));
    suite.add(Testing::TestCase("JitSpec/FailureUncalled", testFailureUncalled));
    suite.add(Testing::TestCase("JitSpec/FatalParks", testFatalParks));
    suite.add(Testing::TestCase("JitSpec/FatalOnDemandEnds125", testFatalOnDemandEnds125));
    suite.add(Testing::TestCase("JitSpec/FatalBackendOnDemandEnds125", testFatalBackendOnDemandEnds125));
    suite.add(Testing::TestCase("JitSpec/FatalBeforeBackendEnds125", testFatalBeforeBackendEnds125));
#endif
    suite.add(Testing::TestCase("JitSpec/CgroupMemory", testCgroupMemory));
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("JitSpec/Seeds", testSeeds));
    suite.add(Testing::TestCase("JitSpec/RefsGraph", testRefsGraph));
    suite.add(Testing::TestCase("JitSpec/RefsRun", testRefsRun));
    suite.add(Testing::TestCase("JitSpec/RefsWrappersGraph", testRefsWrappersGraph));
    suite.add(Testing::TestCase("JitSpec/RefsWrappersRun", testRefsWrappersRun));
    suite.add(Testing::TestCase("JitSpec/RefsDeepGraph", testRefsDeepGraph));
    suite.add(Testing::TestCase("JitSpec/RefsDeepEdgeKinds", testRefsDeepEdgeKinds));
    suite.add(Testing::TestCase("JitSpec/RefsDeepRun", testRefsDeepRun));
#endif
}
