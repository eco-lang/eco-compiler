// Tests of loop swapping, by which a call that is running a loop in tier-0 code, the quick code that a unit (what the
// JIT compiles together) first runs in, goes on in optimised tier-1 code without returning first. A value carried over
// wrongly can give a wrong result with no crash, and a loop that never moves gives the right result slowly. So the
// cases that run a program check its result, and most of them also the exact number of moves.
//
// Only some loops can be moved; these are called admitted. Tier-0 code has a swap site on each back edge of such a
// loop. The loop's entry is tier-1 code, a copy of the function that starts at the loop's header. Arming a site stores
// what it needs to jump to the entry, and the jump is a transfer. `TierSwap` describes the modes. In the eager ones,
// `On` and `Only`, the entries are part of the unit's tier-1 object, and are armed when that is published if its loops
// agree with those of the tier-0 object. In the lazy ones, `Lazy` and `LazyOnly`, that publication starts a countdown
// for each loop, and a loop that reaches 0 requests an entry, which is lowered as an object of its own. `Check` and
// `LazyCheck` have sites and never transfer. eco-run uses `Lazy` unless told not to swap, and the other modes that swap
// are reached only from a test host.
//
// The program that is run is `kFixture`, lowered at level 0 with one function to a unit: `work`, with two nested loops,
// the inner of which calls a probe that a test can set, `spin`, with one loop, `leaf`, with none, and `main`, with one.
// Loops are numbered with an outer loop before those inside it, so loop 0 of `work` is the outer one and loop 1 the
// inner. The functions of `loopIr` are LLVM IR for the cases that change IR without running it.
//
// What the cases check:
//
// - ObjectsAndFacts: the swap symbols, facts, key lines and refused requests of the eager forms, and a run with
//   swapping off.
// - TransferMidCall: `On` with a tier-1 object published in the middle of a call of `work`. The call transfers once.
// - OnlyMode: the counts of runs under `Only`, `Check` and `On`.
// - PlansDiffer: a tier-1 object whose facts differ from the tier-0 object's is published and not armed.
// - ForeignNamesRefused: objects that name swap symbols they have no right to are refused.
// - SiteDigests: what the digest of one loop depends on.
// - LazySiteNoCall: the check that a lazy site has no call but the swap call.
// - EntryCloneMatchesEager: for a function with one loop, `addLoopEntry` and `addLoopEntries` make the same entry.
// - LazyRefusedRequests: the requests that the lazy forms do not allow.
// - LazyObjects: the symbols, facts and digests of the lazy forms.
// - LazyPageLayout: the lazy layout of the swap page, and the scanner that finds requests.
// - LazyForeignWordRefused: as ForeignNamesRefused, for tier-0 objects under `Lazy`.
// - LazyCheckNeverWants: the counts of a run under `LazyCheck`.
// - LazyTransferMidCall: as TransferMidCall, under `Lazy`, with the values of the loop words on the way.
// - LazyExitCancels: an entry job that is running at the exit is cancelled.
// - LazyOnlyMode: the counts of a run under `LazyOnly`.
// - LazyPlansDiffer and LazyEntryFails: a loop whose entry is refused, or cannot be lowered, ends in tier 0.
//
// Among what is not tested: programs with a heap, and so a collection near a transfer; a transfer that carries anything
// but 64-bit integers; units of several functions; a unit that becomes hot by its own count.
//
// The cases exist only on x86-64 Linux, and elsewhere none is registered. Each case that loads a program does so in a
// forked child, because an engine reserves state of the whole process. The one time measured by the engine that a case
// checks, in LazyOnlyMode, is only compared with 0. Two cases wait for the engine's threads with `waitFor`, and fail if
// its limit is reached. Under `LazyOnly` the program itself waits for the answer to each request, with no limit.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/codegen/EcoLoopSwap.h"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/jit/EcoJIT.h"
#include "../../runtime/src/jit/EcoLazyEngine.h"
#include "../../runtime/src/jit/EcoLoopSwapPage.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/jit/EcoTiering.h"
#include "../../runtime/src/jit/EcoUnitScheduler.h"
#include "../../runtime/src/jit/EcoUnitLoweringKey.h"

#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

/// Checks `cond` in a scenario that runs in a forked child. If it is false, prints its text and the line on stderr and
/// returns 1 from the enclosing function, which must return `int`. It is a macro because of that return.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if defined(__linux__) && defined(__x86_64__)   // the only platform on which a run tiers

using eco::LoopSwap;
using eco::jit::LazyEngine;
using eco::jit::LazyTotals;
using eco::jit::LoadOptions;
using eco::jit::TierDetect;
using eco::jit::TierPolicy;
using eco::jit::TierSeam;
using eco::jit::TierSwap;

/// Runs `scenario` in a forked child, and fails the case, with what the child wrote to stderr, unless the child exits
/// with status 0. The child exits with the result of `scenario`.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

/// The result of `work(4, 5)` in `kFixture`.
constexpr int64_t kWork = 260;
/// The result of the fixture's `main`: `work(4, 5)` plus five times `spin(100)`, which is 4950.
constexpr int64_t kResult = kWork + 5 * 4950;
/// The number of times one run of the fixture calls the probe: 4 passes of the outer loop of `work` with 5 of the
/// inner.
constexpr int kProbeCalls = 20;
/// The program that the cases run, in MLIR's LLVM dialect.
///
/// `work(n, k)` has two nested loops. The inner one calls the function that `probe_ptr` points to with j, and adds
/// (i + k) * j to the sum. The outer loop computes i + k, so to go on from the inner loop's header, code needs a value
/// that is neither a phi of that header nor a parameter. `spin(n)` is one loop that calls nothing. `leaf(x)` is x + 1.
/// `main` calls `work` once and then, in a loop of five passes, `spin` and `leaf`. `probe_ptr` starts as null, so
/// `setProbe` must be called before `main` runs.
const char *kFixture = R"mlir(
module {
  llvm.mlir.global external @probe_ptr() : !llvm.ptr {
    %n = llvm.mlir.zero : !llvm.ptr
    llvm.return %n : !llvm.ptr
  }
  llvm.func @work(%n: i64, %k: i64) -> i64 {
    %z = llvm.mlir.constant(0 : i64) : i64
    %o = llvm.mlir.constant(1 : i64) : i64
    %pa = llvm.mlir.addressof @probe_ptr : !llvm.ptr
    llvm.br ^ohead(%z, %z : i64, i64)
  ^ohead(%i: i64, %acc: i64):
    %oc = llvm.icmp "slt" %i, %n : i64
    llvm.cond_br %oc, ^obody, ^exit
  ^obody:
    %scale = llvm.add %i, %k : i64
    llvm.br ^ihead(%z, %acc : i64, i64)
  ^ihead(%j: i64, %a: i64):
    %ic = llvm.icmp "slt" %j, %k : i64
    llvm.cond_br %ic, ^ibody, ^olatch
  ^ibody:
    %p = llvm.load %pa : !llvm.ptr -> !llvm.ptr
    llvm.call %p(%j) : !llvm.ptr, (i64) -> ()
    %t = llvm.mul %scale, %j : i64
    %a2 = llvm.add %a, %t : i64
    %j2 = llvm.add %j, %o : i64
    llvm.br ^ihead(%j2, %a2 : i64, i64)
  ^olatch:
    %i2 = llvm.add %i, %o : i64
    llvm.br ^ohead(%i2, %a : i64, i64)
  ^exit:
    llvm.return %acc : i64
  }
  llvm.func @spin(%n: i64) -> i64 {
    %z = llvm.mlir.constant(0 : i64) : i64
    %o = llvm.mlir.constant(1 : i64) : i64
    llvm.br ^head(%z, %z : i64, i64)
  ^head(%i: i64, %acc: i64):
    %c = llvm.icmp "slt" %i, %n : i64
    llvm.cond_br %c, ^body, ^exit
  ^body:
    %acc2 = llvm.add %acc, %i : i64
    %i2 = llvm.add %i, %o : i64
    llvm.br ^head(%i2, %acc2 : i64, i64)
  ^exit:
    llvm.return %acc : i64
  }
  llvm.func @leaf(%x: i64) -> i64 {
    %o = llvm.mlir.constant(1 : i64) : i64
    %r = llvm.add %x, %o : i64
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %z = llvm.mlir.constant(0 : i64) : i64
    %o = llvm.mlir.constant(1 : i64) : i64
    %four = llvm.mlir.constant(4 : i64) : i64
    %five = llvm.mlir.constant(5 : i64) : i64
    %hundred = llvm.mlir.constant(100 : i64) : i64
    %w = llvm.call @work(%four, %five) : (i64, i64) -> i64
    llvm.br ^shead(%z, %w : i64, i64)
  ^shead(%j: i64, %acc: i64):
    %sc = llvm.icmp "slt" %j, %five : i64
    llvm.cond_br %sc, ^sbody, ^rest
  ^sbody:
    %s = llvm.call @spin(%hundred) : (i64) -> i64
    %acc2 = llvm.add %acc, %s : i64
    %j2 = llvm.call @leaf(%j) : (i64) -> i64
    llvm.br ^shead(%j2, %acc2 : i64, i64)
  ^rest:
    llvm.return %acc : i64
  }
}
)mlir";

