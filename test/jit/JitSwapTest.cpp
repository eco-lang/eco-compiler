// Hot loop swapping (plans/eco-run-tiering-08x5-loop-swapping.md, CGEN_109, HEAP_107): JitSwap/*.
// An experiment behind a test host's switch: no shipped host selects it. The cases cover the two
// forms of a request (swap sites in a tier-0 object, loop entries in a tier-1 object, their keys,
// facts and refusals), and the engine end to end: a transfer in the middle of a call, the `only`
// mode in which tier-1 code is reached through transfers alone, a unit whose two plans differ, and
// the rule that a unit names only its own swap word. Every case that loads a program runs in a
// forked child, since an engine reserves process-wide state.
//
// No case asserts how long anything took, and none waits: a tier-1 object is published either
// inside a first call's pause (sync mode) or by the test itself at a fixed iteration.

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

#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if defined(__linux__) && defined(__x86_64__)   // tiering is Linux x86-64 only

using eco::LoopSwap;
using eco::jit::LazyEngine;
using eco::jit::LazyTotals;
using eco::jit::LoadOptions;
using eco::jit::TierDetect;
using eco::jit::TierPolicy;
using eco::jit::TierSeam;
using eco::jit::TierSwap;

void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

// The fixture, one function per unit. `work(n, k)` has two nested loops: the inner one calls the
// probe with j and adds (i + k) * j, where i + k is computed in the outer loop (a live-in of the
// inner loop that is neither a phi nor an argument). `spin(n)` is one loop without a call. main
// returns work(4, 5) + spin(100) five times over = 260 + 5 * 4950.
constexpr int64_t kWork = 260;
constexpr int64_t kResult = kWork + 5 * 4950;
constexpr int kProbeCalls = 20;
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

// Tiering on at -O0 with swap mode `swap`, one function per unit, no speculation. The detector
// counts with the largest threshold, so nothing tiers unless the case forces it or publishes a
// tier-1 object itself.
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

// The same with every unit tiered inside its first call's pause (forced, sync).
LoadOptions syncOptions(TierSwap swap) {
    LoadOptions o = swapOptions(swap);
    o.tierHotNs = 0;
    o.tierSync = true;
    return o;
}

llvm::Expected<eco::jit::LinkedProgram> load(const std::string &text, const LoadOptions &o) {
    return eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(text, "swap"), o);
}

#define LOAD_OR_FAIL(p, text, o)                                                       \
    auto p = load(text, o);                                                            \
    if (!p) {                                                                          \
        std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());     \
        return 1;                                                                      \
    }

uint32_t unitOf(const LazyEngine &e, const std::string &name) {
    return e.plan().index.functions[e.plan().index.byName.lookup(name)].unit;
}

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

// Lowers unit `u` at tier 0 with the engine's request and swap form `swap`.
llvm::Expected<eco::LoweredUnit> lowerCold(LazyEngine &e, uint32_t u, LoopSwap swap) {
    auto m = e.buildUnitModule(u);
    if (!m) return m.takeError();
    eco::UnitRequest r = e.request(u);
    r.loopSwap = swap;
    return eco::lowerUnitModule(**m, r);
}

// Lowers unit `u` at tier 1 with swap form `swap`.
llvm::Expected<eco::LoweredUnit> lowerHot(LazyEngine &e, uint32_t u, LoopSwap swap) {
    auto m = e.buildUnitModule(u);
    if (!m) return m.takeError();
    eco::UnitRequest r = eco::hotUnitRequestFor(e.plan(), u, e.request(u).lowering);
    r.loopSwap = swap;
    return eco::lowerUnitModule(**m, r);
}

std::string keyLines(const eco::UnitRequest &r) {
    std::string out;
    eco::jit::appendUnitRequestKey(r, out);
    return out;
}

bool hasPrefix(const std::set<std::string> &names, const char *prefix) {
    for (const std::string &n : names)
        if (n.rfind(prefix, 0) == 0) return true;
    return false;
}

void noProbe(int64_t) {}

