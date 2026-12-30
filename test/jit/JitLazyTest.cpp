// Tests of the lazy JIT as a whole: a small program goes in through `loadProgram`, and the case watches what the
// engine does with it. A fault in how the parts work together, such as a unit linked twice, a call that never reaches
// its function, or work that goes on during the exit, could pass the tests of the single parts.
//
// The engine lowers and links a program in *units*, groups of functions compiled together. A call from another unit
// goes through a word called a *slot*, which holds the function's *lazy entry* until the unit is *published*, that is,
// linked and its addresses stored in the slots. A call that arrives at a lazy entry waits while the unit is made and
// published. That wait is a *pause*. A *pinned* unit holds a function that cannot be called in this way, and is
// published before main. In eager mode every unit is.
//
// The programs are MLIR text in the LLVM dialect: `kBasic`, `kPinned` and `kBadAsm`. A process can have only one
// started engine at a time, and a failure after the load ends the process, so each case that loads a program does it in
// a forked child (ForkedChild.hpp). A child reports a failed check with `CHILD_CHECK`.
//
// What the cases check:
// - Basic: the first call of an 18-argument function gives the right result with one pause and one more unit, and a
//   second run of main adds no pause. In eager mode the result is the same without a pause.
// - Pinned: a function with a vector parameter is in a pinned unit, whose slot is filled before main.
// - Ledger: a gc-leaf declaration, a promise that the function never collects garbage, is refused if the definition is
//   not stamped with the same promise, whichever of the two is seen first. A stamped definition is accepted.
// - Initialisers: with the call census on, some linked object has an initialiser.
// - Diagnostics: an invalid inline-assembly instruction gives an error that quotes it.
// - UnitLog and Totals: the numbers of rows in the five files of the unit log agree with the engine's totals, and the
//   hash of the unit plan is the same in four configurations.
// - Exit: `finishForExit` waits for the unit being made, and no unit is counted in the 20 ms after it.
// - SlabFull: a link without room in the code slab, the memory for JIT code, gives an error that names the setting to
//   change, and leaves the slot alone.
// - NoGcInResolve: four object files of the engine name none of three allocator and safepoint symbols.
// - LinkNeedsParkedMutator: a link after the load, without the declaration that no JIT code runs, aborts.
// - PublishHook: a publication hook is called once for each published code unit, before its slots are stored, and
//   adding one after the start aborts.
//
// The test program leaves the suite out on macOS. On Windows only Ledger and NoGcInResolve are registered, and
// NoGcInResolve checks nothing there. Basic, Pinned, Exit, SlabFull and PublishHook need lazy mode, so they fail where
// `lazyUnsupportedReason` gives a reason or `ECO_JIT_EAGER=1` is set.
//
// Among what is not tested: programs that use the Elm heap, tiering, `initGlobals`, the program and object caches, and
// that an initialiser runs once and before the slots are stored.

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

/// A program whose main calls `@wide` with 8 `i64` and 10 `f64` arguments and returns its result, 156.
///
/// The call is in a block that depends on `@flag`, so it is not certain to run, and the unit plan gives `@wide` a unit
/// of its own. `@flag` is 1, so the call does run. The result is 1+..+8 + (1.5+..+10.5) * 2 = 36 + 120, which is exact
/// in `f64`. Above -O0 a copy of `@wide` can be inlined into main, and then main does not call the unit.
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

/// A program whose main calls `@vsum`, which adds the first two elements of a vector, and returns its result, 42.
///
/// The resolver, which serves a first call, does not support a vector parameter, so the unit of `@vsum` is pinned.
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

/// A program with a function `@broken` whose inline assembly is not a valid instruction. The error shows only when the
/// function is lowered to machine code: the MLIR is valid.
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

/// Loads the program `mlir` with the options `o`, except that the engine's messages start with "JitLazy: ", and returns
/// it with its engine started. Throws through `TEST_FAIL` if the load fails, which makes a forked child exit with a
/// status other than 0. What the pointers in `o` refer to must outlive the result.
eco::jit::LinkedProgram load(const std::string &mlir, eco::jit::LoadOptions o) {
    o.fatalPrefix = "JitLazy: ";
    auto linked = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(mlir, "jit-lazy"), o);
    if (!linked) TEST_FAIL("loadProgram: " + llvm::toString(linked.takeError()));
    return std::move(*linked);
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Runs `scenario` in a forked child, and fails the test with the child's stderr unless the child exits with 0, which
/// is what `scenario` must return for success.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}
#endif

