// Speculative lowering (plans/eco-run-jit-06-speculative-lowering.md, steps 2, 4 and 6):
// JitSpec/*. Each case that loads a program runs it in a forked child (ForkedChild.hpp): one
// engine per process. Most cases use test/jit/many_units_2000.mlir (gen_many_units.py): 2,000
// one-function units reached through a table, of which main calls 50 and returns 1667225.
// See JitTests.hpp.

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

constexpr int64_t kManyUnitsResult = 1667225;

std::string readFile(const std::string &path) {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

const std::string &manyUnits() {
    static const std::string text = readFile(std::string(REPO_ROOT) + "/test/jit/many_units_2000.mlir");
    return text;
}

// main reads @flag (0) with a volatile load and calls @bad, whose inline assembly is not an
// instruction, only if it is not zero: @bad is kept by reachability, speculated, and never run.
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

// main calls @g (another unit, not certain to run) and returns g(5) = 47.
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

// One function of more than 2,000 dependent multiplications: a unit large enough that its
// lowering at -O2 takes a while (CancelStopsLowering).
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

eco::jit::LinkedProgram load(const std::string &mlir, eco::jit::LoadOptions o) {
    o.fatalPrefix = "JitSpec: ";
    auto linked = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(mlir, "jit-spec"), o);
    if (!linked) TEST_FAIL("loadProgram: " + llvm::toString(linked.takeError()));
    return std::move(*linked);
}

// Runs `scenario` in a forked child and fails with its stderr when it does not exit 0. Returns
// the child's stderr.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
std::string inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild([&] {
        alarm(120);   // a hang fails the case instead of the suite
        return scenario();
    });
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
    return r.stderrText;
}
#endif

#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

// Waits up to `limit` for `cond`.
bool waitFor(const std::function<bool()> &cond, std::chrono::milliseconds limit) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!cond()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

// Reads the CSV `path` after its `#` first line, as rows of fields (header first).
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

std::string scratch(const std::string &name) {
    std::string d = std::filesystem::temp_directory_path().string() + "/eco-jit-spec-" +
                    std::to_string(::getpid());
    std::filesystem::create_directories(d);
    return d + "/" + name;
}

// The events.csv rows of a unit log (header dropped).
std::vector<std::vector<std::string>> events(const std::string &prefix) {
    auto rows = readCsv(prefix + ".events.csv");
    if (!rows.empty()) rows.erase(rows.begin());
    return rows;
}

int currentNice() {
#if defined(__linux__)
    errno = 0;
    return getpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid));
#else
    return 0;
#endif
}

// ---------------------------------------------------------------------------------------------

// CancelStopsLowering: a set flag makes lowerUnitModule return LoweringCancelled; a flag set
// from another thread while it runs gives LoweringCancelled or an object byte-identical to an
// uncancelled lowering, never a partly optimised one.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
        CHILD_CHECK(stopped >= 1);   // at least the 0 ms case stops
        return 0;
    });
}
#endif

// HeldHit: with policy plan and one speculative thread, every unit not published is lowered
// ahead; the run then only links, and every call row says `held`.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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

std::atomic<bool> gJoinBegun{false}, gJoinRelease{false};
std::atomic<int> gJoinSpecBegins{0};
void joinedHook(const char *root) {
    if (std::string(root) == "f0" && eco::jit::currentLoweringReason() == LowerReason::Speculative) {
        ++gJoinSpecBegins;
        gJoinBegun = true;
        while (!gJoinRelease) std::this_thread::sleep_for(1ms);   // until the first call joined
    }
}

// Joined: a first call of a unit whose speculative job runs waits for it; the unit is lowered
// once (one spec row `held`, no demand lowering) and its call row says `joined`.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
        CHILD_CHECK(p.entry() == kManyUnitsResult);   // calls f0 first, which joins the job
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