bool setProbe(LazyEngine &e, void (*probe)(int64_t)) {
    auto globals = e.jit().lookupAll({"probe_ptr"});
    if (!globals) {
        llvm::consumeError(globals.takeError());
        return false;
    }
    *reinterpret_cast<void (**)(int64_t)>((*globals)[0]) = probe;
    return true;
}

// ObjectsAndFacts: the two forms of one unit. The tier-0 object with sites leaves its unit's swap
// word and the transfer area undefined and defines no entry; the tier-1 object with entries
// defines one entry per admitted loop and leaves only the area undefined; the two report the
// same swap facts; each lowering is deterministic; and with the mode off the engine's request
// has no swap form, its objects name nothing of it, and its key has no line for it.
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
        // The facts: two loops, the same in both tiers; none without a swap form.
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
        // A unit without a loop: a request for sites changes nothing in its object.
        auto leafPlain = lowerCold(e, leaf, LoopSwap::None), leafSites = lowerCold(e, leaf, LoopSwap::Sites);
        CHILD_CHECK(leafPlain && leafSites && leafSites->swap.empty());
        CHILD_CHECK(leafPlain->object->getBuffer() == leafSites->object->getBuffer());
        // The key line: present exactly with a swap form, one value per form.
        eco::UnitRequest r = e.request(work);
        const std::string none = keyLines(r);
        r.loopSwap = LoopSwap::Sites;
        const std::string ks = keyLines(r);
        r.loopSwap = LoopSwap::Entries;
        const std::string ke = keyLines(r);
        CHILD_CHECK(none.find("loopSwap") == std::string::npos);
        CHILD_CHECK(ks.find("loopSwap=sites\n") != std::string::npos &&
                    ke.find("loopSwap=entries\n") != std::string::npos && ks != ke);
        // The refusals: sites belong to tier 0, entries to tier 1.
        for (bool hotRequest : {true, false}) {
            auto bad = hotRequest ? lowerHot(e, work, LoopSwap::Sites) : lowerCold(e, work, LoopSwap::Entries);
            CHILD_CHECK(!bad);
            CHILD_CHECK(llvm::toString(bad.takeError()).find("CGEN_109") != std::string::npos);
        }
        // The engine with the mode off runs the program and counts nothing of it.
        CHILD_CHECK(setProbe(e, &noProbe));
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kResult);
        p->finishForExit();
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierSwapSites == 0 && t.tierSwapUnits == 0 && t.tierSwapArmed == 0 && t.tierSwaps == 0);
        return 0;
    });
}

// TransferMidCall: the probe, called from work's inner loop, publishes work's tier-1 object on
// its 8th call (i = 1, j = 2). The call of work that is running then moves into tier-1 code at
// the next back edge: every later probe call returns into the tier-1 object, there is exactly
// one transfer, and the result is the same. The slots also lead to tier-1 code afterwards.
struct MidCall {
    LazyEngine *engine = nullptr;
    uint32_t unit = 0;
    std::optional<eco::LoweredUnit> hot;
    std::atomic<uint64_t> hotLo{0}, hotHi{0};
    int calls = 0, tier0After = 0, tier1Before = 0, tier1After = 0;
    int publishAt = 7;
    std::string error;
};
MidCall gMid;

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
        // `publishHot` runs on a thread that is not the mutator.
        std::thread t([] {
            if (llvm::Error err = gMid.engine->publishHot(gMid.unit, std::move(*gMid.hot)))
                gMid.error = llvm::toString(std::move(err));
        });
        t.join();
        gMid.hot.reset();
    }
}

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
            CHILD_CHECK(gMid.tier1Before == 0);                              // tier-0 code until then
            CHILD_CHECK(gMid.tier0After == 0);                               // and none after
            CHILD_CHECK(gMid.tier1After == kProbeCalls - gMid.publishAt - 1);
            CHILD_CHECK(e.swapPage()->armed(work) && e.swapPage()->transfers(work) == 1);
            // Again, through the redirected slot: no transfer, tier-1 code from the start.
            gMid.calls = 0;
            gMid.publishAt = -1;
            gMid.tier1After = gMid.tier0After = 0;
            CHILD_CHECK(p->entry() == kResult);
            CHILD_CHECK(gMid.tier1After == kProbeCalls && gMid.tier0After == 0);
            CHILD_CHECK(e.swapPage()->transfers(work) == 1);
            p->finishForExit();
            const LazyTotals t = p->lazyTotals();
            CHILD_CHECK(t.tierSwaps == 1 && t.tierSwapArmed == 1 && t.tierSwapRefused == 0);
            CHILD_CHECK(t.tierSwapUnits == 3 && t.tierSwapSites == 4);   // work 2, spin 1, main 1
            const eco::jit::TierTestSnapshot snap = eco::jit::tierTestSnapshot();
            CHILD_CHECK(snap.swap == TierSwap::On && snap.swaps == 1 && snap.swapArmed == 1);
            return 0;
        });
}