/// Returns the options of a run that tiers from level 0 with swap mode `swap`, one function to a unit and no
/// speculation. The threshold is the largest there is, so no unit gets to tier 1 unless the caller makes it.
///
/// It sets `ECO_JIT_UNIT_MAX_OPS` and removes four variables that the environment may have set, so it is for use in a
/// child.
LoadOptions swapOptions(TierSwap swap) {
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    for (const char *v : {"ECO_RUN_TIER", "ECO_RUN_TIER_HOT_MS", "ECO_CALL_CENSUS", "ECO_RUN_UNIT_LOG"})
        unsetenv(v);
    LoadOptions o;
    o.optLevel = 0;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.fatalPrefix = "JitSwap: ";
    o.tier = TierPolicy::On;
    o.tierDetect = TierDetect::CountLoops;
    o.tierHotCalls = eco::jit::kTierHotCallsMax;
    o.tierSwap = swap;
    return o;
}

/// Returns the options of `swapOptions(swap)` changed so that a unit that is called through its slot is taken to tier
/// 1, unless that fails, before its first such call goes on: forced mode, in which a unit counts as hot at once, and
/// sync mode.
LoadOptions syncOptions(TierSwap swap) {
    LoadOptions o = swapOptions(swap);
    o.tierHotNs = 0;
    o.tierSync = true;
    return o;
}

/// Loads the program `text` with the options `o` and starts its engine. A process can have only one such engine
/// at a time.
llvm::Expected<eco::jit::LinkedProgram> load(const std::string &text, const LoadOptions &o) {
    return eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(text, "swap"), o);
}

/// Declares `p`, the loaded program `text` as an `llvm::Expected`. If the load fails, prints the error on stderr and
/// returns 1 from the enclosing function. It is a macro because of the declaration and the return.
#define LOAD_OR_FAIL(p, text, o)                                                       \
    auto p = load(text, o);                                                            \
    if (!p) {                                                                          \
        std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());     \
        return 1;                                                                      \
    }

/// Returns the unit of the function `name`, which is `eco_main` for the program's `main`. The function must exist: for
/// an unknown name the result is the unit of function 0.
uint32_t unitOf(const LazyEngine &e, const std::string &name) {
    return e.plan().index.functions[e.plan().index.byName.lookup(name)].unit;
}

/// Adds the names of the symbols of `object` to `defined` and `undefined`, leaving out those without a name. Returns
/// false if the object cannot be read, when some names may have been added.
bool symbolsOf(llvm::MemoryBufferRef object, std::set<std::string> &defined,
               std::set<std::string> &undefined) {
    auto obj = llvm::object::ObjectFile::createObjectFile(object);
    if (!obj) {
        llvm::consumeError(obj.takeError());
        return false;
    }
    for (const llvm::object::SymbolRef &s : (*obj)->symbols()) {
        auto name = s.getName();
        auto flags = s.getFlags();
        if (!name || !flags) {
            if (!name) llvm::consumeError(name.takeError());
            if (!flags) llvm::consumeError(flags.takeError());
            return false;
        }
        if (name->empty()) continue;
        ((*flags & llvm::object::SymbolRef::SF_Undefined) ? undefined : defined).insert(name->str());
    }
    return true;
}

/// Lowers unit `u` with the engine's own tier-0 request, its swap form replaced by `swap`. Nothing is linked.
llvm::Expected<eco::LoweredUnit> lowerCold(LazyEngine &e, uint32_t u, LoopSwap swap) {
    auto m = e.buildUnitModule(u);
    if (!m) return m.takeError();
    eco::UnitRequest r = e.request(u);
    r.loopSwap = swap;
    return eco::lowerUnitModule(**m, r);
}

/// Lowers unit `u` with the tier-1 request and swap form `swap`. Nothing is linked.
///
/// The module is the one for tier 0. The engine's own tier-1 jobs extract theirs with the split facts of
/// `kTierUpLevel`, which can add copies of small functions.
llvm::Expected<eco::LoweredUnit> lowerHot(LazyEngine &e, uint32_t u, LoopSwap swap) {
    auto m = e.buildUnitModule(u);
    if (!m) return m.takeError();
    eco::UnitRequest r = eco::hotUnitRequestFor(e.plan(), u, e.request(u).lowering);
    r.loopSwap = swap;
    return eco::lowerUnitModule(**m, r);
}

/// Returns the lines that `r` adds to the key of a cached object.
std::string keyLines(const eco::UnitRequest &r) {
    std::string out;
    eco::jit::appendUnitRequestKey(r, out);
    return out;
}

/// Returns whether any of `names` begins with `prefix`.
bool hasPrefix(const std::set<std::string> &names, const char *prefix) {
    for (const std::string &n : names)
        if (n.rfind(prefix, 0) == 0) return true;
    return false;
}

/// Does nothing. It is the probe of the cases that need none.
void noProbe(int64_t) {}

/// Makes `probe` the function that `work` calls, and returns whether the fixture's `probe_ptr` was found. The program
/// must not be running.
bool setProbe(LazyEngine &e, void (*probe)(int64_t)) {
    auto globals = e.jit().lookupAll({"probe_ptr"});
    if (!globals) {
        llvm::consumeError(globals.takeError());
        return false;
    }
    *reinterpret_cast<void (**)(int64_t)>((*globals)[0]) = probe;
    return true;
}

/// Checks the objects of `work` that the eager swap forms give, against those without a form.
///
/// The object with sites refers to the unit's swap word and the transfer area and neither defines nor refers to a loop
/// entry. The object with entries defines the entries of both loops, and of the swap symbols refers to the area and to
/// no swap word. Their facts are equal, with two entries. Two lowerings with the same form give the same bytes. The
/// objects without a form have no facts and none of these names. For `leaf`, which has no loop, asking for sites does
/// not change the object.
///
/// A request's key has a line for its swap form, and none without one. Sites are refused at tier 1 and entries at tier
/// 0. The engine was loaded with swapping off: it has no swap page, its request for `work` has no form, and a run gives
/// the right result with swap counts of 0.
void testObjectsAndFacts() {
    inChild([] {
        LoadOptions o = swapOptions(TierSwap::Off);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        CHILD_CHECK(e.tierSwap() == TierSwap::Off && e.swapPage() == nullptr);
        const uint32_t work = unitOf(e, "work"), leaf = unitOf(e, "leaf");
        CHILD_CHECK(!e.unitSwapSites(work) && e.request(work).loopSwap == LoopSwap::None);
        auto plain = lowerCold(e, work, LoopSwap::None);
        auto sites = lowerCold(e, work, LoopSwap::Sites), sites2 = lowerCold(e, work, LoopSwap::Sites);
        auto hot = lowerHot(e, work, LoopSwap::None);
        auto entries = lowerHot(e, work, LoopSwap::Entries), entries2 = lowerHot(e, work, LoopSwap::Entries);
        CHILD_CHECK(plain && sites && sites2 && hot && entries && entries2);
        CHILD_CHECK(sites->object->getBuffer() == sites2->object->getBuffer());
        CHILD_CHECK(entries->object->getBuffer() == entries2->object->getBuffer());
        CHILD_CHECK(sites->object->getBuffer() != plain->object->getBuffer());
        CHILD_CHECK(plain->swap.empty() && hot->swap.empty());
        CHILD_CHECK(sites->swap.entries.size() == 2 && !sites->swap.digest.empty());
        CHILD_CHECK(sites->swap == entries->swap);
        CHILD_CHECK(sites->swap.entries[0] == eco::loopEntryName(0, "work") &&
                    sites->swap.entries[1] == eco::loopEntryName(1, "work"));
        CHILD_CHECK(eco::loopEntryFunction(sites->swap.entries[1]) == "work");
        CHILD_CHECK(sites->bodies == plain->bodies && entries->bodies == hot->bodies);
        const std::string word = std::string(eco::kSwapWordPrefix) + "work";
        std::set<std::string> d, u;
        CHILD_CHECK(symbolsOf(sites->object->getMemBufferRef(), d, u));
        CHILD_CHECK(u.count(word) && u.count(eco::kSwapAreaName) && !hasPrefix(d, eco::kLoopEntryPrefix) &&
                    !hasPrefix(u, eco::kLoopEntryPrefix));
        d.clear(), u.clear();
        CHILD_CHECK(symbolsOf(entries->object->getMemBufferRef(), d, u));
        CHILD_CHECK(d.count(sites->swap.entries[0]) && d.count(sites->swap.entries[1]));
        CHILD_CHECK(u.count(eco::kSwapAreaName) && !hasPrefix(u, eco::kSwapWordPrefix));
        for (const eco::LoweredUnit *l : {&*plain, &*hot}) {
            d.clear(), u.clear();
            CHILD_CHECK(symbolsOf(l->object->getMemBufferRef(), d, u));
            for (const std::set<std::string> *s : {&d, &u})
                CHILD_CHECK(!hasPrefix(*s, eco::kSwapWordPrefix) && !hasPrefix(*s, eco::kLoopEntryPrefix) &&
                            !s->count(eco::kSwapAreaName));
        }
        auto leafPlain = lowerCold(e, leaf, LoopSwap::None), leafSites = lowerCold(e, leaf, LoopSwap::Sites);
        CHILD_CHECK(leafPlain && leafSites && leafSites->swap.empty());
        CHILD_CHECK(leafPlain->object->getBuffer() == leafSites->object->getBuffer());
        eco::UnitRequest r = e.request(work);
        const std::string none = keyLines(r);
        r.loopSwap = LoopSwap::Sites;
        const std::string ks = keyLines(r);
        r.loopSwap = LoopSwap::Entries;
        const std::string ke = keyLines(r);
        CHILD_CHECK(none.find("loopSwap") == std::string::npos);
        CHILD_CHECK(ks.find("loopSwap=sites\n") != std::string::npos &&
                    ke.find("loopSwap=entries\n") != std::string::npos && ks != ke);
        for (bool hotRequest : {true, false}) {
            auto bad = hotRequest ? lowerHot(e, work, LoopSwap::Sites) : lowerCold(e, work, LoopSwap::Entries);
            CHILD_CHECK(!bad);
            CHILD_CHECK(llvm::toString(bad.takeError()).find("CGEN_109") != std::string::npos);
        }
        CHILD_CHECK(setProbe(e, &noProbe));
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kResult);
        p->finishForExit();
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierSwapSites == 0 && t.tierSwapUnits == 0 && t.tierSwapArmed == 0 && t.tierSwaps == 0);
        return 0;
    });
}

