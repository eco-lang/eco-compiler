// The lazy engine and the loader (plans/eco-run-jit-05-lazy-engine.md, steps 10 and 11): JitLazy/*.
// Each case that loads a program runs it in a forked child (ForkedChild.hpp): one engine per
// process, and late failures end the process. See JitTests.hpp.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/codegen/EcoPipeline.h"
#include "../../runtime/src/codegen/EcoSplit.h"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/codegen/EcoUnitPlan.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"

#include "mlir/IR/MLIRContext.h"
#include "mlir/Parser/Parser.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/TargetSelect.h"

#include <atomic>
#include <csignal>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;

// main calls @wide (8 i64 and 10 f64 arguments) from a block that is not certain to run (it
// depends on @flag), so @wide is in a unit of its own, lowered on that first call. Returns the
// exact sum 1+..+8 + (1.5+..+10.5) * 2 = 36 + 120 = 156.
const char *kBasic = R"mlir(
module {
  llvm.mlir.global internal @flag(1 : i64) : i64
  llvm.func @wide(%a1: i64, %a2: i64, %a3: i64, %a4: i64, %a5: i64, %a6: i64, %a7: i64, %a8: i64,
                  %d1: f64, %d2: f64, %d3: f64, %d4: f64, %d5: f64, %d6: f64, %d7: f64, %d8: f64,
                  %d9: f64, %d10: f64) -> i64 {
    %s1 = llvm.add %a1, %a2 : i64
    %s2 = llvm.add %s1, %a3 : i64
    %s3 = llvm.add %s2, %a4 : i64
    %s4 = llvm.add %s3, %a5 : i64
    %s5 = llvm.add %s4, %a6 : i64
    %s6 = llvm.add %s5, %a7 : i64
    %s7 = llvm.add %s6, %a8 : i64
    %t1 = llvm.fadd %d1, %d2 : f64
    %t2 = llvm.fadd %t1, %d3 : f64
    %t3 = llvm.fadd %t2, %d4 : f64
    %t4 = llvm.fadd %t3, %d5 : f64
    %t5 = llvm.fadd %t4, %d6 : f64
    %t6 = llvm.fadd %t5, %d7 : f64
    %t7 = llvm.fadd %t6, %d8 : f64
    %t8 = llvm.fadd %t7, %d9 : f64
    %t9 = llvm.fadd %t8, %d10 : f64
    %two = llvm.mlir.constant(2.0 : f64) : f64
    %t10 = llvm.fmul %t9, %two : f64
    %ti = llvm.fptosi %t10 : f64 to i64
    %r = llvm.add %s7, %ti : i64
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %p = llvm.mlir.addressof @flag : !llvm.ptr
    %f = llvm.load %p : !llvm.ptr -> i64
    %zero = llvm.mlir.constant(0 : i64) : i64
    %on = llvm.icmp "ne" %f, %zero : i64
    llvm.cond_br %on, ^call, ^skip
  ^call:
    %c1 = llvm.mlir.constant(1 : i64) : i64
    %c2 = llvm.mlir.constant(2 : i64) : i64
    %c3 = llvm.mlir.constant(3 : i64) : i64
    %c4 = llvm.mlir.constant(4 : i64) : i64
    %c5 = llvm.mlir.constant(5 : i64) : i64
    %c6 = llvm.mlir.constant(6 : i64) : i64
    %c7 = llvm.mlir.constant(7 : i64) : i64
    %c8 = llvm.mlir.constant(8 : i64) : i64
    %e1 = llvm.mlir.constant(1.5 : f64) : f64
    %e2 = llvm.mlir.constant(2.5 : f64) : f64
    %e3 = llvm.mlir.constant(3.5 : f64) : f64
    %e4 = llvm.mlir.constant(4.5 : f64) : f64
    %e5 = llvm.mlir.constant(5.5 : f64) : f64
    %e6 = llvm.mlir.constant(6.5 : f64) : f64
    %e7 = llvm.mlir.constant(7.5 : f64) : f64
    %e8 = llvm.mlir.constant(8.5 : f64) : f64
    %e9 = llvm.mlir.constant(9.5 : f64) : f64
    %e10 = llvm.mlir.constant(10.5 : f64) : f64
    %r = llvm.call @wide(%c1, %c2, %c3, %c4, %c5, %c6, %c7, %c8, %e1, %e2, %e3, %e4, %e5, %e6,
                         %e7, %e8, %e9, %e10)
        : (i64, i64, i64, i64, i64, i64, i64, i64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64) -> i64
    llvm.return %r : i64
  ^skip:
    llvm.return %zero : i64
  }
}
)mlir";