// OnlyMode: forced and in sync, with the slots never redirected, tier-1 code is reached through
// transfers and through nothing else. A call of a function with a loop transfers once, at its
// first back edge: work, spin's first call, and then main, whose tier-1 code has its own copies
// of spin and leaf (CGEN_107's imports), so spin's four later calls never leave it. Three
// transfers, and the result is the same.
// Under `check` the same run has sites and no entries: nothing is armed and nothing transfers.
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
                // main and work (main's tier-1 code never calls spin or leaf).
                CHILD_CHECK(t.tierPublished == 2 && t.tierSwapUnits == 2 && t.tierSwapSites == 3);
                CHILD_CHECK(t.tierSwapArmed == 0 && t.tierSwaps == 0 && t.tierEntries == 2);
            } else {
                // Armed, and every first call already enters tier-1 code: nothing to transfer.
                CHILD_CHECK(t.tierPublished == 2 && t.tierSwapArmed == 2 && t.tierSwapRefused == 0);
                CHILD_CHECK(t.tierSwaps == 0 && t.tierEntries == 2);
            }
            return 0;
        });
}

// PlansDiffer: a tier-1 object whose swap facts are not those of its unit's tier-0 object is
// published as any tier-1 object, and its unit is never armed (HEAP_107).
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

// ForeignNamesRefused: a tier-0 object that names a swap word other than its own unit's, or a
// loop entry, fails its link with no trace; `publishHot` refuses a tier-1 object that names a
// swap word, or the transfer area without having entries. The program then runs as usual.
void testForeignNamesRefused() {
    inChild([] {
        LoadOptions o = swapOptions(TierSwap::On);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t spin = unitOf(e, "spin"), leaf = unitOf(e, "leaf");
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
        CHILD_CHECK(refused(leaf, eco::kSwapAreaName) == 0);   // no sites of its own
        CHILD_CHECK(setProbe(e, &noProbe));
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kResult);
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
        // The unaltered lowering is published and armed.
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

// ---- Lazy loop entries (plans/eco-run-tiering-11-lazy-loop-entries.md, CGEN_110, HEAP_108) ----

using eco::jit::EntryState;

// Lowers unit `u`'s entry object of `entry` (`LoopSwap::Entry`).
llvm::Expected<eco::LoweredUnit> lowerEntry(LazyEngine &e, uint32_t u, const std::string &entry) {
    auto m = e.buildUnitModule(u);
    if (!m) return m.takeError();
    eco::UnitRequest r = eco::hotUnitRequestFor(e.plan(), u, e.request(u).lowering);
    r.loopSwap = LoopSwap::Entry;
    r.loopEntry = entry;
    r.moduleName = "eco-loop-" + entry;
    return eco::lowerUnitModule(**m, r);
}

// A function `f` with one loop (two header phis) in LLVM IR. `variant`: "i32" makes the
// accumulator an i32 (a live-in's type), "order" swaps the header's phis (the live-ins' order),
// "order-i32" both, "attr" adds a function attribute (no part of the plan text).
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

std::unique_ptr<llvm::Module> parseIr(llvm::LLVMContext &ctx, const std::string &ir) {
    llvm::SMDiagnostic diag;
    std::unique_ptr<llvm::Module> m = llvm::parseAssemblyString(ir, diag, ctx);
    if (!m) TEST_FAIL("test IR does not parse: " + diag.getMessage().str());
    return m;
}

// The site digest of `f`'s one admitted loop in `ir`.
std::string siteDigestOf(const std::string &ir) {
    llvm::LLVMContext ctx;
    auto m = parseIr(ctx, ir);
    const eco::LoopSwapPlan plan = eco::planLoopSwaps(*m->getFunction("f"));
    TEST_ASSERT(plan.loops.size() == 1);
    return eco::loopSiteDigest(plan, plan.loops[0]);
}

// SiteDigests: a site digest is deterministic, ignores attributes, and changes with a
// live-in's type or order; the lazy sites' facts carry one per admitted loop, the eager sites'
// none.
void testSiteDigests() {
    const std::string base = siteDigestOf(loopIr(""));
    TEST_ASSERT(base.size() == 16 && base == siteDigestOf(loopIr("")));
    TEST_ASSERT(siteDigestOf(loopIr("attr")) == base);
    TEST_ASSERT(siteDigestOf(loopIr("i32")) != base);
    // The order of two live-ins of one type is no change of the entry's ABI; of two types it is.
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

// LazySiteNoCall: after the lazy sites the function verifies and no `eco.swap.*` block has a
// call; `checkLoopSwapSites(..., lazy)` accepts that and refuses a call put into one.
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

// EntryCloneMatchesEager: the entry function `addLoopEntry` makes is, before the backend, the
// eager clone of the same loop; the isolation leaves `f` (the entry calls nothing) a hidden
// declaration. A name that is not an admitted loop of a member is refused.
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

// LazyRefusedRequests: each request the lazy forms do not allow is refused before anything is
// lowered.
void testLazyRefusedRequests() {
    inChild([] {
        LoadOptions o = swapOptions(TierSwap::Off);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t work = unitOf(e, "work");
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
        r.loopSwap = LoopSwap::LazySites;   // lazy sites are tier 0's
        CHILD_CHECK(refused(r, "CGEN_110") == 0);
        r = cold;
        r.loopSwap = LoopSwap::Entry;       // an entry is tier 1's
        r.loopEntry = entry;
        CHILD_CHECK(refused(r, "CGEN_110") == 0);
        r = hot;
        r.loopSwap = LoopSwap::Entry;       // an entry request names its entry
        CHILD_CHECK(refused(r, "CGEN_110") == 0);
        r = hot;
        r.loopEntry = entry;                // a name without the form
        CHILD_CHECK(refused(r, "CGEN_110") == 0);
        r = cold;
        r.loopEntry = entry;
        CHILD_CHECK(refused(r, "CGEN_110") == 0);
        r = hot;
        r.loopSwap = LoopSwap::Entry;
        r.loopEntry = eco::loopEntryName(7, "work");   // not an admitted loop
        CHILD_CHECK(refused(r, "loop not admitted") == 0);
        for (LoopSwap form : {LoopSwap::LazySites, LoopSwap::Entry}) {   // the data unit has neither
            r = cold;
            r.owned.clear();
            r.loopSwap = form;
            r.loopEntry = form == LoopSwap::Entry ? entry : "";
            CHILD_CHECK(refused(r, "data unit") == 0);
        }
        return 0;
    });
}

// LazyObjects: the tier-0 object with lazy sites names, of the swap names, exactly its unit's
// region, the area, the requests and the wait words, defines none of them and no entry, is
// abiStable, deterministic, and has the eager sites' entries and digest plus one site digest per
// site. Each entry object (EntryObjectAlone) defines its entry and no other, names no body,
// counter or swap word, is abiStable and deterministic, and its digest is its site's
// (EntryDigestEqualsSite). A unit without a loop gets the same object as without the form
// (LazySitesOnlyWhenAsked). spin calls nothing: its entry is stamped gc-leaf as its tier-1
// body is (EntryStampedLeaf).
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
        CHILD_CHECK(sites == 4);   // work 2, spin 1, main 1
        const uint32_t leaf = unitOf(e, "leaf");
        auto leafPlain = lowerCold(e, leaf, LoopSwap::None), leafLazy = lowerCold(e, leaf, LoopSwap::LazySites);
        CHILD_CHECK(leafPlain && leafLazy && leafLazy->swap.empty());
        CHILD_CHECK(leafPlain->object->getBuffer() == leafLazy->object->getBuffer());
        const uint32_t spin = unitOf(e, "spin");
        auto spinHot = lowerHot(e, spin, LoopSwap::None);
        auto spinEntry = lowerEntry(e, spin, eco::loopEntryName(0, "spin"));
        CHILD_CHECK(spinHot && spinEntry);
        auto stamped = [](const eco::LoweredUnit &l, const std::string &n) {
            const auto &s = l.gcReport.stampedDefs;
            return std::find(s.begin(), s.end(), n) != s.end();
        };
        CHILD_CHECK(stamped(*spinHot, "spin"));
        CHILD_CHECK(stamped(*spinEntry, eco::loopEntryName(0, "spin")));
        return 0;
    });
}