/// What TransferMidCall shares with `midCallProbe`, which has no other way to get at it.
struct MidCall {
    LazyEngine *engine = nullptr;   ///< Not owned. Set before `main` runs, and valid while it does.
    uint32_t unit = 0;              ///< The unit of `work`.
    std::optional<eco::LoweredUnit> hot;        ///< The tier-1 object of `work`. Empty once the probe has used it.
    std::atomic<uint64_t> hotLo{0}, hotHi{0};   ///< The address range of its code. 0 until it is published.
    /// The number of probe calls, and of those from tier-0 code after the publication and from tier-1 code before and
    /// after it. The call that publishes counts as before.
    int calls = 0, tier0After = 0, tier1Before = 0, tier1After = 0;
    int publishAt = 7;   ///< The index, from 0, of the call that publishes. -1 for none, when every call is after.
    std::string error;
};
/// The state of TransferMidCall. Each forked child starts with a fresh copy.
MidCall gMid;

/// Counts the call by the tier of the code it returns to, and at call `publishAt` publishes the tier-1 object of `work`
/// and waits for that to end.
void midCallProbe(int64_t) {
    const uint64_t ret = reinterpret_cast<uint64_t>(__builtin_return_address(0));
    const uint64_t lo = gMid.hotLo.load(std::memory_order_acquire);
    const bool inHot = lo != 0 && ret >= lo && ret < gMid.hotHi.load(std::memory_order_acquire);
    const int n = gMid.calls++;
    if (n <= gMid.publishAt)
        gMid.tier1Before += inHot;
    else
        (inHot ? gMid.tier1After : gMid.tier0After) += 1;
    if (n == gMid.publishAt && gMid.hot) {
        // `publishHot` may not be called on the thread that runs the program.
        std::thread t([] {
            if (llvm::Error err = gMid.engine->publishHot(gMid.unit, std::move(*gMid.hot)))
                gMid.error = llvm::toString(std::move(err));
        });
        t.join();
        gMid.hot.reset();
    }
}

/// Checks, with each linker, that a call of `work` moves to tier 1 while it runs.
///
/// The probe publishes the tier-1 object, with its entries, at its 8th call (i = 1, j = 2). The calls up to then come
/// from tier-0 code and all later ones from the tier-1 object. The result is right, `work` is armed, and it has made
/// one transfer. In a second run every probe call comes from tier-1 code and no transfer is added, so the slot leads
/// there.
void testTransferMidCall() {
    for (eco::jit::JITLinkerKind linker : {eco::jit::JITLinkerKind::RuntimeDyld, eco::jit::JITLinkerKind::JITLink})
        inChild([linker] {
            LoadOptions o = swapOptions(TierSwap::On);
            o.engine.linker = linker;
            o.publishHooks.push_back([](uint32_t unit, int tier, uint64_t lo, uint64_t hi) {
                if (tier == 1 && unit == gMid.unit) {
                    gMid.hotHi.store(hi, std::memory_order_release);
                    gMid.hotLo.store(lo, std::memory_order_release);
                }
            });
            LOAD_OR_FAIL(p, kFixture, o);
            LazyEngine &e = *p->engine;
            const uint32_t work = unitOf(e, "work");
            CHILD_CHECK(e.tierSwap() == TierSwap::On && e.swapPage() != nullptr);
            CHILD_CHECK(e.unitSwapSites(work) && e.request(work).loopSwap == LoopSwap::Sites);
            CHILD_CHECK(!e.unitSwapSites(e.dataUnitId()));
            auto hot = lowerHot(e, work, LoopSwap::Entries);
            CHILD_CHECK(!!hot);
            gMid.engine = &e;
            gMid.unit = work;
            gMid.hot = std::move(*hot);
            CHILD_CHECK(setProbe(e, &midCallProbe));
            e.markMainStarted();
            CHILD_CHECK(!e.swapPage()->armed(work));
            CHILD_CHECK(p->entry() == kResult);
            if (!gMid.error.empty()) {
                std::fprintf(stderr, "publishHot: %s\n", gMid.error.c_str());
                return 1;
            }
            CHILD_CHECK(gMid.calls == kProbeCalls);
            CHILD_CHECK(gMid.tier1Before == 0);
            CHILD_CHECK(gMid.tier0After == 0);
            CHILD_CHECK(gMid.tier1After == kProbeCalls - gMid.publishAt - 1);
            CHILD_CHECK(e.swapPage()->armed(work) && e.swapPage()->transfers(work) == 1);
            gMid.calls = 0;
            gMid.publishAt = -1;
            gMid.tier1After = gMid.tier0After = 0;
            CHILD_CHECK(p->entry() == kResult);
            CHILD_CHECK(gMid.tier1After == kProbeCalls && gMid.tier0After == 0);
            CHILD_CHECK(e.swapPage()->transfers(work) == 1);
            p->finishForExit();
            const LazyTotals t = p->lazyTotals();
            CHILD_CHECK(t.tierSwaps == 1 && t.tierSwapArmed == 1 && t.tierSwapRefused == 0);
            CHILD_CHECK(t.tierSwapUnits == 3 && t.tierSwapSites == 4);   // loops: `work` 2, `spin` 1, `main` 1
            const eco::jit::TierTestSnapshot snap = eco::jit::tierTestSnapshot();
            CHILD_CHECK(snap.swap == TierSwap::On && snap.swaps == 1 && snap.swapArmed == 1);
            return 0;
        });
}

/// Checks the counts and the result of runs with the options of `syncOptions`.
///
/// Under `Only` the slots keep their tier-0 bodies, so a transfer is the only way into tier-1 code. There are three,
/// one each in `work`, `spin` and `main`. `main` moves at the end of its first pass, and its tier-1 code has copies of
/// `spin` and `leaf`, so the four later calls of `spin` do not go through its tier-0 code.
///
/// Under `Check` nothing is armed and nothing transfers. Under `On` two units are armed, but their first calls already
/// enter tier-1 code and nothing transfers. In both, only `main` and `work` get to tier 1, because of those copies.
void testOnlyMode() {
    for (TierSwap mode : {TierSwap::Only, TierSwap::Check, TierSwap::On})
        inChild([mode] {
            LoadOptions o = syncOptions(mode);
            LOAD_OR_FAIL(p, kFixture, o);
            LazyEngine &e = *p->engine;
            CHILD_CHECK(setProbe(e, &noProbe));
            e.markMainStarted();
            CHILD_CHECK(p->entry() == kResult);
            p->finishForExit();
            const LazyTotals t = p->lazyTotals();
            if (mode == TierSwap::Only) {
                CHILD_CHECK(t.tierPublished == 4 && t.tierSwapUnits == 3 && t.tierSwapSites == 4);
                CHILD_CHECK(t.tierSwapArmed == 3 && t.tierSwapRefused == 0);
                CHILD_CHECK(t.tierSwaps == 3 && t.tierEntries == 0 && t.tierFirstCallsTier0 == 0);
                for (const char *f : {"work", "spin", "eco_main"})
                    CHILD_CHECK(e.swapPage()->transfers(unitOf(e, f)) == 1);
            } else if (mode == TierSwap::Check) {
                CHILD_CHECK(t.tierPublished == 2 && t.tierSwapUnits == 2 && t.tierSwapSites == 3);
                CHILD_CHECK(t.tierSwapArmed == 0 && t.tierSwaps == 0 && t.tierEntries == 2);
            } else {
                CHILD_CHECK(t.tierPublished == 2 && t.tierSwapArmed == 2 && t.tierSwapRefused == 0);
                CHILD_CHECK(t.tierSwaps == 0 && t.tierEntries == 2);
            }
            return 0;
        });
}