// A function with a vector parameter, which the resolver cannot serve: it is in a pinned unit,
// published before main, and runs in lazy mode.
const char *kPinned = R"mlir(
module {
  llvm.mlir.global internal @flag(1 : i64) : i64
  llvm.func @vsum(%v: vector<4xi32>) -> i32 {
    %z = llvm.mlir.constant(0 : i64) : i64
    %o = llvm.mlir.constant(1 : i64) : i64
    %a = llvm.extractelement %v[%z : i64] : vector<4xi32>
    %b = llvm.extractelement %v[%o : i64] : vector<4xi32>
    %r = llvm.add %a, %b : i32
    llvm.return %r : i32
  }
  llvm.func @main() -> i64 {
    %p = llvm.mlir.addressof @flag : !llvm.ptr
    %f = llvm.load %p : !llvm.ptr -> i64
    %zero = llvm.mlir.constant(0 : i64) : i64
    %on = llvm.icmp "ne" %f, %zero : i64
    llvm.cond_br %on, ^call, ^skip
  ^call:
    %v = llvm.mlir.constant(dense<[20, 22, 1, 1]> : vector<4xi32>) : vector<4xi32>
    %r = llvm.call @vsum(%v) : (vector<4xi32>) -> i32
    %r64 = llvm.sext %r : i32 to i64
    llvm.return %r64 : i64
  ^skip:
    llvm.return %zero : i64
  }
}
)mlir";

// A unit whose inline assembly is not a valid instruction (the late-failure shape).
const char *kBadAsm = R"mlir(
module {
  llvm.func @broken() -> i64 {
    llvm.inline_asm has_side_effects "eco_not_an_instruction", "" : () -> ()
    %r = llvm.mlir.constant(7 : i64) : i64
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %r = llvm.call @broken() : () -> i64
    llvm.return %r : i64
  }
}
)mlir";

// Loads `mlir` with `o` (fatal prefix for tests) or fails the child.
eco::jit::LinkedProgram load(const std::string &mlir, eco::jit::LoadOptions o) {
    o.fatalPrefix = "JitLazy: ";
    auto linked = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(mlir, "jit-lazy"), o);
    if (!linked) TEST_FAIL("loadProgram: " + llvm::toString(linked.takeError()));
    return std::move(*linked);
}

// Runs `scenario` in a forked child and fails with its stderr when it does not exit 0.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}
#endif

#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

// Basic: the 18-argument call reaches a unit lowered on that first call; eager gives the same
// result with the resolver never entered.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testBasic() {
    inChild([] {
        eco::jit::LoadOptions o;
        o.optLevel = 0;   // above -O0 @wide is a leaf import copy and inlined into main
        auto p = load(kBasic, o);
        CHILD_CHECK(p.lazy);
        CHILD_CHECK(p.stackMapsComplete());
        const auto before = p.lazyTotals();
        p.engine->markMainStarted();
        CHILD_CHECK(p.entry() == 156);
        const auto after = p.lazyTotals();
        CHILD_CHECK(after.unitsLowered == before.unitsLowered + 1);
        CHILD_CHECK(after.pauses == 1);
        CHILD_CHECK(p.entry() == 156);
        CHILD_CHECK(p.lazyTotals().pauses == 1);
        return 0;
    });
    inChild([] {
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.eager = true;
        auto p = load(kBasic, o);
        CHILD_CHECK(!p.lazy);
        CHILD_CHECK(p.stackMapsComplete());
        p.engine->markMainStarted();
        CHILD_CHECK(p.entry() == 156);
        auto t = p.lazyTotals();
        CHILD_CHECK(t.pauses == 0);
        CHILD_CHECK(t.unitsLowered == t.units);
        return 0;
    });
}
#endif