/// Checks `cond` in a scenario for a forked child. If it is false, prints it with its line to stderr and returns 1 from
/// the enclosing function, which must therefore return `int`.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks a first call in lazy mode, and the same program in eager mode.
///
/// Lazy: main returns 156, and the call of `@wide` adds one unit and is the only pause. Main run again returns 156 with
/// no further pause. Eager: main returns 156, no pause is counted, and every unit of the plan was lowered. In both, the
/// stack maps are complete after the load.
void testBasic() {
    inChild([] {
        eco::jit::LoadOptions o;
        o.optLevel = 0;   // above -O0 a copy of @wide can be inlined into main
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that in lazy mode the unit of `@vsum` is the one pinned unit, that its slot no longer holds the lazy entry
/// before main, and that main returns 42 without a pause.
///
/// The load is at the default level, where a copy of `@vsum` can be inlined into main, so the result does not show that
/// the code of the pinned unit ran.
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

/// Checks `GcLeafLedger` on hand-made reports, without a program.
///
/// A unit that declares `f` gc-leaf is refused after a unit that defines `f` without the stamp, with the expected text.
/// In the other order the definition is refused, whatever the text. After the declaration a stamped definition passes.
/// The first refusal names `f`, and not `eco_runtime_fn`, which is declared gc-leaf too but which no unit defines.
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
    other.commit(caller);
    llvm::Error err2 = other.check(owner);
    if (!err2) TEST_FAIL("an unstamped definition of a declared leaf passed");
    llvm::consumeError(std::move(err2));
    stampedOwner.allDefs = {"f"};
    stampedOwner.stampedDefs = {"f"};
    if (auto e = other.check(stampedOwner)) TEST_FAIL(llvm::toString(std::move(e)));
}

/// A listener that counts the objects with initialisers, and the units whose slot was already filled when their object
/// was announced.
///
/// The second count looks only at the unit's first function, and only at objects announced while `engine` is set.
/// The call comes when the object is linked, before its initialisers run, so neither count shows when they run.
struct InitListener : eco::jit::JitObjectListener {
    /// The engine whose slots are read, or null to leave them out. Not owned; it must be alive at each call.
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
/// The listener of the case Initialisers, or null before it runs. Nothing reads it.
InitListener *gInitListener = nullptr;
/// Does nothing. It stands in for a host's `unitBegins` hook.
void initHook(const char *) {}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that with `ECO_CALL_CENSUS=1`, which gives an object with counted calls an initialiser that registers its
/// counters, main returns 156 and at least one linked object has an initialiser.
///
/// The check of the slots covers only units linked after the load, because `listener.engine` is set then. Here that is
/// `@wide`, which makes no call. That an initialiser ran, that it ran once, and that it ran before the slots were
/// stored are not checked.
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that lowering the unit of `@broken` returns an error whose text quotes the bad instruction, and does not end
/// the process.
///
/// It calls the steps of the lowering itself, without an engine. The unit plan's size cap is 0, so each function is a
/// unit of its own.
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

/// Returns the rows of the CSV file at `path` as fields, the header row included. Quotes have no special meaning.
///
/// If the first line starts with `#`, it is left out and, if `first` is not null, stored in `*first`, which is
/// otherwise left alone. The result is empty if the file cannot be read.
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

/// Returns the 16 characters after `plan_hash=` in `firstLine`, or an empty string if it is not there.
std::string planHashOf(const std::string &firstLine) {
    auto at = firstLine.find("plan_hash=");
    if (at == std::string::npos) return "";
    return firstLine.substr(at + 10, 16);
}

/// Creates a directory for this process in the system's temporary directory, if it is not there yet, and returns its
/// path. The caller removes it.
std::string scratchDir() {
    std::string d = std::filesystem::temp_directory_path().string() + "/eco-jit-lazy-" +
                    std::to_string(::getpid());
    std::filesystem::create_directories(d);
    return d;
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks the unit log, the files that `ECO_RUN_UNIT_LOG` asks for, against the engine's totals.
///
/// Four children run `kBasic` at -O0, at -O2, in eager mode and with one compile thread. In each:
/// - `events` has one row for the start of main, one for each pause, and one for each other unit lowered, all of those
///   before main. Rows with another trigger are ignored;
/// - `functions` and `plan` have as many rows as the program has functions and units;
/// - the first row of `code` is that of the stub block, and there is one more for each function lowered;
/// - `objects` has two rows, meant for the stub block and the data unit, more than units were lowered.
///
/// The plan hash must be the same in `events` and `plan`, and in all four children. A hash missing everywhere would
/// pass, since `planHashOf` then gives equal empty strings.
///
/// A fifth child runs without the variable. The check that it wrote no file cannot fail, because the program is never
/// given the path that is looked for. If the case fails, its directory stays behind.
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

/// Whether work on the unit of `@wide` has begun in this process. `wideBegins` sets it on a compile thread.
std::atomic<bool> gWideBegun{false};
/// Sets `gWideBegun` if `head`, the name of the unit that a compile thread begins, is `wide`. A `unitBegins` hook.
void wideBegins(const char *head) {
    if (std::string(head) == "wide") gWideBegun = true;
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks an exit while a first call waits for its unit.
///
/// A second thread runs main. Once work on `@wide` has begun, `finishForExit` is called. When it returns, that unit
/// counts as lowered, main goes on to return 156, and 20 ms later the counts of units and of operations lowered are the
/// same. A second `finishForExit` must return too. If work on `@wide` never began, the case would wait for ever.
void testExit() {
    inChild([] {
        eco::jit::LoadOptions o;
        o.optLevel = 0;   // above -O0 a copy of @wide can be inlined into main
        // Speculation could lower @wide ahead, and the exit would then not meet a first call.
        o.speculate = eco::jit::SpeculatePolicy::Off;
        o.compileThreadHooks.unitBegins = &wideBegins;
        auto p = load(kBasic, o);
        p.engine->markMainStarted();
        std::atomic<int64_t> result{0};
        std::thread mutator([&] { result = p.entry(); });
        while (!gWideBegun) std::this_thread::yield();
        p.finishForExit();
        auto t = p.lazyTotals();
        CHILD_CHECK(t.unitsLowered == t.unitsLoweredBeforeMain + 1);
        mutator.join();
        CHILD_CHECK(result == 156);
        std::this_thread::sleep_for(20ms);
        auto t2 = p.lazyTotals();
        CHILD_CHECK(t2.unitsLowered == t.unitsLowered && t2.opsLoweredAfterMain == t.opsLoweredAfterMain);
        p.finishForExit();
        return 0;
    });
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that `linkAndPublish` of the unit of `@wide`, with the slab nearly full, returns a `LinkLeftNoTrace` error
/// that names `ECO_RUN_CODE_SLAB_MB`, and that the slot of `@wide` still holds its lazy entry. Main is not run.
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
        // Leaves at most one whole page free, which is too little for the unit.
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that `linkAndPublish` after the load, with no `MutatorParked` object alive, ends the process with SIGABRT and
/// a message that says why.
///
/// A link may make pages that hold published code writable, which is sound only while no JIT code runs, and
/// `MutatorParked` is the declaration that none does.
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks when and with what a publication hook is called, and that none can be added late.
///
/// The hook is given through `LoadOptions::publishHooks`. It is called once for each unit that the load publishes, not
/// for `@wide` before main, then once for `@wide` at its first call, and never for the data unit. Each call has tier 0,
/// and comes while the slots of all the unit's functions hold their lazy entries. Those slots later hold addresses in
/// the code range that the call gave.
///
/// `addPublishHook` in `beforeStart` does not end the process; whether the hook added there is called is not checked.
/// In a second child it is called after the load and must end the process with SIGABRT and a message.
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
            // Allowed here, since `start` has not begun. The second child does the same too late.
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
            CHILD_CHECK(c.slotsLazy);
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
    // Once `start` has begun, the hooks are read without a lock, so adding one aborts.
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

/// Checks with `nm` that the object files of the resolver, the scheduler, the engine and the cross-core barrier have no
/// undefined symbol whose name contains `eco_alloc`, `__eco_safepoint_poll` or `Elm::Allocator`.
///
/// While a first call is served, the calling thread must neither allocate on the Elm heap nor stop for a collection.
/// Other ways to the heap, and what these files reach through other files, are not looked for.
///
/// The object files are found in the CMake build tree, and the case fails if one is missing or `nm` fails. It checks
/// nothing on Windows or in a build without `BUILD_DIR`.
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