/// Checks that a tier-1 object whose swap facts differ from those of its unit's tier-0 object is published but not
/// armed.
///
/// The seam changes the digest of each object that has entries. Under `Only`, all four units are published, the three
/// with loops count as refused, nothing transfers, and the result is right.
void testPlansDiffer() {
    inChild([] {
        LoadOptions o = syncOptions(TierSwap::Only);
        o.tierSeam = [](TierSeam point, uint32_t, eco::LoweredUnit *lowered) -> bool {
            if (point == TierSeam::HotBeforeLink && lowered && !lowered->swap.empty())
                lowered->swap.digest += "x";
            return false;
        };
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        CHILD_CHECK(setProbe(e, &noProbe));
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kResult);
        p->finishForExit();
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierPublished == 4 && t.tierSwapArmed == 0 && t.tierSwapRefused == 3 && t.tierSwaps == 0);
        for (const char *f : {"work", "spin", "eco_main"})
            CHILD_CHECK(!e.swapPage()->armed(unitOf(e, f)));
        return 0;
    });
}

/// Checks that objects which name swap symbols they have no right to are refused under `On`.
///
/// The names are added to the list of external names of a good lowering; the objects themselves do not use them. A
/// tier-0 object is refused, with nothing left linked, for the swap word of another unit, a loop entry, or the transfer
/// area when it has no sites. `publishHot` refuses a tier-1 object for a swap word, or for the area when it has no
/// entries, and `spin` is then not armed. An unchanged tier-1 object of `spin` is afterwards published and armed. The
/// program gives the right result before and after the publications.
void testForeignNamesRefused() {
    inChild([] {
        LoadOptions o = swapOptions(TierSwap::On);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t spin = unitOf(e, "spin"), leaf = unitOf(e, "leaf");
        // Checks that a tier-0 object of `u` that also names `extra` is refused. Returns 0 if so.
        auto refused = [&](uint32_t u, const std::string &extra) -> int {
            auto l = lowerCold(e, u, LoopSwap::Sites);
            CHILD_CHECK(!!l);
            l->externalNames.push_back(extra);
            LazyEngine::MutatorParked parked(e);
            llvm::Error err = e.linkAndPublish(u, std::move(*l));
            CHILD_CHECK(!!err);
            const bool noTrace = err.isA<eco::jit::LinkLeftNoTrace>();
            const std::string text = llvm::toString(std::move(err));
            CHILD_CHECK(noTrace && text.find("CGEN_109") != std::string::npos);
            return 0;
        };
        CHILD_CHECK(refused(spin, std::string(eco::kSwapWordPrefix) + "work") == 0);
        CHILD_CHECK(refused(spin, eco::loopEntryName(0, "work")) == 0);
        CHILD_CHECK(refused(leaf, eco::kSwapAreaName) == 0);   // `leaf` has no sites
        CHILD_CHECK(setProbe(e, &noProbe));
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kResult);
        // Publishes a tier-1 object of `spin` on another thread, and returns the error's text, empty for none.
        auto publish = [&](eco::LoweredUnit lowered) {
            std::string text;
            std::thread t([&] {
                if (llvm::Error err = e.publishHot(spin, std::move(lowered))) text = llvm::toString(std::move(err));
            });
            t.join();
            return text;
        };
        auto a = lowerHot(e, spin, LoopSwap::Entries);
        CHILD_CHECK(!!a);
        a->externalNames.push_back(std::string(eco::kSwapWordPrefix) + "spin");
        CHILD_CHECK(publish(std::move(*a)).find("CGEN_109") != std::string::npos);
        auto b = lowerHot(e, spin, LoopSwap::None);
        CHILD_CHECK(!!b);
        b->externalNames.push_back(eco::kSwapAreaName);
        CHILD_CHECK(publish(std::move(*b)).find("CGEN_109") != std::string::npos);
        CHILD_CHECK(!e.swapPage()->armed(spin));
        auto good = lowerHot(e, spin, LoopSwap::Entries);
        CHILD_CHECK(!!good);
        const std::string ok = publish(std::move(*good));
        if (!ok.empty()) {
            std::fprintf(stderr, "publishHot: %s\n", ok.c_str());
            return 1;
        }
        CHILD_CHECK(e.swapPage()->armed(spin));
        CHILD_CHECK(p->entry() == kResult);
        p->finishForExit();
        return 0;
    });
}

// ---- Lazy loop entries ----

using eco::jit::EntryState;

/// Lowers the object that holds only the loop entry `entry`, a loop of unit `u`. Nothing is linked. The module is the
/// one for tier 0, as in `lowerHot`.
llvm::Expected<eco::LoweredUnit> lowerEntry(LazyEngine &e, uint32_t u, const std::string &entry) {
    auto m = e.buildUnitModule(u);
    if (!m) return m.takeError();
    eco::UnitRequest r = eco::hotUnitRequestFor(e.plan(), u, e.request(u).lowering);
    r.loopSwap = LoopSwap::Entry;
    r.loopEntry = entry;
    r.moduleName = "eco-loop-" + entry;
    return eco::lowerUnitModule(**m, r);
}

/// Returns LLVM IR for a module with a function `f`, which sums the numbers below its parameter in one loop, and a
/// declaration of a function `g`, which `f` does not call.
///
/// The header has a phi for the counter and then one for the sum, both `i64`. `variant` changes that: "i32" makes the
/// sum an `i32`, "order" puts its phi first, "order-i32" does both, and "attr" gives `f` the attribute `nounwind`. ""
/// changes nothing.
std::string loopIr(const std::string &variant) {
    const bool i32 = variant == "i32" || variant == "order-i32";
    const std::string acc = i32 ? "i32" : "i64";
    const std::string iPhi = "  %i = phi i64 [0, %entry], [%i2, %body]\n";
    const std::string aPhi = "  %acc = phi " + acc + " [0, %entry], [%acc2, %body]\n";
    const std::string add = i32 ? "  %t = trunc i64 %i to i32\n  %acc2 = add i32 %acc, %t\n"
                                             : "  %acc2 = add i64 %acc, %i\n";
    const std::string ret = i32 ? "  %r = zext i32 %acc to i64\n  ret i64 %r\n" : "  ret i64 %acc\n";
    return "declare void @g()\n"
           "define i64 @f(i64 %n)" + std::string(variant == "attr" ? " nounwind" : "") + " {\n"
           "entry:\n  br label %head\n"
           "head:\n" + (variant.rfind("order", 0) == 0 ? aPhi + iPhi : iPhi + aPhi) +
           "  %c = icmp slt i64 %i, %n\n  br i1 %c, label %body, label %exit\n"
           "body:\n" + add + "  %i2 = add i64 %i, 1\n  br label %head\n"
           "exit:\n" + ret + "}\n";
}

/// Returns the module that `ir` describes, or fails the case if it does not parse. `ctx` must outlive the module.
std::unique_ptr<llvm::Module> parseIr(llvm::LLVMContext &ctx, const std::string &ir) {
    llvm::SMDiagnostic diag;
    std::unique_ptr<llvm::Module> m = llvm::parseAssemblyString(ir, diag, ctx);
    if (!m) TEST_FAIL("test IR does not parse: " + diag.getMessage().str());
    return m;
}

/// Returns the site digest of the one loop of the function `f` in `ir`. Fails the case unless exactly one is admitted.
std::string siteDigestOf(const std::string &ir) {
    llvm::LLVMContext ctx;
    auto m = parseIr(ctx, ir);
    const eco::LoopSwapPlan plan = eco::planLoopSwaps(*m->getFunction("f"));
    TEST_ASSERT(plan.loops.size() == 1);
    return eco::loopSiteDigest(plan, plan.loops[0]);
}

/// Checks what the digest of a single loop depends on, and which sites report one.
///
/// The digest has 16 characters, is the same for the same IR, and is not changed by the attribute `nounwind`. It
/// changes with the type of a live-in. Exchanging the header's two phis changes it if their types differ. If both are
/// `i64` it stays the same, so the digest does not show that the two have changed places.
///
/// Adding lazy sites reports the entry and the digest of the loop, and adding eager sites reports no digest of a single
/// loop.
void testSiteDigests() {
    const std::string base = siteDigestOf(loopIr(""));
    TEST_ASSERT(base.size() == 16 && base == siteDigestOf(loopIr("")));
    TEST_ASSERT(siteDigestOf(loopIr("attr")) == base);
    TEST_ASSERT(siteDigestOf(loopIr("i32")) != base);
    TEST_ASSERT(siteDigestOf(loopIr("order")) == base);
    TEST_ASSERT(siteDigestOf(loopIr("order-i32")) != siteDigestOf(loopIr("i32")));
    llvm::LLVMContext ctx;
    auto m = parseIr(ctx, loopIr(""));
    const eco::LoopSwapFacts facts = eco::addLazyLoopSwapSites(*m, {"f"});
    TEST_ASSERT(facts.entries == std::vector<std::string>{eco::loopEntryName(0, "f")});
    TEST_ASSERT(facts.siteDigests == std::vector<std::string>{base});
    auto m2 = parseIr(ctx, loopIr(""));
    TEST_ASSERT(eco::addLoopSwapSites(*m2, {"f"}).siteDigests.empty());
}