// Pinned: the vector-parameter function's unit is published before main and runs lazily.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testPinned() {
    inChild([] {
        auto p = load(kPinned, {});
        CHILD_CHECK(p.lazy);
        CHILD_CHECK(p.pinnedUnits == 1);
        const auto &plan = p.engine->plan();
        uint32_t vsum = plan.index.byName.lookup("vsum");
        CHILD_CHECK(!plan.index.functions[vsum].lazyCallable);
        CHILD_CHECK(p.engine->stubs()->slotValue(vsum) != p.engine->stubs()->lazyEntryAddress(vsum));
        p.engine->markMainStarted();
        CHILD_CHECK(p.entry() == 42);
        CHILD_CHECK(p.lazyTotals().pauses == 0);
        return 0;
    });
}
#endif

// Ledger: a gc-leaf declaration of a function some unit defines unstamped fails with CGEN_072's
// text, in either order; a stamped one passes.
void testLedger() {
    eco::GcLeafLedger ledger;
    eco::GcLeafPartitionReport owner, caller, stampedOwner;
    owner.allDefs = {"f"};
    caller.leafDecls = {"f", "eco_runtime_fn"};
    if (auto err = ledger.check(owner)) TEST_FAIL(llvm::toString(std::move(err)));
    ledger.commit(owner);
    llvm::Error err = ledger.check(caller);
    if (!err) TEST_FAIL("a leaf declaration of an unstamped definition passed");
    std::string text = llvm::toString(std::move(err));
    if (text.find("cross-partition gc-leaf declaration 'f' has an unstamped owner (CGEN_072 X)") ==
        std::string::npos)
        TEST_FAIL("wrong ledger text: " + text);
    eco::GcLeafLedger other;
    other.commit(caller);   // the declaration first
    llvm::Error err2 = other.check(owner);
    if (!err2) TEST_FAIL("an unstamped definition of a declared leaf passed");
    llvm::consumeError(std::move(err2));
    stampedOwner.allDefs = {"f"};
    stampedOwner.stampedDefs = {"f"};
    if (auto e = other.check(stampedOwner)) TEST_FAIL(llvm::toString(std::move(e)));
}

/**
 * Records, for each linked object, whether it had initialisers and whether the head of its
 * unit still pointed at its lazy entry when the listener ran (before the slot stores).
 */
struct InitListener : eco::jit::JitObjectListener {
    eco::jit::LazyEngine *engine = nullptr;
    int withInit = 0, slotsAlreadyChanged = 0;
    void objectLinked(const eco::jit::JitObject &o) override {
        if (o.initArray.second > o.initArray.first) ++withInit;
        if (!engine || !engine->stubs() || o.name.rfind("eco-unit-", 0) != 0) return;
        std::string head = o.name.substr(9);
        auto it = engine->plan().index.byName.find(head);
        if (it == engine->plan().index.byName.end()) return;
        if (engine->stubs()->slotValue(it->second) != engine->stubs()->lazyEntryAddress(it->second))
            ++slotsAlreadyChanged;
    }
};
InitListener *gInitListener = nullptr;
void initHook(const char *) {}

// Initialisers: with ECO_CALL_CENSUS=1 every unit with calls registers its census table once,
// from its initialiser, while its slots still point at their lazy entries.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testInitialisers() {
    inChild([] {
        setenv("ECO_CALL_CENSUS", "1", 1);
        static InitListener listener;
        gInitListener = &listener;
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.engine.objectListeners.push_back(&listener);
        o.compileThreadHooks.unitBegins = &initHook;
        auto p = load(kBasic, o);
        listener.engine = p.engine.get();
        p.engine->markMainStarted();
        CHILD_CHECK(p.entry() == 156);
        CHILD_CHECK(listener.withInit >= 1);
        CHILD_CHECK(listener.slotsAlreadyChanged == 0);
        return 0;
    });
}
#endif