// LazyPageLayout: the lazy layout's offsets, the loop word's stores and their guards, the
// scanner; armLoop with an address among the word's states asserts; and an engine in a lazy
// mode makes the lazy page with one region per sited unit, then runs the program with both
// linkers.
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
        page->wantLoop(1, 1, eco::kLoopWordNever);   // not a countdown: nothing
        page->wantLoop(1, 1, 0);
        CHILD_CHECK(page->loopWord(1, 1) == 0);
        page->neverLoop(3, 0);
        CHILD_CHECK(page->loopWord(3, 0) == eco::kLoopWordNever);
        page->armLoop(3, 1, 0x7f0000001000ull);
        CHILD_CHECK(page->loopWord(3, 1) == 0x7f0000001000ull && !page->armed(3));
        *reinterpret_cast<uint64_t *>(page->regionAddress(3)) = 2;   // as JIT code counts transfers
        CHILD_CHECK(page->transfers(3) == 2 && page->transfers(1) == 0);
        eco::jit::LoopRequestScanner scanner(*page);
        scanner.add({1, 2, 12});
        CHILD_CHECK(scanner.scan().empty() && scanner.wanted() == 1);   // still counting down
        *reinterpret_cast<uint64_t *>(page->loopWordAddress(1, 2)) = 0;
        CHILD_CHECK(scanner.scan().empty());                            // the requests word is unchanged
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
            // Every code unit is sited (its loops are found when it is lowered); the data unit is not.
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