/// Checks that `checkLoopSwapSites` accepts lazy sites as they are made, and refuses them once a call other than the
/// swap call is put into the first block of a site. The function with its sites passes LLVM's verifier.
void testLazySiteNoCall() {
    llvm::LLVMContext ctx;
    auto m = parseIr(ctx, loopIr(""));
    TEST_ASSERT(eco::addLazyLoopSwapSites(*m, {"f"}).entries.size() == 1);
    llvm::Function &f = *m->getFunction("f");
    TEST_ASSERT(!llvm::verifyFunction(f, &llvm::errs()));
    llvm::BasicBlock *cold = nullptr;
    for (llvm::BasicBlock &bb : f)
        if (bb.getName().starts_with("eco.swap.") && !cold) cold = &bb;
    TEST_ASSERT(cold != nullptr);
    TEST_ASSERT(!eco::checkLoopSwapSites(*m, 1, /*lazy=*/true));
    llvm::IRBuilder<> b(cold->getTerminator());
    b.CreateCall(m->getFunction("g"));
    llvm::Error bad = eco::checkLoopSwapSites(*m, 1, /*lazy=*/true);
    TEST_ASSERT(!!bad);
    TEST_ASSERT(llvm::toString(std::move(bad)).find("CGEN_110") != std::string::npos);
}

/// Checks that `addLoopEntry` makes the same function as `addLoopEntries` does for the same loop, compared as printed
/// IR before the backend runs.
///
/// The names of the entries are equal, and the digest of the single entry is its site digest. `f`, which the entry does
/// not call, becomes a hidden declaration. `addLoopEntry` refuses a loop number that `f` does not have, a function that
/// is not a member of the unit, and a name that is not that of a loop entry.
void testEntryCloneMatchesEager() {
    llvm::LLVMContext ctx;
    auto eager = parseIr(ctx, loopIr("")), lazy = parseIr(ctx, loopIr(""));
    const std::string entry = eco::loopEntryName(0, "f");
    const eco::LoopSwapFacts ef = eco::addLoopEntries(*eager, {"f"});
    auto lf = eco::addLoopEntry(*lazy, {"f"}, entry);
    TEST_ASSERT(!!lf);
    TEST_ASSERT(ef.entries == lf->entries && lf->siteDigests.size() == 1 && lf->digest == lf->siteDigests[0]);
    std::string a, b;
    llvm::raw_string_ostream oa(a), ob(b);
    eager->getFunction(entry)->print(oa);
    lazy->getFunction(entry)->print(ob);
    TEST_ASSERT(!a.empty() && a == b);
    const llvm::Function *f = lazy->getFunction("f");
    TEST_ASSERT(f && f->isDeclaration() && f->hasHiddenVisibility());
    for (const std::string &bad : {eco::loopEntryName(3, "f"), eco::loopEntryName(0, "g"), std::string("f")}) {
        auto m = parseIr(ctx, loopIr(""));
        auto r = eco::addLoopEntry(*m, {"f"}, bad);
        TEST_ASSERT(!r);
        TEST_ASSERT(llvm::toString(r.takeError()).find("CGEN_110") != std::string::npos);
    }
}

/// Checks that `lowerUnitModule` refuses the requests that the lazy forms do not allow, with the expected text in the
/// error.
///
/// They are: lazy sites at tier 1; an entry at tier 0; an entry request without a name; a name without the entry form,
/// at either tier; a loop that `work` does not have; and either form in a request without members, which is how a
/// request for the data unit looks.
void testLazyRefusedRequests() {
    inChild([] {
        LoadOptions o = swapOptions(TierSwap::Off);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t work = unitOf(e, "work");
        // Checks that lowering `work` with `r` gives an error whose text contains `rule`. Returns 0 if so.
        auto refused = [&](const eco::UnitRequest &r, const char *rule) -> int {
            auto m = e.buildUnitModule(work);
            CHILD_CHECK(!!m);
            auto l = eco::lowerUnitModule(**m, r);
            CHILD_CHECK(!l);
            const std::string text = llvm::toString(l.takeError());
            if (text.find(rule) == std::string::npos) {
                std::fprintf(stderr, "refusal without '%s': %s\n", rule, text.c_str());
                return 1;
            }
            return 0;
        };
        const std::string entry = eco::loopEntryName(0, "work");
        const eco::UnitRequest cold = e.request(work);
        const eco::UnitRequest hot = eco::hotUnitRequestFor(e.plan(), work, cold.lowering);
        eco::UnitRequest r = hot;
        r.loopSwap = LoopSwap::LazySites;
        CHILD_CHECK(refused(r, "CGEN_110") == 0);
        r = cold;
        r.loopSwap = LoopSwap::Entry;
        r.loopEntry = entry;
        CHILD_CHECK(refused(r, "CGEN_110") == 0);
        r = hot;
        r.loopSwap = LoopSwap::Entry;
        CHILD_CHECK(refused(r, "CGEN_110") == 0);
        r = hot;
        r.loopEntry = entry;
        CHILD_CHECK(refused(r, "CGEN_110") == 0);
        r = cold;
        r.loopEntry = entry;
        CHILD_CHECK(refused(r, "CGEN_110") == 0);
        r = hot;
        r.loopSwap = LoopSwap::Entry;
        r.loopEntry = eco::loopEntryName(7, "work");
        CHILD_CHECK(refused(r, "loop not admitted") == 0);
        for (LoopSwap form : {LoopSwap::LazySites, LoopSwap::Entry}) {
            r = cold;
            r.owned.clear();
            r.loopSwap = form;
            r.loopEntry = form == LoopSwap::Entry ? entry : "";
            CHILD_CHECK(refused(r, "data unit") == 0);
        }
        return 0;
    });
}

/// Checks the objects that the lazy forms give for `work`, `spin` and `main`, four loops in all.
///
/// The object with lazy sites refers, of the names that begin with `__eco_swap`, to exactly the unit's own words, the
/// transfer area, the requests word and the wait word. It defines none of them and no loop entry. Its bodies keep their
/// calling interface, and a second lowering gives the same bytes. Its entries and digest are those of the eager sites,
/// and it has a site digest for each entry.
///
/// The object of each entry defines that entry and no other. It has no bodies, and does not name a body, a unit's
/// counter or swap words, the requests word or the wait word. The entry keeps its function's calling interface, a
/// second lowering gives the same bytes, and the digest is that of its site.
///
/// For `leaf`, which has no loop, asking for lazy sites does not change the object. The tier-1 body of `spin` and the
/// entry of its loop are both recorded as functions that never collect garbage.
void testLazyObjects() {
    inChild([] {
        LoadOptions o = swapOptions(TierSwap::Off);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        int sites = 0;
        for (const char *fn : {"work", "spin", "eco_main"}) {
            const uint32_t u = unitOf(e, fn);
            auto lazy = lowerCold(e, u, LoopSwap::LazySites), lazy2 = lowerCold(e, u, LoopSwap::LazySites);
            auto eager = lowerCold(e, u, LoopSwap::Sites);
            CHILD_CHECK(lazy && lazy2 && eager && lazy->abiStable);
            CHILD_CHECK(lazy->object->getBuffer() == lazy2->object->getBuffer());
            CHILD_CHECK(lazy->swap.entries == eager->swap.entries && lazy->swap.digest == eager->swap.digest);
            CHILD_CHECK(lazy->swap.siteDigests.size() == lazy->swap.entries.size() &&
                        eager->swap.siteDigests.empty());
            std::set<std::string> d, un, swapNames;
            CHILD_CHECK(symbolsOf(lazy->object->getMemBufferRef(), d, un));
            for (const std::string &n : un)
                if (n.rfind("__eco_swap", 0) == 0) swapNames.insert(n);
            CHILD_CHECK((swapNames == std::set<std::string>{std::string(eco::kSwapWordPrefix) + fn,
                                                             eco::kSwapAreaName, eco::kSwapRequestsName,
                                                             eco::kSwapWaitName}));
            CHILD_CHECK(!hasPrefix(d, "__eco_swap") && !hasPrefix(d, eco::kLoopEntryPrefix));
            for (size_t k = 0; k < lazy->swap.entries.size(); ++k, ++sites) {
                const std::string &entry = lazy->swap.entries[k];
                auto one = lowerEntry(e, u, entry), again = lowerEntry(e, u, entry);
                if (!one) {
                    std::fprintf(stderr, "entry %s: %s\n", entry.c_str(), llvm::toString(one.takeError()).c_str());
                    return 1;
                }
                CHILD_CHECK(again && one->abiStable && one->bodies.empty());
                CHILD_CHECK(one->object->getBuffer() == again->object->getBuffer());
                CHILD_CHECK(one->swap.entries == std::vector<std::string>{entry});
                CHILD_CHECK(one->swap.digest == lazy->swap.siteDigests[k]);
                std::set<std::string> ed, eu;
                CHILD_CHECK(symbolsOf(one->object->getMemBufferRef(), ed, eu));
                CHILD_CHECK(ed.count(entry));
                for (const std::string &n : ed)
                    CHILD_CHECK(n == entry || n.rfind(eco::kLoopEntryPrefix, 0) != 0);
                for (const std::set<std::string> *s : {&ed, &eu})
                    CHILD_CHECK(!hasPrefix(*s, eco::kHotBodyPrefix) && !hasPrefix(*s, eco::kLazyBodyPrefix) &&
                                !hasPrefix(*s, eco::kSwapWordPrefix) && !hasPrefix(*s, eco::kUnitCounterPrefix) &&
                                !s->count(eco::kSwapRequestsName) && !s->count(eco::kSwapWaitName));
            }
        }
        CHILD_CHECK(sites == 4);   // `work` 2, `spin` 1, `main` 1
        const uint32_t leaf = unitOf(e, "leaf");
        auto leafPlain = lowerCold(e, leaf, LoopSwap::None), leafLazy = lowerCold(e, leaf, LoopSwap::LazySites);
        CHILD_CHECK(leafPlain && leafLazy && leafLazy->swap.empty());
        CHILD_CHECK(leafPlain->object->getBuffer() == leafLazy->object->getBuffer());
        const uint32_t spin = unitOf(e, "spin");
        auto spinHot = lowerHot(e, spin, LoopSwap::None);
        auto spinEntry = lowerEntry(e, spin, eco::loopEntryName(0, "spin"));
        CHILD_CHECK(spinHot && spinEntry);
        // Returns whether `l` records its function `n` as one that never collects.
        auto stamped = [](const eco::LoweredUnit &l, const std::string &n) {
            const auto &s = l.gcReport.stampedDefs;
            return std::find(s.begin(), s.end(), n) != s.end();
        };
        CHILD_CHECK(stamped(*spinHot, "spin"));
        CHILD_CHECK(stamped(*spinEntry, eco::loopEntryName(0, "spin")));
        return 0;
    });
}