// Diagnostics: lowering a unit with invalid inline assembly returns an error holding the
// assembler's message; LLVM does not abort.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testDiagnostics() {
    inChild([] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        llvm::InitializeNativeTargetAsmParser();
        mlir::DialectRegistry registry;
        eco::registerRequiredDialects(registry);
        mlir::MLIRContext ctx(registry);
        eco::loadRequiredDialects(ctx);
        auto module = mlir::parseSourceString<mlir::ModuleOp>(kBadAsm, &ctx);
        CHILD_CHECK(module);
        CHILD_CHECK(mlir::succeeded(
            eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(), nullptr)));
        eco::prepareSplitSource(*module);
        auto plan = eco::buildUnitPlan(*module, 0);
        CHILD_CHECK(plan);
        auto facts = eco::buildSplitFacts(*module, false, 0, 0);
        CHILD_CHECK(facts);
        uint32_t broken = plan->index.functions[plan->index.byName.lookup("broken")].unit;
        auto m = eco::buildUnitModuleFor(*module, **facts, *plan, broken);
        CHILD_CHECK(m);
        eco::ObjectLoweringOptions lo;
        lo.optLevel = 0;
        auto lowered = eco::lowerUnitModule(**m, eco::unitRequestFor(*plan, broken, lo));
        CHILD_CHECK(!lowered);
        std::string text = llvm::toString(lowered.takeError());
        if (text.find("eco_not_an_instruction") == std::string::npos) {
            std::fprintf(stderr, "the error does not quote the bad instruction: %s\n", text.c_str());
            return 1;
        }
        return 0;
    });
}
#endif

// Reads a CSV file (after its `#` first line, if any) as rows of fields, header included.
std::vector<std::vector<std::string>> readCsv(const std::string &path, std::string *first = nullptr) {
    std::ifstream in(path);
    std::vector<std::vector<std::string>> rows;
    std::string line;
    bool firstLine = true;
    while (std::getline(in, line)) {
        if (firstLine && !line.empty() && line[0] == '#') {
            if (first) *first = line;
            firstLine = false;
            continue;
        }
        firstLine = false;
        std::vector<std::string> fields;
        std::stringstream ss(line);
        std::string f;
        while (std::getline(ss, f, ',')) fields.push_back(f);
        if (!line.empty() && line.back() == ',') fields.push_back("");
        rows.push_back(fields);
    }
    return rows;
}

std::string planHashOf(const std::string &firstLine) {
    auto at = firstLine.find("plan_hash=");
    if (at == std::string::npos) return "";
    return firstLine.substr(at + 10, 16);
}

std::string scratchDir() {
    std::string d = std::filesystem::temp_directory_path().string() + "/eco-jit-lazy-" +
                    std::to_string(::getpid());
    std::filesystem::create_directories(d);
    return d;
}