// Budget: with a held budget of one byte and one speculative thread, at most one unit is held at
// a time: the peak is one HeldUnit's bytes.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
        CHILD_CHECK(p.lazyTotals().specLowered == 1);   // nothing more while one is held
        CHILD_CHECK(p.entry() == kManyUnitsResult);
        p.finishForExit();
        uint64_t largest = 0;
        for (auto &row : events(prefix))
            if (row.size() == 12 && row[1] == "spec" && row[11] == "held")
                largest = std::max<uint64_t>(largest, std::stoull(row[9]));
        const auto t = p.lazyTotals();
        CHILD_CHECK(t.heldPeakBytes > 0);
        // A HeldUnit is its object plus a few names.
        CHILD_CHECK(t.heldPeakBytes <= largest + 1024);
        return 0;
    });
}
#endif

std::atomic<int> gSpecNice{-100}, gOtherNice{-100};
void priorityHook(const char *) {
    if (eco::jit::currentLoweringReason() == LowerReason::Speculative)
        gSpecNice = currentNice();
    else
        gOtherNice = currentNice();
}

// Priority: a speculative job runs kSpeculativeNice below the process's priority (nice
// min(19, nice + kSpeculativeNice)); start-up and demand work at the process's priority. Once at
// the inherited nice, once from nice 12, where 12 + 10 is capped at 19 (06 review S5).
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
        CHILD_CHECK(gOtherNice == processNice);   // start-up units
        p.engine->markMainStarted();
        CHILD_CHECK(waitFor([] { return gSpecNice != -100; }, 30000ms));
        CHILD_CHECK(gSpecNice == std::min(19, processNice + eco::jit::kSpeculativeNice));
        CHILD_CHECK(p.entry() == kManyUnitsResult);
        CHILD_CHECK(gOtherNice == processNice);   // publications on thread 0
        return 0;
    });
}

void testPriority() {
    priorityLeg(-1);   // the inherited nice
    priorityLeg(12);
}
#endif

// Off: --speculate=off, one compile thread and --eager each leave speculation off: no
// speculative thread and no spec row.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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

std::atomic<int> gExitSpecBegins{0}, gExitThreadEnding{0};
std::atomic<bool> gExitHolding{false}, gExitHoldTaken{false}, gExitRelease{false};
void exitBegins(const char *) {
    if (eco::jit::currentLoweringReason() != LowerReason::Speculative) return;
    ++gExitSpecBegins;
    // The first speculative job after the test arms the hold waits here, so that a job is
    // running when finishForExit starts; it then stops at its first cancellation point.
    bool expected = false;
    if (gExitHolding && gExitHoldTaken.compare_exchange_strong(expected, true))
        while (!gExitRelease) std::this_thread::sleep_for(1ms);
}
void exitThreadEnding() { ++gExitThreadEnding; }

// ExitCancels: finishForExit while eight threads speculate: every speculative job is accounted
// for (lowered, failed or cancelled), the exit row says it waited, the compile threads are still
// alive, and nothing changes afterwards.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
        // The external-name check job (tiering 12, B4) registered and ended before main; the
        // compile threads must not end below.
        const int endedBeforeMain = gExitThreadEnding.load();
        CHILD_CHECK(endedBeforeMain == 1);
        p.engine->markMainStarted();
        CHILD_CHECK(waitFor([&] { return p.lazyTotals().specLowered >= 10; }, 30000ms));
        gExitHolding = true;
        CHILD_CHECK(waitFor([] { return gExitHoldTaken.load(); }, 30000ms));
        std::thread exiter([&] { p.finishForExit(); });
        std::this_thread::sleep_for(100ms);   // finishForExit has set the held job's flag
        gExitRelease = true;
        exiter.join();
        const auto t = p.lazyTotals();
        CHILD_CHECK(t.specCancelled >= 1);   // the held job, at least, was cancelled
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

// SameBytes: produceHeld (with a clear cancellation flag) and the demand stages give
// byte-identical objects for every unit, at -O0 and -O2.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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