/// Checks `SwapPage` in the lazy layout, `LoopRequestScanner`, and the page that an engine makes.
///
/// The first child makes a page for four units, two of them with loop words. It checks the addresses, that `wantLoop`
/// ignores 0 and `kLoopWordNever`, what `neverLoop` and `armLoop` store, and that `armed` stays false. It writes the
/// words that JIT code would write, to check the count of transfers and the scanner. In this case the scanner does not
/// report the site while its loop word is still 4096, nor when that word has become 0 and the requests word is as at
/// the last scan. It reports the site once the requests word has changed too, and not a second time.
///
/// The second child arms a loop with an address below `kLoopWordLimit` and must not end normally with status 0. That
/// relies on an assertion of `armLoop`, so the case fails in a build without assertions.
///
/// The others, one for each linker, run the fixture under `LazyCheck`. The units of `work` and `leaf`, of one function
/// each, both have room for `kSwapMaxLoops` loops, although `leaf` has none. The data unit has no room for any.
void testLazyPageLayout() {
    inChild([] {
        auto slab = eco::jit::CodeSlab::create(1 << 20);
        CHILD_CHECK(!!slab);
        std::string error;
        auto page = eco::jit::SwapPage::createLazy(**slab, 32, {0, 3, 0, 5}, error);
        CHILD_CHECK(page && page->lazy());
        const uint64_t base = page->areaAddress();
        CHILD_CHECK(page->requestsAddress() == base + 256 && page->waitAddress() == base + 264);
        CHILD_CHECK(page->regionAddress(1) == base + 272 && page->loopWords(1) == 3);
        CHILD_CHECK(page->regionAddress(3) == base + 304 && page->loopWords(3) == 5);
        CHILD_CHECK(page->loopWords(0) == 0 && page->loopWords(2) == 0 && page->loopWords(9) == 0);
        CHILD_CHECK(page->loopWordAddress(3, 4) == base + 304 + 40);
        page->wantLoop(1, 2, 4096);
        CHILD_CHECK(page->loopWord(1, 2) == 4096 && page->loopWord(1, 1) == 0);
        page->wantLoop(1, 1, eco::kLoopWordNever);
        page->wantLoop(1, 1, 0);
        CHILD_CHECK(page->loopWord(1, 1) == 0);
        page->neverLoop(3, 0);
        CHILD_CHECK(page->loopWord(3, 0) == eco::kLoopWordNever);
        page->armLoop(3, 1, 0x7f0000001000ull);
        CHILD_CHECK(page->loopWord(3, 1) == 0x7f0000001000ull && !page->armed(3));
        *reinterpret_cast<uint64_t *>(page->regionAddress(3)) = 2;
        CHILD_CHECK(page->transfers(3) == 2 && page->transfers(1) == 0);
        eco::jit::LoopRequestScanner scanner(*page);
        scanner.add({1, 2, 12});
        CHILD_CHECK(scanner.scan().empty() && scanner.wanted() == 1);   // the word is still 4096
        *reinterpret_cast<uint64_t *>(page->loopWordAddress(1, 2)) = 0;
        CHILD_CHECK(scanner.scan().empty());   // the requests word is unchanged
        *reinterpret_cast<uint64_t *>(page->requestsAddress()) = 1;
        auto seen = scanner.scan();
        CHILD_CHECK(seen.size() == 1 && seen[0].id == 12 && scanner.wanted() == 0 && scanner.scan(true).empty());
        return 0;
    });
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        auto slab = eco::jit::CodeSlab::create(1 << 20);
        std::string error;
        auto page = eco::jit::SwapPage::createLazy(**slab, 32, {4}, error);
        page->armLoop(0, 0, 4096);
        return 0;
    });
    TEST_ASSERT(!(WIFEXITED(r.status) && WEXITSTATUS(r.status) == 0));
    for (eco::jit::JITLinkerKind linker : {eco::jit::JITLinkerKind::RuntimeDyld, eco::jit::JITLinkerKind::JITLink})
        inChild([linker] {
            LoadOptions o = syncOptions(TierSwap::LazyCheck);
            o.engine.linker = linker;
            LOAD_OR_FAIL(p, kFixture, o);
            LazyEngine &e = *p->engine;
            CHILD_CHECK(e.swapPage() && e.swapPage()->lazy());
            const uint32_t work = unitOf(e, "work"), leaf = unitOf(e, "leaf");
            // The page is made before any unit is lowered, when the number of loops is not known.
            CHILD_CHECK(e.swapPage()->loopWords(work) == eco::kSwapMaxLoops &&
                        e.swapPage()->loopWords(leaf) == eco::kSwapMaxLoops &&
                        e.swapPage()->loopWords(e.dataUnitId()) == 0);
            CHILD_CHECK(e.loopSiteId(work, 1) != UINT32_MAX && e.loopSiteId(work, eco::kSwapMaxLoops) == UINT32_MAX);
            CHILD_CHECK(setProbe(e, &noProbe));
            e.markMainStarted();
            CHILD_CHECK(p->entry() == kResult);
            p->finishForExit();
            return 0;
        });
}

/// Checks that tier-0 objects which name swap symbols they have no right to are refused under `Lazy`, with nothing left
/// linked: `spin` for the words of another unit, and `leaf`, which has no sites, for the requests word and the wait
/// word. As in ForeignNamesRefused, only the list of external names is changed. The program then gives the right
/// result.
void testLazyForeignWordRefused() {
    inChild([] {
        LoadOptions o = swapOptions(TierSwap::Lazy);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t spin = unitOf(e, "spin"), leaf = unitOf(e, "leaf");
        CHILD_CHECK(e.request(spin).loopSwap == LoopSwap::LazySites);
        // Checks that a tier-0 object of `u` that also names `extra` is refused with `rule` in the error. Returns 0
        // if so.
        auto refused = [&](uint32_t u, const std::string &extra, const char *rule) -> int {
            auto l = lowerCold(e, u, e.request(u).loopSwap);
            CHILD_CHECK(!!l);
            l->externalNames.push_back(extra);
            LazyEngine::MutatorParked parked(e);
            llvm::Error err = e.linkAndPublish(u, std::move(*l));
            CHILD_CHECK(!!err);
            const bool noTrace = err.isA<eco::jit::LinkLeftNoTrace>();
            const std::string text = llvm::toString(std::move(err));
            CHILD_CHECK(noTrace && text.find(rule) != std::string::npos);
            return 0;
        };
        CHILD_CHECK(refused(spin, std::string(eco::kSwapWordPrefix) + "work", "CGEN_109") == 0);
        CHILD_CHECK(refused(leaf, eco::kSwapRequestsName, "CGEN_110") == 0);
        CHILD_CHECK(refused(leaf, eco::kSwapWaitName, "CGEN_110") == 0);
        CHILD_CHECK(setProbe(e, &noProbe));
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kResult);
        p->finishForExit();
        return 0;
    });
}