// Totals and UnitLog: the five files parse; the totals match the events; plan_hash is the same
// at -O0, -O2, --eager and one compile thread; without ECO_RUN_UNIT_LOG no file is written.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testUnitLogAndTotals() {
    const std::string dir = scratchDir();
    struct Leg {
        std::string name;
        unsigned level;
        bool eager;
        unsigned threads;
    };
    std::vector<Leg> legs = {{"o0", 0, false, 0}, {"o2", 2, false, 0}, {"eager", 0, true, 0},
                             {"t1", 0, false, 1}};
    std::set<std::string> hashes;
    for (const Leg &leg : legs) {
        const std::string prefix = dir + "/" + leg.name;
        inChild([&] {
            setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
            eco::jit::LoadOptions o;
            o.optLevel = leg.level;
            o.eager = leg.eager;
            o.jitThreads = leg.threads;
            auto p = load(kBasic, o);
            p.engine->markMainStarted();
            CHILD_CHECK(p.entry() == 156);
            p.finishForExit();
            auto t = p.lazyTotals();
            std::string first;
            auto events = readCsv(prefix + ".events.csv", &first);
            CHILD_CHECK(!events.empty());
            CHILD_CHECK(events[0].size() == 12 && events[0][0] == "unit" && events[0][10] == "cache" &&
                        events[0][11] == "spec");
            uint64_t calls = 0, starts = 0, mains = 0, eagers = 0;
            for (size_t k = 1; k < events.size(); ++k) {
                const std::string &tr = events[k][1];
                if (tr.rfind("call:", 0) == 0) ++calls;
                else if (tr == "start") ++starts;
                else if (tr == "eager") ++eagers;
                else if (tr == "main") ++mains;
            }
            CHILD_CHECK(mains == 1);
            CHILD_CHECK(calls == t.pauses);
            CHILD_CHECK(starts + eagers == t.unitsLoweredBeforeMain);
            CHILD_CHECK(starts + eagers + calls == t.unitsLowered);
            auto functions = readCsv(prefix + ".functions.csv");
            CHILD_CHECK(functions.size() == t.functions + 1);
            CHILD_CHECK(functions[0].size() == 4 && functions[0][3] == "ops");
            std::string planFirst;
            auto plan = readCsv(prefix + ".plan.csv", &planFirst);
            CHILD_CHECK(plan.size() == t.units + 1);
            CHILD_CHECK(plan[0].size() == 4 && plan[0][3] == "refs");
            CHILD_CHECK(planHashOf(planFirst) == planHashOf(first));
            auto code = readCsv(prefix + ".code.csv");
            CHILD_CHECK(code.size() >= 2 && code[1][0] == "-2");
            CHILD_CHECK(code.size() == 2 + t.functionsLowered);
            auto objects = readCsv(prefix + ".objects.csv");
            CHILD_CHECK(objects.size() == 1 + 2 + t.unitsLowered);   // stub, data, units
            return 0;
        });
        std::string first;
        readCsv(prefix + ".events.csv", &first);
        hashes.insert(planHashOf(first));
    }
    if (hashes.size() != 1) TEST_FAIL("plan_hash differs across -O0, -O2, --eager, one thread");
    // Unset: no file.
    const std::string none = dir + "/none";
    inChild([&] {
        unsetenv("ECO_RUN_UNIT_LOG");
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        auto p = load(kBasic, o);
        p.engine->markMainStarted();
        CHILD_CHECK(p.entry() == 156);
        return 0;
    });
    for (auto &e : std::filesystem::directory_iterator(dir))
        if (e.path().string().rfind(none, 0) == 0) TEST_FAIL("a unit log was written without ECO_RUN_UNIT_LOG");
    std::filesystem::remove_all(dir);
}
#endif

std::atomic<bool> gWideBegun{false};
void wideBegins(const char *head) {
    if (std::string(head) == "wide") gWideBegun = true;
}

// Exit: finishForExit during a lowering returns after it, and afterwards nothing more is
// recorded.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testExit() {
    inChild([] {
        eco::jit::LoadOptions o;
        o.optLevel = 0;   // above -O0 @wide is inlined into main
        // The case is a first call in flight at exit; speculation would lower @wide ahead
        // (JitSpec/ExitCancels covers exit with speculative jobs).
        o.speculate = eco::jit::SpeculatePolicy::Off;
        o.compileThreadHooks.unitBegins = &wideBegins;
        auto p = load(kBasic, o);
        p.engine->markMainStarted();
        std::atomic<int64_t> result{0};
        std::thread mutator([&] { result = p.entry(); });
        while (!gWideBegun) std::this_thread::yield();
        p.finishForExit();
        auto t = p.lazyTotals();
        CHILD_CHECK(t.unitsLowered == t.unitsLoweredBeforeMain + 1);   // the one in flight finished
        mutator.join();
        CHILD_CHECK(result == 156);
        std::this_thread::sleep_for(20ms);
        auto t2 = p.lazyTotals();
        CHILD_CHECK(t2.unitsLowered == t.unitsLowered && t2.opsLoweredAfterMain == t.opsLoweredAfterMain);
        p.finishForExit();   // idempotent
        return 0;
    });
}
#endif