// FailureUncalled: a unit whose speculative lowering fails, and which the run never calls,
// changes nothing: the result is the `off` result and nothing is printed.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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

// @g uses an AVX-512 intrinsic the pinned x86-64-v3 target cannot select: at -O0 instruction
// selection reports an LLVM fatal error ("Do not know how to split the result of this
// operator!") inside the backend. main calls @g only when @flag is not zero (`%FLAG%`).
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

std::string backendFatal(bool called) {
    std::string m = kBackendFatal;
    m.replace(m.find("%FLAG%"), 6, called ? "1" : "0");
    return m;
}

// FatalParks: an LLVM fatal error raised by the backend in a speculative job is absorbed: the
// thread parks, specFatal is 1, and the run gives the exact result. Nothing of the host's is
// printed (an assertion-enabled LLVM prints its own debug line before the fatal error).
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
        std::_Exit(0);   // the parked thread stays
    });
    if (err.find("JitSpec:") != std::string::npos || err.find("LLVM ERROR") != std::string::npos)
        TEST_FAIL("an absorbed fatal error printed: " + err);
}
#endif

// The same fatal error after a first call joined or demanded the unit ends the run by the 125
// path with one line naming the function (S1: lowered again on demand, where it is reported).
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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

std::atomic<int> gFatalHookCalls{0};
void fatalHook(const char *root) {
    if (std::string(root) == "g" && eco::jit::currentLoweringReason() == LowerReason::Speculative) {
        ++gFatalHookCalls;
        llvm::report_fatal_error("JitSpec test: a fatal error in a speculative job");
    }
}

// A fatal error in a speculative job outside the backend (here before the unit is cloned out of
// the shared MLIR context) is not absorbed: shared state could be left locked, so the run ends
// by the 125 path with one line, even though the unit is never called (06 review S1).
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
        waitFor([] { return false; }, 10000ms);   // the fatal error ends the process first
        return 0;
    });
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 125)
        TEST_FAIL("a fatal error before the backend did not end with 125: " + std::to_string(r.status));
    if (r.stderrText.find("JitSpec: cannot lower or link g: LLVM error: JitSpec test: a fatal error in a "
                          "speculative job") == std::string::npos)
        TEST_FAIL("wrong fatal line: " + r.stderrText);
}
#endif

// CgroupMemory: the memory headroom follows the process's own cgroup v2 path from
// /proc/self/cgroup and takes the smallest memory.max - memory.current up to the root
// (06 review S7).
void testCgroupMemory() {
    namespace fs = std::filesystem;
    const fs::path root = scratch("cgroup-root");
    fs::remove_all(root);
    auto write = [](const fs::path &p, const std::string &text) {
        fs::create_directories(p.parent_path());
        std::ofstream(p) << text;
    };
    write(root / "memory.current", "100\n");            // the root has no memory.max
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
    write(root / "user.slice/app.scope/memory.max", "500\n");   // over its limit: no headroom
    TEST_ASSERT(eco::jit::cgroupMemoryHeadroom(root.string(), "0::/user.slice/app.scope\n") == 0);
    fs::remove_all(root);
}

// A fatal error on a demand job still ends the run by the 125 path, with one line (3.1.7).
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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

// Seeds: seeded units are speculated first, in the order given.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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

// main reaches @g only through the descriptor global @desc (an eval-descriptor shape): a
// call through a pointer loaded from a global, not a direct call.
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

// RefsGraph: buildUnitRefs follows a global's initialiser: main's unit refers to @g's unit
// (through @desc), and not to @h's (named only by @hdesc, which main does not reference) when
// @h survives reachability.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
        // @h is named only by @hdesc, which nothing references: closed-world reachability may
        // drop both; if @h survives, main's unit does not refer to it.
        if (plan->index.byName.count("h")) {
            const uint32_t h = unitOf("h");
            CHILD_CHECK(std::find(r.begin(), r.end(), h) == r.end());
        }
        CHILD_CHECK(std::is_sorted(r.begin(), r.end()));
        return 0;
    });
}
#endif