/// Checks that in a run under `LazyCheck` no countdown is started and nothing is requested, queued, armed, refused or
/// transferred. The units published and those with sites are counted as under `Check`, and the result is right.
void testLazyCheckNeverWants() {
    inChild([] {
        LoadOptions o = syncOptions(TierSwap::LazyCheck);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        CHILD_CHECK(setProbe(e, &noProbe));
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kResult);
        p->finishForExit();
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierPublished == 2 && t.tierSwapUnits == 2 && t.tierSwapSites == 3 && t.tierEntries == 2);
        CHILD_CHECK(t.tierLoopWanted == 0 && t.tierLoopRequested == 0 && t.tierLoopQueued == 0 &&
                    t.tierSwaps == 0 && t.tierSwapArmed == 0 && t.tierSwapRefused == 0);
        return 0;
    });
}

/// Calls `done`, which returns a `bool`, again and again until it returns true, and returns true then. Returns false if
/// that has not happened after 120 seconds, so that a broken run fails instead of hanging.
template <typename F> bool waitFor(F done) {
    const auto give = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (!done()) {
        if (std::chrono::steady_clock::now() > give) return false;
        std::this_thread::yield();
    }
    return true;
}

/// What LazyTransferMidCall shares with `lazyMidProbe`.
struct LazyMid {
    LazyEngine *engine = nullptr;   ///< Not owned. Set before `main` runs, and valid while it does.
    uint32_t unit = 0;              ///< The unit of `work`.
    std::optional<eco::LoweredUnit> hot;   ///< The tier-1 object of `work`. Empty once the probe has used it.
    /// The address range of the code last published for the unit at tier 1: the tier-1 object, and later the entry.
    std::atomic<uint64_t> lo{0}, hi{0};
    /// `publishAt` and `armAt` are the indices, from 0, of the calls that publish and that wait for the entry.
    /// `inNewest` and `outside` count the calls after `armAt` by whether they return into the range above.
    int calls = 0, publishAt = 7, armAt = 11, inNewest = 0, outside = 0;
    /// The loop words of loops 0 and 1, read at each call after `publishAt` up to `armAt`.
    std::vector<std::pair<uint64_t, uint64_t>> words;
    bool armed = false;   ///< Whether the wait ended before the limit of `waitFor`.
    std::string error;
};
/// The state of LazyTransferMidCall. Each forked child starts with a fresh copy.
LazyMid gLazy;

/// Records the loop words and where the call returns to, as `LazyMid` describes. It publishes the tier-1 object of
/// `work` at call `publishAt`, and at call `armAt` waits until one of the two loop words is armed. A refused or failed
/// entry leaves no mark in the word under `Lazy`, so the wait then runs to its limit.
void lazyMidProbe(int64_t) {
    const uint64_t ret = reinterpret_cast<uint64_t>(__builtin_return_address(0));
    const int n = gLazy.calls++;
    const eco::jit::SwapPage *page = gLazy.engine->swapPage();
    if (n > gLazy.publishAt && n <= gLazy.armAt)
        gLazy.words.push_back({page->loopWord(gLazy.unit, 0), page->loopWord(gLazy.unit, 1)});
    if (n > gLazy.armAt) {
        const uint64_t lo = gLazy.lo.load(std::memory_order_acquire), hi = gLazy.hi.load(std::memory_order_acquire);
        (ret >= lo && ret < hi ? gLazy.inNewest : gLazy.outside) += 1;
    }
    if (n == gLazy.publishAt && gLazy.hot) {
        std::thread t([] {
            if (llvm::Error err = gLazy.engine->publishHot(gLazy.unit, std::move(*gLazy.hot)))
                gLazy.error = llvm::toString(std::move(err));
        });
        t.join();
        gLazy.hot.reset();
    }
    if (n == gLazy.armAt) {
        // Returns whether loop word `k` holds an entry's address, or the value for "no entry will come".
        auto settled = [page](uint32_t k) {
            const uint64_t w = page->loopWord(gLazy.unit, k);
            return w >= eco::kLoopWordLimit || w == eco::kLoopWordNever;
        };
        gLazy.armed = waitFor([&] { return settled(0) || settled(1); });
    }
}

/// Checks, with each linker, that a call of `work` moves to an entry that its own loop has asked for.
///
/// The probe publishes the tier-1 object, which has no entries, at its 8th call (i = 1, j = 2). That starts a countdown
/// from 3 for each loop of `work`. At the next four calls the inner loop's word is 2, 1, 0, 0, because its third back
/// edge, at the end of the last pass of i = 1, makes the request. The outer loop's word is 3, 3, 2, 2. The 12th call
/// waits until the engine has armed the entry, and all later calls come from the entry's code.
///
/// The result is right, `work` has made one transfer, and one request, one lowering and one armed entry are counted.
/// The outer loop never makes a request. A second run gives the right result and adds no transfer. In tier-0 code
/// `work` would transfer at its first inner back edge, since that loop is still armed, so it runs in tier 1.
void testLazyTransferMidCall() {
    for (eco::jit::JITLinkerKind linker : {eco::jit::JITLinkerKind::RuntimeDyld, eco::jit::JITLinkerKind::JITLink})
        inChild([linker] {
            LoadOptions o = swapOptions(TierSwap::Lazy);
            o.engine.linker = linker;
            o.tierLoopRequestAfter = 3;
            o.tierCountScanNs = 1'000'000;   // the monitor looks for requests in each round
            o.publishHooks.push_back([](uint32_t unit, int tier, uint64_t lo, uint64_t hi) {
                if (tier == 1 && unit == gLazy.unit) {
                    gLazy.hi.store(hi, std::memory_order_release);
                    gLazy.lo.store(lo, std::memory_order_release);
                }
            });
            LOAD_OR_FAIL(p, kFixture, o);
            LazyEngine &e = *p->engine;
            const uint32_t work = unitOf(e, "work");
            CHILD_CHECK(e.tierSwap() == TierSwap::Lazy && e.request(work).loopSwap == LoopSwap::LazySites);
            auto hot = lowerHot(e, work, LoopSwap::None);
            CHILD_CHECK(!!hot && hot->swap.empty());
            gLazy.engine = &e;
            gLazy.unit = work;
            gLazy.hot = std::move(*hot);
            CHILD_CHECK(setProbe(e, &lazyMidProbe));
            e.markMainStarted();
            CHILD_CHECK(p->entry() == kResult);
            if (!gLazy.error.empty()) {
                std::fprintf(stderr, "publishHot: %s\n", gLazy.error.c_str());
                return 1;
            }
            CHILD_CHECK(gLazy.calls == kProbeCalls && gLazy.armed);
            const std::vector<uint64_t> inner{2, 1, 0, 0}, outer{3, 3, 2, 2};
            std::vector<uint64_t> w0, w1;
            for (auto [a, b] : gLazy.words) w0.push_back(a), w1.push_back(b);
            const uint32_t k = 1;   // the inner loop
            CHILD_CHECK(w0 == outer && w1 == inner);
            CHILD_CHECK(gLazy.inNewest == kProbeCalls - gLazy.armAt - 1 && gLazy.outside == 0);
            CHILD_CHECK(e.swapPage()->transfers(work) == 1);
            CHILD_CHECK(e.swapPage()->loopWord(work, k) >= eco::kLoopWordLimit);
            CHILD_CHECK(e.swapPage()->loopWord(work, 1 - k) == 2);
            gLazy.calls = 0;
            gLazy.publishAt = gLazy.armAt = -1;
            CHILD_CHECK(p->entry() == kResult);
            CHILD_CHECK(e.swapPage()->transfers(work) == 1);
            p->finishForExit();
            const LazyTotals t = p->lazyTotals();
            CHILD_CHECK(t.tierSwaps == 1 && t.tierLoopWanted == 2 && t.tierLoopRequested == 1 &&
                        t.tierLoopQueued == 1 && t.tierLoopLowered == 1 && t.tierLoopArmed == 1);
            CHILD_CHECK(t.tierSwapArmed == 0 && t.tierSwapRefused == 0);
            return 0;
        });
}

/// What LazyExitCancels shares with `lazyHeldProbe`.
struct LazyHeld {
    LazyEngine *engine = nullptr;   ///< Not owned. Set before `main` runs, and valid while it does.
    uint32_t unit = 0, k = 0;       ///< The unit of `work`, and the number of its inner loop.
    std::optional<eco::LoweredUnit> hot;   ///< The tier-1 object of `work`. Empty once the probe has used it.
    int calls = 0;
    bool held = false;   ///< Whether the entry's job was seen in the state `Lowering`.
    std::string error;
};
/// The state of LazyExitCancels. The forked child starts with a fresh copy.
LazyHeld gHeld;

/// Publishes the tier-1 object of `work` at the first call, and at the sixth waits until the job for the inner loop's
/// entry has started.
void lazyHeldProbe(int64_t) {
    const int n = gHeld.calls++;
    if (n == 0 && gHeld.hot) {
        std::thread t([] {
            if (llvm::Error err = gHeld.engine->publishHot(gHeld.unit, std::move(*gHeld.hot)))
                gHeld.error = llvm::toString(std::move(err));
        });
        t.join();
        gHeld.hot.reset();
    }
    if (n == 5) {
        const uint32_t site = gHeld.engine->loopSiteId(gHeld.unit, gHeld.k);
        gHeld.held = waitFor([site] { return gHeld.engine->loopEntryState(site) == EntryState::Lowering; });
    }
}