// SlabFull: with the slab nearly full after start-up, linkAndPublish of a unit returns an error
// naming ECO_RUN_CODE_SLAB_MB, the process lives, and the unit's slots still point at their lazy
// entries.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testSlabFull() {
    inChild([] {
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.engine.codeSlabBytes = 4u << 20;
        auto p = load(kBasic, o);
        eco::jit::LazyEngine &e = *p.engine;
        const auto &plan = e.plan();
        uint32_t wide = plan.index.byName.lookup("wide");
        uint32_t u = plan.index.functions[wide].unit;
        // Leave less than one page free.
        eco::jit::CodeSlab &slab = e.jit().codeSlab();
        uint64_t freeBytes = slab.freeBytes();
        if (freeBytes > 4096) slab.allocate(freeBytes - 4096);
        auto m = e.buildUnitModule(u);
        CHILD_CHECK(m);
        auto lowered = eco::lowerUnitModule(**m, e.request(u));
        CHILD_CHECK(lowered);
        // The test thread is the mutator here and runs no JIT code while it publishes.
        eco::jit::LazyEngine::MutatorParked parked(e);
        llvm::Error err = e.linkAndPublish(u, std::move(*lowered));
        CHILD_CHECK(bool(err));
        CHILD_CHECK(err.isA<eco::jit::LinkLeftNoTrace>());
        std::string text = llvm::toString(std::move(err));
        if (text.find("ECO_RUN_CODE_SLAB_MB") == std::string::npos) {
            std::fprintf(stderr, "the error does not name ECO_RUN_CODE_SLAB_MB: %s\n", text.c_str());
            return 1;
        }
        CHILD_CHECK(e.stubs()->slotValue(wide) == e.stubs()->lazyEntryAddress(wide));
        return 0;
    });
}
#endif

// LinkNeedsParkedMutator: after the load, a link outside the resolver with no MutatorParked
// scope is refused with a fatal message (review finding F2): a link may make pages of published
// code writable, which is sound only while no JIT code runs.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testLinkNeedsParkedMutator() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.speculate = eco::jit::SpeculatePolicy::Off;
        auto p = load(kBasic, o);
        eco::jit::LazyEngine &e = *p.engine;
        const uint32_t u = e.plan().index.functions[e.plan().index.byName.lookup("wide")].unit;
        auto m = e.buildUnitModule(u);
        if (!m) return 2;
        auto lowered = eco::lowerUnitModule(**m, e.request(u));
        if (!lowered) return 3;
        llvm::Error err = e.linkAndPublish(u, std::move(*lowered));
        llvm::consumeError(std::move(err));
        return 0;
    });
    if (!WIFSIGNALED(r.status) || WTERMSIG(r.status) != SIGABRT)
        TEST_FAIL("a link without a parked mutator was not refused (status " +
                  std::to_string(r.status) + ")");
    if (r.stderrText.find("would be linked while JIT code may run") == std::string::npos)
        TEST_FAIL("no message: " + r.stderrText);
}
#endif