// LazyForeignWordRefused: a lazy-sited tier-0 object that names another unit's region, and a
// unit without sites that names the requests or the wait word, fail their link with no trace.
void testLazyForeignWordRefused() {
    inChild([] {
        LoadOptions o = swapOptions(TierSwap::Lazy);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t spin = unitOf(e, "spin"), leaf = unitOf(e, "leaf");
        CHILD_CHECK(e.request(spin).loopSwap == LoopSwap::LazySites);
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

// LazyCheckNeverWants: under `lazy-check` the run has lazy sites and nothing is ever wanted,
// requested or transferred; the tier-1 objects are published as under `check`.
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

// Waits for `done` with no time assertion; a fail-safe ends a broken run instead of hanging it.
template <typename F> bool waitFor(F done) {
    const auto give = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (!done()) {
        if (std::chrono::steady_clock::now() > give) return false;
        std::this_thread::yield();
    }
    return true;
}

// LazyTransferMidCall: the probe, called from work's inner loop, publishes work's tier-1 object
// on its 8th call (i = 1, j = 2), which wants work's two loop words with the countdown 3. The
// inner word reads 2, 1, 0, 0 at the next four calls (the third inner back edge requests: the
// last of i = 1, taken before the exit test); the outer word 3, 3, 2, 2. At the 12th call the
// probe waits until
// the monitor has seen the request and the scheduler has lowered and armed the entry; the next
// back edge transfers, and every later probe call returns into the entry's code. A second call
// of work enters tier-1 code through its slot.
struct LazyMid {
    LazyEngine *engine = nullptr;
    uint32_t unit = 0;
    std::optional<eco::LoweredUnit> hot;
    std::atomic<uint64_t> lo{0}, hi{0};   // the newest tier-1 publication's code
    int calls = 0, publishAt = 7, armAt = 11, inNewest = 0, outside = 0;
    std::vector<std::pair<uint64_t, uint64_t>> words;
    bool armed = false;
    std::string error;
};
LazyMid gLazy;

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
        auto settled = [page](uint32_t k) {
            const uint64_t w = page->loopWord(gLazy.unit, k);
            return w >= eco::kLoopWordLimit || w == eco::kLoopWordNever;
        };
        gLazy.armed = waitFor([&] { return settled(0) || settled(1); });
    }
}

void testLazyTransferMidCall() {
    for (eco::jit::JITLinkerKind linker : {eco::jit::JITLinkerKind::RuntimeDyld, eco::jit::JITLinkerKind::JITLink})
        inChild([linker] {
            LoadOptions o = swapOptions(TierSwap::Lazy);
            o.engine.linker = linker;
            o.tierLoopRequestAfter = 3;
            o.tierCountScanNs = 1'000'000;   // the monitor's rounds, which scan for requests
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
            const uint32_t k = 1;   // the inner loop is loop 1 (planLoopSwaps' order)
            CHILD_CHECK(w0 == outer && w1 == inner);
            CHILD_CHECK(gLazy.inNewest == kProbeCalls - gLazy.armAt - 1 && gLazy.outside == 0);
            CHILD_CHECK(e.swapPage()->transfers(work) == 1);
            CHILD_CHECK(e.swapPage()->loopWord(work, k) >= eco::kLoopWordLimit);
            CHILD_CHECK(e.swapPage()->loopWord(work, 1 - k) == 2);   // never requested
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

// LazyExitCancels: an entry job held in flight (the test latch) is cancelled by finishForExit,
// which waits for it. The probe publishes work's tier-1 object at its first call (countdown 5),
// so the inner loop's fifth back edge requests (the outer word, with four back edges, never
// does), and at its sixth call waits until the entry job is on a tier thread.
struct LazyHeld {
    LazyEngine *engine = nullptr;
    uint32_t unit = 0, k = 0;   // k: the inner loop's number
    std::optional<eco::LoweredUnit> hot;
    int calls = 0;
    bool held = false;
    std::string error;
};
LazyHeld gHeld;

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
        gHeld.k = 1;   // the inner loop (LazyTransferMidCall checks the number)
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

// The lazy-only runs: forced and in sync, the slots never redirected, every requesting back edge
// waiting until its entry is armed, refused or failed. `seam` alters entries.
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

// LazyOnlyMode: main, work and spin tier in their first calls' pauses, their loop words wanted
// with the countdown 1. work's inner loop requests at its first back edge, waits, and the rest
// of work runs in that entry (its outer word is never reached at tier 0). spin's first call
// requests; then main's loop. main's entry has its own copy of spin (CGEN_107's imports of a
// leaf), so spin's four later calls never leave it. Three entries, three transfers, as eager
// `only`. LazyWaitReleased: the run ends, so every wait was released.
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

// LazyPlansDiffer: an entry whose facts are not its tier-0 site's is refused: nothing linked,
// the wait ends with `never`, the loop finishes in tier 0 and is never requested again. work's
// outer loop, reached at tier 0 now, requests too: four requests, four refusals.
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

// LazyEntryFails: an entry whose lowering fails ends Failed, its unit stays published, its wait
// ends, and it is never requested again (four requests, as in LazyPlansDiffer).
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