/// Checks that `finishForExit` cancels an entry job that is running, and leaves no tier work in flight.
///
/// `tierHoldLower` keeps the job from lowering anything until it is cancelled. The countdown is 5 and starts at the
/// first probe call, so the inner loop of `work` makes its request at its fifth back edge, before the sixth call. The
/// outer loop has only four back edges and makes none. The program gives the right result in tier-0 code; one request
/// is counted as queued and cancelled, and none as lowered or armed.
void testLazyExitCancels() {
    inChild([] {
        LoadOptions o = swapOptions(TierSwap::Lazy);
        o.tierLoopRequestAfter = 5;
        o.tierCountScanNs = 1'000'000;
        o.tierHoldLower = true;
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t work = unitOf(e, "work");
        auto hot = lowerHot(e, work, LoopSwap::None);
        CHILD_CHECK(!!hot);
        gHeld.engine = &e;
        gHeld.unit = work;
        gHeld.k = 1;
        gHeld.hot = std::move(*hot);
        CHILD_CHECK(setProbe(e, &lazyHeldProbe));
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kResult);
        CHILD_CHECK(gHeld.error.empty() && gHeld.held);
        p->finishForExit();
        CHILD_CHECK(eco::jit::UnitScheduler::tierWorkInFlightForTest() == 0);
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierLoopRequested == 1 && t.tierLoopQueued == 1 && t.tierLoopCancelled == 1);
        CHILD_CHECK(t.tierLoopArmed == 0 && t.tierLoopLowered == 0 && t.tierSwaps == 0);
        return 0;
    });
}

/// Runs the fixture under `LazyOnly` with the options of `syncOptions`. The slots keep their tier-0 bodies, and a loop
/// that has made its request waits until it is answered.
///
/// Writes the run's counts to `t`, and the numbers of transfers made in `work`, `spin` and `main` to `transfers`.
/// `seam` is called at the points of `TierSeam`, to change or fail entries. Returns 0, or 1 if the load or a check
/// failed, when the two outputs may not have been written. Call it in a child.
int lazyOnlyRun(LazyTotals &t, uint64_t transfers[3],
                std::function<bool(TierSeam, uint32_t, eco::LoweredUnit *)> seam = nullptr) {
    LoadOptions o = syncOptions(TierSwap::LazyOnly);
    o.tierCountScanNs = 1'000'000;
    o.tierSeam = std::move(seam);
    LOAD_OR_FAIL(p, kFixture, o);
    LazyEngine &e = *p->engine;
    CHILD_CHECK(setProbe(e, &noProbe));
    e.markMainStarted();
    CHILD_CHECK(p->entry() == kResult);
    p->finishForExit();
    t = p->lazyTotals();
    int k = 0;
    for (const char *f : {"work", "spin", "eco_main"})
        transfers[k++] = e.swapPage()->transfers(unitOf(e, f));
    return 0;
}

/// Checks the counts and the result of a run under `LazyOnly`.
///
/// All four units are published at tier 1, and no first call enters tier-1 code through its slot. A countdown, of 1, is
/// started for all four loops, and three make a request at their first back edge: the inner loop of `work`, and those
/// of `spin` and `main`. All three entries are armed, and `work`, `spin` and `main` make one transfer each. The outer
/// loop of `work` makes no request, because the rest of `work` runs in the inner loop's entry. As in OnlyMode, `main`'s
/// tier-1 code has a copy of `spin`, so the later calls do not go through its tier-0 code. The run ends, so each wait
/// was ended too. The total code size of the entries, and the longest time from the queueing of one to its being armed,
/// are not 0.
void testLazyOnlyMode() {
    inChild([] {
        LazyTotals t;
        uint64_t transfers[3];
        if (lazyOnlyRun(t, transfers) != 0) return 1;
        CHILD_CHECK(t.tierPublished == 4 && t.tierEntries == 0 && t.tierFirstCallsTier0 == 0);
        CHILD_CHECK(t.tierLoopWanted == 4 && t.tierLoopRequested == 3 && t.tierLoopQueued == 3);
        CHILD_CHECK(t.tierLoopLowered == 3 && t.tierLoopArmed == 3 && t.tierLoopRefused == 0 &&
                    t.tierLoopFailed == 0);
        CHILD_CHECK(transfers[0] == 1 && transfers[1] == 1 && transfers[2] == 1 && t.tierSwaps == 3);
        CHILD_CHECK(t.tierLoopTextBytes > 0 && t.tierLoopLatencyNsMax > 0);
        const eco::jit::TierTestSnapshot snap = eco::jit::tierTestSnapshot();
        CHILD_CHECK(snap.swap == TierSwap::LazyOnly && snap.loopArmed == 3 && snap.loopNotArmed == 0);
        return 0;
    });
}

/// Checks that an entry whose digest differs from its site's is refused, and that the loop then ends in tier 0.
///
/// The seam changes the digest of every entry. The outer loop of `work` now runs in tier-0 code too, so there are four
/// requests, all lowered and all refused. None is armed, nothing transfers, and the result is right. Each loop makes
/// only one request, although `spin` is called five times.
void testLazyPlansDiffer() {
    inChild([] {
        LazyTotals t;
        uint64_t transfers[3];
        if (lazyOnlyRun(t, transfers, [](TierSeam point, uint32_t, eco::LoweredUnit *lowered) {
                if (point == TierSeam::EntryBeforeLink && lowered) lowered->swap.digest += "x";
                return false;
            }) != 0)
            return 1;
        CHILD_CHECK(t.tierLoopRequested == 4 && t.tierLoopLowered == 4 && t.tierLoopRefused == 4 &&
                    t.tierLoopArmed == 0 && t.tierSwaps == 0);
        CHILD_CHECK(eco::jit::tierTestSnapshot().loopNotArmed == 4);
        return 0;
    });
}

/// Checks that a loop whose entry cannot be lowered ends in tier 0.
///
/// The seam fails every entry after it is lowered. There are four requests, as in LazyPlansDiffer, and all four are
/// counted as failed and none as lowered or armed. All four units are still published, nothing transfers, and the
/// result is right.
void testLazyEntryFails() {
    inChild([] {
        LazyTotals t;
        uint64_t transfers[3];
        if (lazyOnlyRun(t, transfers, [](TierSeam point, uint32_t, eco::LoweredUnit *) {
                return point == TierSeam::EntryLowered;
            }) != 0)
            return 1;
        CHILD_CHECK(t.tierPublished == 4 && t.tierLoopRequested == 4 && t.tierLoopFailed == 4 &&
                    t.tierLoopLowered == 0 && t.tierLoopArmed == 0 && t.tierSwaps == 0);
        return 0;
    });
}

#endif

} // namespace

void registerJitSwapTests(Testing::TestSuite &suite) {
#if defined(__linux__) && defined(__x86_64__)
    suite.add(Testing::TestCase("JitSwap/ObjectsAndFacts", testObjectsAndFacts));
    suite.add(Testing::TestCase("JitSwap/TransferMidCall", testTransferMidCall));
    suite.add(Testing::TestCase("JitSwap/OnlyMode", testOnlyMode));
    suite.add(Testing::TestCase("JitSwap/PlansDiffer", testPlansDiffer));
    suite.add(Testing::TestCase("JitSwap/ForeignNamesRefused", testForeignNamesRefused));
    suite.add(Testing::TestCase("JitSwap/SiteDigests", testSiteDigests));
    suite.add(Testing::TestCase("JitSwap/LazySiteNoCall", testLazySiteNoCall));
    suite.add(Testing::TestCase("JitSwap/EntryCloneMatchesEager", testEntryCloneMatchesEager));
    suite.add(Testing::TestCase("JitSwap/LazyRefusedRequests", testLazyRefusedRequests));
    suite.add(Testing::TestCase("JitSwap/LazyObjects", testLazyObjects));
    suite.add(Testing::TestCase("JitSwap/LazyPageLayout", testLazyPageLayout));
    suite.add(Testing::TestCase("JitSwap/LazyForeignWordRefused", testLazyForeignWordRefused));
    suite.add(Testing::TestCase("JitSwap/LazyCheckNeverWants", testLazyCheckNeverWants));
    suite.add(Testing::TestCase("JitSwap/LazyTransferMidCall", testLazyTransferMidCall));
    suite.add(Testing::TestCase("JitSwap/LazyExitCancels", testLazyExitCancels));
    suite.add(Testing::TestCase("JitSwap/LazyOnlyMode", testLazyOnlyMode));
    suite.add(Testing::TestCase("JitSwap/LazyPlansDiffer", testLazyPlansDiffer));
    suite.add(Testing::TestCase("JitSwap/LazyEntryFails", testLazyEntryFails));
#else
    (void)suite;
#endif
}