// PublishHook (HEAP_105): a publication hook given through LoadOptions is called once per code
// unit with tier 0 and the unit's code range, before the unit's slot stores, for the units
// `start()` publishes and for the one linked at its first call; never for the data unit. A hook
// cannot be added once `start()` began.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testPublishHook() {
    inChild([] {
        struct Call {
            uint32_t unit;
            int tier;
            uint64_t lo, hi;
            bool slotsLazy;   // every member's slot held its lazy entry at the call
        };
        static std::vector<Call> calls;
        static eco::jit::LazyEngine *engine = nullptr;
        static bool beforeStartRan = false;
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.speculate = eco::jit::SpeculatePolicy::Off;
        o.beforeStart = [](eco::jit::LazyEngine &e) {
            engine = &e;
            beforeStartRan = true;
            // Legal here: start() has not begun. The control of the abort below.
            e.addPublishHook([](uint32_t, int, uint64_t, uint64_t) {});
        };
        o.publishHooks.push_back([](uint32_t unit, int tier, uint64_t lo, uint64_t hi) {
            bool lazy = engine != nullptr;
            if (engine && unit < engine->plan().units.size())
                for (uint32_t m : engine->plan().units[unit].members)
                    lazy &= engine->stubs()->slotValue(m) == engine->stubs()->lazyEntryAddress(m);
            calls.push_back({unit, tier, lo, hi, lazy});
        });
        auto p = load(kBasic, o);
        CHILD_CHECK(beforeStartRan);
        eco::jit::LazyEngine &e = *p.engine;
        const eco::UnitPlan &plan = e.plan();
        const uint32_t wide = plan.index.functions[plan.index.byName.lookup("wide")].unit;
        // Before main: every unit start() published was reported, and wide's was not.
        const size_t atLoad = calls.size();
        CHILD_CHECK(atLoad == p.lazyTotals().unitsLowered);
        for (const Call &c : calls) CHILD_CHECK(c.unit != wide);
        p.engine->markMainStarted();
        CHILD_CHECK(p.entry() == 156);
        CHILD_CHECK(calls.size() == atLoad + 1 && calls.back().unit == wide);
        std::vector<int> perUnit(plan.units.size(), 0);
        for (const Call &c : calls) {
            CHILD_CHECK(c.tier == 0);
            CHILD_CHECK(c.unit < plan.units.size() && c.unit != e.dataUnitId());
            CHILD_CHECK(c.lo < c.hi);
            CHILD_CHECK(c.slotsLazy);   // the hook ran before the slot stores
            ++perUnit[c.unit];
            for (uint32_t m : plan.units[c.unit].members) {
                const uint64_t body = e.stubs()->slotValue(m);
                CHILD_CHECK(body >= c.lo && body < c.hi);
            }
        }
        for (int n : perUnit) CHILD_CHECK(n <= 1);
        CHILD_CHECK(calls.size() == p.lazyTotals().unitsLowered);
        return 0;
    });
    // After start() began the hook list is read without a lock: adding to it aborts.
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        auto p = load(kBasic, o);
        p.engine->addPublishHook([](uint32_t, int, uint64_t, uint64_t) {});
        return 0;
    });
    if (!WIFSIGNALED(r.status) || WTERMSIG(r.status) != SIGABRT)
        TEST_FAIL("addPublishHook after start() did not abort (status " + std::to_string(r.status) + ")");
    if (r.stderrText.find("HEAP_105") == std::string::npos) TEST_FAIL("no message: " + r.stderrText);
}
#endif

// NoGcInResolve: the resolver, the scheduler, the engine and the cross-core barrier reference no
// allocator entry point and no safepoint (M33e, HEAP_102).
void testNoGcInResolve() {
#if defined(BUILD_DIR) && !defined(_WIN32)
    const std::string dir = std::string(BUILD_DIR) +
                            "/runtime/src/codegen/CMakeFiles/EcoProgramLoader.dir/__/jit/";
    for (const char *obj : {"EcoJitResolver.cpp.o", "EcoUnitScheduler.cpp.o", "EcoLazyEngine.cpp.o",
                            "EcoCoreSync.cpp.o"}) {
        const std::string path = dir + obj;
        if (!std::filesystem::exists(path)) TEST_FAIL("no object file " + path);
        std::string cmd = "nm -u -C '" + path + "' 2>&1";
        FILE *f = popen(cmd.c_str(), "r");
        if (!f) TEST_FAIL("cannot run nm");
        std::string out;
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
        if (pclose(f) != 0) TEST_FAIL("nm failed on " + path + ": " + out);
        for (const char *bad : {"eco_alloc", "__eco_safepoint_poll", "Elm::Allocator"})
            if (out.find(bad) != std::string::npos)
                TEST_FAIL(std::string(obj) + " references " + bad);
    }
#endif
}

}  // namespace

void registerJitLazyTests(Testing::TestSuite& suite) {
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("JitLazy/Basic", testBasic));
    suite.add(Testing::TestCase("JitLazy/Pinned", testPinned));
#endif
    suite.add(Testing::TestCase("JitLazy/Ledger", testLedger));
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("JitLazy/Initialisers", testInitialisers));
    suite.add(Testing::TestCase("JitLazy/Diagnostics", testDiagnostics));
    suite.add(Testing::TestCase("JitLazy/UnitLog and Totals", testUnitLogAndTotals));
    suite.add(Testing::TestCase("JitLazy/Exit", testExit));
    suite.add(Testing::TestCase("JitLazy/SlabFull", testSlabFull));
#endif
    suite.add(Testing::TestCase("JitLazy/NoGcInResolve", testNoGcInResolve));
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("JitLazy/LinkNeedsParkedMutator", testLinkNeedsParkedMutator));
    suite.add(Testing::TestCase("JitLazy/PublishHook", testPublishHook));
#endif
}