// RefsRun: policy refs lowers what the called units refer to (here every table function, through
// main's @table), holds it, and the run's result and first calls are as without speculation.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
        CHILD_CHECK(lowered == 0);   // no unit lowered twice
        return 0;
    });
}
#endif

// main makes a closure of @Target (eco.papCreate, one Int captured) and applies it only if @flag
// (0) is not zero. The lowering gives @Target's closure wrapper and its saturated-call entry
// (`__closure_wrapper_typed_Target_ri`, `__closure_sat_Target_n1_ri`), named by the evaluator
// descriptor main refers to. "Target" sorts before both, so the plan places it first and each
// wrapper is a unit of its own: main reaches @Target only through wrapper-only units.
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

// RefsWrappersGraph: in buildSpeculationRefs no unit refers to a wrapper-only unit, and main's
// unit refers to @Target's instead; buildUnitRefs (the unit log's refs) still names the wrappers.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
        CHILD_CHECK(has(spec[w], t) && has(spec[s], t));   // a called wrapper offers its target
        return 0;
    });
}
#endif

std::mutex gSpecRootsMutex;
std::vector<std::string> gSpecRoots;   // roots of the units lowered speculatively, in order
void specRootsHook(const char *root) {
    if (eco::jit::currentLoweringReason() == LowerReason::Speculative) {
        std::lock_guard<std::mutex> lock(gSpecRootsMutex);
        gSpecRoots.emplace_back(root);
    }
}

// RefsWrappersRun: under policy refs a wrapper-only unit is never lowered speculatively, and the
// target behind it is (main reaches @Target only through its wrappers). Without the rule the
// wrappers are offered first and @Target only once a wrapper is held.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
        p.finishForExit();   // main is not run: speculation needs only main's start
        std::lock_guard<std::mutex> lock(gSpecRootsMutex);
        for (const std::string &root : gSpecRoots)
            CHILD_CHECK(root.rfind("__closure_", 0) != 0);
        return 0;
    });
}
#endif

// main makes a closure of @Target and, only when @flag (0) is not zero, calls @Called and
// applies the closure; @Called makes a closure of @DeepTarget and, only when @flag is not zero,
// calls @Deeper. No call is certain, so each function is a unit of its own, and each closure's
// wrappers (named after their targets, which sort first) are units of their own.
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

// RefsDeepGraph: the graph over every edge kind (the policy's first step) and the one over
// kSpeculationDeepEdgeKinds (later steps), both with wrapper-only units transparent. main's
// first-step list holds @Called (a call) and @Target (a closure creation, through its wrappers);
// its deep list only @Called. @Called's first-step list holds @Deeper and @DeepTarget, its deep
// list only @Deeper. A wrapper of @DeepTarget, published by a call, calls its target, so its deep
// list holds @DeepTarget. No list of either graph names a wrapper-only unit.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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

// main reaches @called by a direct call, @mismatched by an indirect call through its address
// whose function type differs from @mismatched's (the shape of a known closure's fast call),
// @taken only by storing its address, and @viaGlobal only through the global @desc's initialiser.
// The calls are in a branch taken only when @flag is not zero, so none is certain.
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

// RefsDeepEdgeKinds: the deep graph follows direct calls, matched or not, and nothing else: main's
// deep list is exactly @called's and @mismatched's units, not @taken's (address only) or
// @viaGlobal's (a global's initialiser); its first-step list and buildUnitRefs name all four.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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

// RefsDeepRun: under policy refs (reach 3), main's references are followed whatever their kind
// (@Called, a call; @Target, a closure creation), and the references of held @Called only where
// they are calls: @Deeper is lowered speculatively, @DeepTarget, which @Called only makes a
// closure of, and every wrapper never are. With every kind followed at every step @DeepTarget is
// offered at depth 2 with @Deeper.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
        // main is not run, so no first call arms the quiet stop: anything else offered would be
        // lowered within milliseconds of @Deeper.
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
