// Unit entry counters and the counting hot detector (plans/eco-run-tiering-06x5-counting-detector.md,
// CGEN_108): JitCount/*. An experiment beside the sampler: no shipped host selects it. The cases
// cover the counting form of a tier-0 request (the object, its key and its refusals), the counter
// page, the count source, and the engine end to end (exact counts, a tier-up by count, the rule
// that a unit names only its own counter). Every case that loads a program runs in a forked child,
// since an engine reserves process-wide state.
//
// No case asserts how long anything took: a wait is for a state and is bounded by an amount of
// work (a number of calls).

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/jit/CodeSlab.h"
#include "../../runtime/src/jit/EcoJIT.h"
#include "../../runtime/src/jit/EcoLazyEngine.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/jit/EcoTiering.h"
#include "../../runtime/src/jit/EcoUnitCounters.h"
#include "../../runtime/src/jit/EcoUnitLoweringKey.h"

#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

// Fails the child's scenario (which returns its exit status) with the condition's text.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if defined(__linux__) && defined(__x86_64__)   // tiering, and so counting, is Linux x86-64 only

using namespace std::chrono_literals;
using eco::UnitCounting;
using eco::jit::CounterPage;
using eco::jit::CountSource;
using eco::jit::EitherSource;
using eco::jit::HotLog;
using eco::jit::HotMonitor;
using eco::jit::HotSampler;
using eco::jit::HotSource;
using eco::jit::HotVerdict;
using eco::jit::LazyEngine;
using eco::jit::LazyTotals;
using eco::jit::LoadOptions;
using eco::jit::TierDetect;
using eco::jit::TierPolicy;
using eco::jit::TierState;

void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

// The fixture. With one function per unit (ECO_JIT_UNIT_MAX_OPS=0): `leaf` is entered 1,000 times,
// `spin` 5 times and its loop latch runs 100 times per call, `even` and `odd` call each other
// (`even` is entered 6 times and `odd` 5), `vsum` has a vector parameter (its unit is
// pinned, so it never counts) and main is entered once. main returns 1000 + 5 * 4950 + 1 + 42.
constexpr int64_t kFixtureResult = 1000 + 5 * 4950 + 1 + 42;
const char *kFixture = R"mlir(
module {
  llvm.func @leaf(%x: i64) -> i64 {
    %o = llvm.mlir.constant(1 : i64) : i64
    %r = llvm.add %x, %o : i64
    llvm.return %r : i64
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
  llvm.func @even(%n: i64) -> i64 {
    %z = llvm.mlir.constant(0 : i64) : i64
    %o = llvm.mlir.constant(1 : i64) : i64
    %c = llvm.icmp "eq" %n, %z : i64
    llvm.cond_br %c, ^yes, ^no
  ^yes:
    llvm.return %o : i64
  ^no:
    %m = llvm.sub %n, %o : i64
    %r = llvm.call @odd(%m) : (i64) -> i64
    llvm.return %r : i64
  }
  llvm.func @odd(%n: i64) -> i64 {
    %z = llvm.mlir.constant(0 : i64) : i64
    %o = llvm.mlir.constant(1 : i64) : i64
    %c = llvm.icmp "eq" %n, %z : i64
    llvm.cond_br %c, ^yes, ^no
  ^yes:
    llvm.return %z : i64
  ^no:
    %m = llvm.sub %n, %o : i64
    %r = llvm.call @even(%m) : (i64) -> i64
    llvm.return %r : i64
  }
  llvm.func @vsum(%v: vector<4xi32>) -> i32 {
    %z = llvm.mlir.constant(0 : i64) : i64
    %o = llvm.mlir.constant(1 : i64) : i64
    %a = llvm.extractelement %v[%z : i64] : vector<4xi32>
    %b = llvm.extractelement %v[%o : i64] : vector<4xi32>
    %r = llvm.add %a, %b : i32
    llvm.return %r : i32
  }
  llvm.func @main() -> i64 {
    %z = llvm.mlir.constant(0 : i64) : i64
    %o = llvm.mlir.constant(1 : i64) : i64
    %k = llvm.mlir.constant(1000 : i64) : i64
    %five = llvm.mlir.constant(5 : i64) : i64
    %hundred = llvm.mlir.constant(100 : i64) : i64
    %ten = llvm.mlir.constant(10 : i64) : i64
    llvm.br ^lhead(%z : i64)
  ^lhead(%i: i64):
    %lc = llvm.icmp "slt" %i, %k : i64
    llvm.cond_br %lc, ^lbody, ^shead(%z, %i : i64, i64)
  ^lbody:
    %i2 = llvm.call @leaf(%i) : (i64) -> i64
    llvm.br ^lhead(%i2 : i64)
  ^shead(%j: i64, %acc: i64):
    %sc = llvm.icmp "slt" %j, %five : i64
    llvm.cond_br %sc, ^sbody, ^rest
  ^sbody:
    %s = llvm.call @spin(%hundred) : (i64) -> i64
    %acc2 = llvm.add %acc, %s : i64
    %j2 = llvm.add %j, %o : i64
    llvm.br ^shead(%j2, %acc2 : i64, i64)
  ^rest:
    %e = llvm.call @even(%ten) : (i64) -> i64
    %acc3 = llvm.add %acc, %e : i64
    %v = llvm.mlir.constant(dense<[20, 22, 1, 1]> : vector<4xi32>) : vector<4xi32>
    %vs = llvm.call @vsum(%v) : (vector<4xi32>) -> i32
    %vs64 = llvm.sext %vs : i32 to i64
    %acc4 = llvm.add %acc3, %vs64 : i64
    llvm.return %acc4 : i64
  }
}
)mlir";

// A unit of three bodies under the default unit size: main calls `a` three times on every path
// and `a` calls `b`, so the plan puts all three in main's unit, entered 1 + 3 + 3 times.
const char *kPairFixture = R"mlir(
module {
  llvm.func @b(%x: i64) -> i64 {
    %o = llvm.mlir.constant(1 : i64) : i64
    %r = llvm.add %x, %o : i64
    llvm.return %r : i64
  }
  llvm.func @a(%x: i64) -> i64 {
    %r = llvm.call @b(%x) : (i64) -> i64
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %z = llvm.mlir.constant(0 : i64) : i64
    %r1 = llvm.call @a(%z) : (i64) -> i64
    %r2 = llvm.call @a(%r1) : (i64) -> i64
    %r3 = llvm.call @a(%r2) : (i64) -> i64
    llvm.return %r3 : i64
  }
}
)mlir";

// The program of TierUpByCount: main calls `f` until `f`'s probe was called from a tier-1 body
// (the probe sets @stop) or 3 x 10^8 calls passed, and returns the number of calls.
const char *kTierUpProgram = R"mlir(
module {
  llvm.mlir.global external @stop(0 : i64) : i64
  llvm.mlir.global external @probe_ptr() : !llvm.ptr {
    %n = llvm.mlir.zero : !llvm.ptr
    llvm.return %n : !llvm.ptr
  }
  llvm.func @f(%x: i64) -> i64 {
    %o = llvm.mlir.constant(1 : i64) : i64
    %pa = llvm.mlir.addressof @probe_ptr : !llvm.ptr
    %p = llvm.load %pa : !llvm.ptr -> !llvm.ptr
    llvm.call %p(%x) : !llvm.ptr, (i64) -> ()
    %r = llvm.add %x, %o : i64
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %z = llvm.mlir.constant(0 : i64) : i64
    %limit = llvm.mlir.constant(300000000 : i64) : i64
    %sa = llvm.mlir.addressof @stop : !llvm.ptr
    llvm.br ^head(%z : i64)
  ^head(%i: i64):
    %s = llvm.load volatile %sa : !llvm.ptr -> i64
    %c1 = llvm.icmp "eq" %s, %z : i64
    %c2 = llvm.icmp "slt" %i, %limit : i64
    %c = llvm.and %c1, %c2 : i1
    llvm.cond_br %c, ^body, ^exit
  ^body:
    %n = llvm.call @f(%i) : (i64) -> i64
    llvm.br ^head(%n : i64)
  ^exit:
    llvm.return %i : i64
  }
}
)mlir";

// The largest threshold: nothing ever reaches it, so counted tier-0 code runs for the whole
// program and nothing tiers.
constexpr uint64_t kNever = eco::jit::kTierHotCallsMax;

// Tiering on at -O0 with detector `detect`, one function per unit, no speculation, the
// environment's tiering variables cleared.
LoadOptions countOptions(TierDetect detect, uint64_t hotCalls) {
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    for (const char *v : {"ECO_RUN_TIER", "ECO_RUN_TIER_HOT_MS", "ECO_CALL_CENSUS", "ECO_RUN_UNIT_LOG"})
        unsetenv(v);
    LoadOptions o;
    o.optLevel = 0;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.fatalPrefix = "JitCount: ";
    o.tier = TierPolicy::On;
    o.tierDetect = detect;
    o.tierHotCalls = hotCalls;
    return o;
}

llvm::Expected<eco::jit::LinkedProgram> load(const std::string &text, const LoadOptions &o) {
    return eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(text, "count"), o);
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

std::string readFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::vector<std::string> splitOn(const std::string &s, char c) {
    std::vector<std::string> out;
    std::string cur;
    for (char ch : s) {
        if (ch == c) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += ch;
        }
    }
    out.push_back(cur);
    return out;
}

std::string unitLogPrefix() {
    char dir[] = "/tmp/eco-count-XXXXXX";
    return mkdtemp(dir) ? std::string(dir) + "/u" : std::string();
}

// The symbol names of `object`: those it defines and those it leaves undefined.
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

// Lowers unit `u` of `e` with the engine's own request changed to `counting`.
llvm::Expected<eco::LoweredUnit> lowerWith(LazyEngine &e, uint32_t u, UnitCounting counting) {
    auto m = e.buildUnitModule(u);
    if (!m) return m.takeError();
    eco::UnitRequest r = e.request(u);
    r.counting = counting;
    return eco::lowerUnitModule(**m, r);
}

std::string keyLines(const eco::UnitRequest &r) {
    std::string out;
    eco::jit::appendUnitRequestKey(r, out);
    return out;
}

bool sameReport(const eco::GcLeafPartitionReport &a, const eco::GcLeafPartitionReport &b) {
    return a.allDefs == b.allDefs && a.stampedDefs == b.stampedDefs && a.leafDecls == b.leafDecls;
}

// ObjectHasCounter: a counted object leaves exactly one more symbol undefined than the uncounted
// one, its unit's counter; and linked into an engine the word reads the exact number of entries.
void testObjectHasCounter() {
    inChild([] {
        LoadOptions o = countOptions(TierDetect::Count, kNever);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t leaf = unitOf(e, "leaf"), even = unitOf(e, "even"), spin = unitOf(e, "spin");
        const uint32_t mainU = unitOf(e, "eco_main"), vsum = unitOf(e, "vsum");
        const uint32_t odd = unitOf(e, "odd");
        CHILD_CHECK(even != odd);
        // The request and the object.
        for (uint32_t u : {leaf, even, spin}) {
            CHILD_CHECK(e.request(u).counting == UnitCounting::Entries);
            auto plain = lowerWith(e, u, UnitCounting::None);
            auto counted = lowerWith(e, u, UnitCounting::Entries);
            CHILD_CHECK(plain && counted);
            std::set<std::string> pd, pu, cd, cu;
            CHILD_CHECK(symbolsOf(plain->object->getMemBufferRef(), pd, pu));
            CHILD_CHECK(symbolsOf(counted->object->getMemBufferRef(), cd, cu));
            const std::string head = e.plan().index.functions[e.plan().units[u].members[0]].name;
            const std::string counter = std::string(eco::kUnitCounterPrefix) + head;
            CHILD_CHECK(cd == pd);
            std::set<std::string> more;
            for (const std::string &n : cu)
                if (!pu.count(n)) more.insert(n);
            CHILD_CHECK(more == std::set<std::string>{counter});
            for (const std::string &n : pu) CHILD_CHECK(cu.count(n));
            const auto &names = counted->externalNames;
            CHILD_CHECK(std::count(names.begin(), names.end(), counter) == 1);
            CHILD_CHECK(std::count(plain->externalNames.begin(), plain->externalNames.end(), counter) == 0);
            CHILD_CHECK(counted->abiStable && plain->abiStable && counted->bodies == plain->bodies);
        }
        // The words: zero before main, exact after it.
        const CounterPage *page = e.counterPage();
        CHILD_CHECK(page && page->units() == e.plan().units.size());
        auto at = e.jit().lookupAll({std::string(eco::kUnitCounterPrefix) + "leaf"});
        CHILD_CHECK(!!at && (*at)[0] == page->address(leaf));
        CHILD_CHECK(page->read(leaf) == 0 && page->read(even) == 0 && page->read(spin) == 0);
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kFixtureResult);
        CHILD_CHECK(page->read(leaf) == 1000);
        CHILD_CHECK(page->read(even) == 6 && page->read(odd) == 5);   // even(10), odd(9), ..., even(0)
        CHILD_CHECK(page->read(spin) == 5);
        CHILD_CHECK(page->read(mainU) == 1);
        // A pinned unit never counts.
        CHILD_CHECK(!e.tierEligible(vsum) && e.unitCounting(vsum) == UnitCounting::None);
        CHILD_CHECK(e.request(vsum).counting == UnitCounting::None && page->read(vsum) == 0);
        CHILD_CHECK(p->entry() == kFixtureResult);   // again: the counts double
        CHILD_CHECK(page->read(leaf) == 2000 && page->read(even) == 12 && page->read(spin) == 10);
        p->finishForExit();
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierPublished == 0 && t.tierQueued == 0 && t.tierSamples == 0);
        return 0;
    });
    // A unit of several bodies has one word, and every body's entry adds to it.
    inChild([] {
        LoadOptions o = countOptions(TierDetect::Count, kNever);
        unsetenv("ECO_JIT_UNIT_MAX_OPS");
        LOAD_OR_FAIL(p, kPairFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t u = unitOf(e, "eco_main");
        CHILD_CHECK(u == unitOf(e, "a") && u == unitOf(e, "b") && e.plan().units[u].members.size() == 3);
        CHILD_CHECK(e.unitCounting(u) == UnitCounting::Entries);
        auto counted = lowerWith(e, u, UnitCounting::Entries);
        CHILD_CHECK(!!counted && counted->bodies.size() == 3);
        std::set<std::string> defined, undefined;
        CHILD_CHECK(symbolsOf(counted->object->getMemBufferRef(), defined, undefined));
        uint32_t counters = 0;
        for (const std::string &n : undefined)
            counters += n.rfind(eco::kUnitCounterPrefix, 0) == 0;
        CHILD_CHECK(counters == 1 && undefined.count(std::string(eco::kUnitCounterPrefix) + "eco_main"));
        e.markMainStarted();
        CHILD_CHECK(p->entry() == 3);
        CHILD_CHECK(e.counterPage()->read(u) == 7);
        p->finishForExit();
        return 0;
    });
}

// UncountedObjectUnchanged: with no counting form an object names no counter, its key lines
// hold no `counting=` line, and two lowerings give equal bytes. (That uncounted objects equal
// those from before the phase is the gate's hash check.)
void testUncountedObjectUnchanged() {
    inChild([] {
        LoadOptions o = countOptions(TierDetect::Sample, 0);
        o.tier = TierPolicy::Off;
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        for (uint32_t u = 0; u < e.dataUnitId(); ++u) {
            const eco::UnitRequest r = e.request(u);
            CHILD_CHECK(r.counting == UnitCounting::None);
            CHILD_CHECK(keyLines(r).find("counting") == std::string::npos);
            auto a = lowerWith(e, u, UnitCounting::None), b = lowerWith(e, u, UnitCounting::None);
            CHILD_CHECK(a && b);
            CHILD_CHECK(a->object->getBuffer() == b->object->getBuffer());
            std::set<std::string> d, un;
            CHILD_CHECK(symbolsOf(a->object->getMemBufferRef(), d, un));
            for (const std::set<std::string> *s : {&d, &un})
                for (const std::string &n : *s) CHILD_CHECK(n.rfind(eco::kUnitCounterPrefix, 0) != 0);
            for (const std::string &n : a->externalNames)
                CHILD_CHECK(n.rfind(eco::kUnitCounterPrefix, 0) != 0);
        }
        // The key line: present exactly when counting, one value per form.
        eco::UnitRequest r = e.request(unitOf(e, "leaf"));
        const std::string none = keyLines(r);
        r.counting = UnitCounting::Entries;
        const std::string entries = keyLines(r);
        r.counting = UnitCounting::EntriesAndLoops;
        const std::string loops = keyLines(r);
        CHILD_CHECK(entries.find("\ncounting=entries\n") != std::string::npos);
        CHILD_CHECK(loops.find("\ncounting=entries+loops\n") != std::string::npos);
        CHILD_CHECK(none != entries && entries != loops && none != loops);
        // Counted lowerings are deterministic too.
        auto c1 = lowerWith(e, unitOf(e, "even"), UnitCounting::Entries);
        auto c2 = lowerWith(e, unitOf(e, "even"), UnitCounting::Entries);
        CHILD_CHECK(c1 && c2 && c1->object->getBuffer() == c2->object->getBuffer());
        return 0;
    });
}

// GcReportUnchanged: the counted and uncounted lowerings of every eligible unit give the same
// GC-leaf report (definitions, stamps, leaf declarations): the increment adds no call and is
// inserted after RS4GC.
void testGcReportUnchanged() {
    for (const char *path : {"", "test/codegen/closure_higher_order.mlir", "test/eco-run/mlir/init_globals_gc.mlir",
                             "test/codegen/call_indirect_many_captured.mlir"}) {
        const std::string file = path;
        inChild([file] {
            LoadOptions o = countOptions(TierDetect::Sample, 0);
            o.tier = TierPolicy::Off;
            if (!file.empty())   // the files with their own unit plans, the fixture one function per unit
                unsetenv("ECO_JIT_UNIT_MAX_OPS");
            const std::string text = file.empty() ? std::string(kFixture) : readFile(std::string(REPO_ROOT) + "/" + file);
            CHILD_CHECK(!text.empty());
            LOAD_OR_FAIL(p, text, o);
            LazyEngine &e = *p->engine;
            uint32_t compared = 0;
            for (uint32_t u = 0; u < e.dataUnitId(); ++u) {
                if (!e.tierEligible(u)) continue;
                auto plain = lowerWith(e, u, UnitCounting::None);
                CHILD_CHECK(!!plain);
                for (UnitCounting form : {UnitCounting::Entries, UnitCounting::EntriesAndLoops}) {
                    auto counted = lowerWith(e, u, form);
                    CHILD_CHECK(!!counted);
                    CHILD_CHECK(sameReport(plain->gcReport, counted->gcReport));
                    CHILD_CHECK(counted->abiStable == plain->abiStable && counted->bodies == plain->bodies);
                }
                ++compared;
            }
            CHILD_CHECK(compared >= (file.empty() ? 5u : 1u));
            return 0;
        });
    }
}

// RefusedRequests: a tier-1 request and the data unit's request never count: an error naming
// CGEN_108, before translation.
void testRefusedRequests() {
    inChild([] {
        LoadOptions o = countOptions(TierDetect::Sample, 0);
        o.tier = TierPolicy::Off;
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t leaf = unitOf(e, "leaf");
        auto text = [](llvm::Expected<eco::LoweredUnit> l) {
            return l ? std::string() : llvm::toString(l.takeError());
        };
        for (UnitCounting form : {UnitCounting::Entries, UnitCounting::EntriesAndLoops}) {
            auto m = e.buildUnitModule(leaf);
            CHILD_CHECK(!!m);
            eco::ObjectLoweringOptions lowering = e.request(leaf).lowering;
            eco::UnitRequest hot = eco::hotUnitRequestFor(e.plan(), leaf, lowering);
            CHILD_CHECK(hot.counting == UnitCounting::None);   // a tier-1 request is uncounted as made
            hot.counting = form;
            const std::string hotError = text(eco::lowerUnitModule(**m, hot));
            CHILD_CHECK(hotError.find("CGEN_108") != std::string::npos);
            auto d = e.buildDataUnitModule();
            CHILD_CHECK(!!d);
            eco::UnitRequest data = eco::dataUnitRequest(lowering);
            CHILD_CHECK(data.counting == UnitCounting::None);
            data.counting = form;
            const std::string dataError = text(eco::lowerUnitModule(**d, data));
            CHILD_CHECK(dataError.find("CGEN_108") != std::string::npos);
        }
        return 0;
    });
}

// CounterPage: words 8 bytes apart and zero; a packed and a fresh-page link leave the pages
// read-write and never code; a slab without room gives the slab's exhausted message.
void testCounterPage() {
    auto slab = eco::jit::CodeSlab::create(4ull << 20);
    TEST_ASSERT(!!slab);
    (*slab)->trackPages();
    std::string error;
    const uint32_t units = 1500;   // 12,000 bytes: three pages
    std::unique_ptr<CounterPage> page = CounterPage::create(**slab, units, error);
    TEST_ASSERT(page && error.empty());
    const uint64_t pageSize = 4096;
    TEST_ASSERT(page->bytes() == 3 * pageSize && page->units() == units);
    TEST_ASSERT(page->start() == (*slab)->range().first && page->start() % pageSize == 0);
    for (uint32_t u = 0; u < units; ++u) {
        TEST_ASSERT(page->address(u) == page->start() + 8ull * u);
        TEST_ASSERT(page->read(u) == 0);
    }
    TEST_ASSERT(page->read(units) == 0 && page->read(UINT32_MAX) == 0);
    // A writer, as JIT code: plain stores.
    *reinterpret_cast<uint64_t *>(page->address(7)) = 41;
    *reinterpret_cast<uint64_t *>(page->address(units - 1)) += 3;
    TEST_ASSERT(page->read(7) == 41 && page->read(units - 1) == 3 && page->words()[7] == 41);
    auto countersOk = [&](const char *when) {
        const auto states = (*slab)->pageStates();
        for (size_t k = 0; k < 3; ++k) {
            using P = eco::jit::CodeSlab::PageState;
            if (states[k].protection != P::ReadWrite || states[k].code || states[k].codeMadeWritable ||
                states[k].dataMadeExecutable)
                TEST_FAIL(std::string("counter page ") + std::to_string(k) + " changed after " + when);
        }
    };
    countersOk("create");
    for (eco::jit::LinkPlacement placement :
         {eco::jit::LinkPlacement::Packed, eco::jit::LinkPlacement::FreshPages, eco::jit::LinkPlacement::Packed}) {
        TEST_ASSERT((*slab)->prepareLink(64 * 1024, placement).empty());
        uint8_t *code = (*slab)->allocateCode(5000, 16);
        TEST_ASSERT(code != nullptr && reinterpret_cast<uint64_t>(code) >= page->start() + page->bytes());
        std::memset(code, 0xc3, 5000);
        TEST_ASSERT((*slab)->sealCode(code, 5000));
        TEST_ASSERT((*slab)->allocateData(256, 8) != nullptr);
        TEST_ASSERT((*slab)->endLink());
        countersOk("a link");
        *reinterpret_cast<uint64_t *>(page->address(7)) += 1;   // still writable
    }
    TEST_ASSERT(page->read(7) == 44);
    // No room: the slab's own message.
    auto small = eco::jit::CodeSlab::create(16 * 1024);
    TEST_ASSERT(!!small);
    std::string full;
    TEST_ASSERT(CounterPage::create(**small, 10000, full) == nullptr);
    TEST_ASSERT(full.rfind(eco::jit::CodeSlab::kExhaustedPrefix, 0) == 0);
    TEST_ASSERT((*small)->usedBytes() == 0);
}

// CountSourcePoll: `poll` called directly, no thread.
void testCountSourcePoll() {
    constexpr uint32_t kUnits = 8;
    uint64_t words[kUnits] = {};
    CountSource::Config c;
    c.counted = {1, 1, 0, 1, 1, 0, 1, 1};
    c.hotCalls = 100;
    CountSource source(c);
    TEST_ASSERT(std::string(source.name()) == "count" && source.countedUnits() == 6);
    std::vector<HotVerdict> over;
    std::string why;
    // Before `start` and before the words are attached: nothing.
    words[0] = 1000;
    source.poll(1, over);
    TEST_ASSERT(over.empty() && source.scans() == 0);
    TEST_ASSERT(source.start(why) && why.empty());
    source.poll(2, over);
    TEST_ASSERT(over.empty() && source.scans() == 0 && source.score(0) == 0);
    source.attach(words);
    words[0] = 99;
    words[2] = 5000;   // not counted: never read
    words[3] = 100;    // exactly the threshold
    words[7] = 250;
    words[4] = 7;
    source.poll(3, over);
    TEST_ASSERT(over.size() == 2 && source.scans() == 1);
    TEST_ASSERT(over[0].unit == 3 && over[0].score == 100);   // unit order
    TEST_ASSERT(over[1].unit == 7 && over[1].score == 250);
    TEST_ASSERT(source.verdicts() == 2);
    // One verdict per unit, ever.
    words[3] = 100000;
    words[0] = 100;
    over.clear();
    source.poll(4, over);
    TEST_ASSERT(over.size() == 1 && over[0].unit == 0 && over[0].score == 100);
    over.clear();
    source.poll(5, over);
    TEST_ASSERT(over.empty() && source.scans() == 3);
    TEST_ASSERT(source.score(3) == 100000 && source.score(2) == 0 && source.score(99) == 0);
    // The last poll after `stop`, and what `describe` shows: every counted unit with a count.
    words[1] = 3;
    source.stop();
    source.poll(6, over);
    TEST_ASSERT(over.empty());
    HotLog log;
    source.describe(log);
    std::map<std::string, std::string> pairs(log.pairs.begin(), log.pairs.end());
    TEST_ASSERT(pairs["detect"] == "count" && pairs["hot_calls"] == "100" && pairs["counted"] == "6");
    TEST_ASSERT(pairs["scans"] == "4" && pairs["samples"] == "0");
    TEST_ASSERT(log.tailColumns == std::vector<std::string>{"calls"});
    std::map<uint32_t, std::string> calls;
    for (const HotLog::Row &row : log.rows) {
        TEST_ASSERT(row.cells == (std::vector<std::string>{"0", "0.000000"}) && row.tail.size() == 1);
        calls[row.unit] = row.tail[0];
    }
    TEST_ASSERT((calls == std::map<uint32_t, std::string>{{0, "100"}, {1, "3"}, {3, "100000"}, {4, "7"}, {7, "250"}}));
    TEST_ASSERT(source.totals().samples == 0 && source.totals().sampledNs == 0);
    // Threshold 1: the first entry.
    uint64_t one[2] = {0, 1};
    CountSource::Config c1;
    c1.counted = {1, 1};
    c1.hotCalls = 1;
    c1.loops = true;
    CountSource first(c1);
    first.attach(one);
    TEST_ASSERT(first.start(why) && std::string(first.name()) == "count-loops");
    over.clear();
    first.poll(1, over);
    TEST_ASSERT(over.size() == 1 && over[0].unit == 1 && over[0].score == 1);
}

// The action installed for the sample signal, as two comparable words.
std::pair<void *, int> sampleSignalAction() {
    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sigaction(eco::jit::kTierSampleSignal, nullptr, &sa);
    return {reinterpret_cast<void *>(sa.sa_sigaction), sa.sa_flags};
}

// EngineCounts: tiering on, detector count, nothing reaches the threshold: hot.csv holds the
// exact counts, the unit log names the detector, and no signal handler or sample was used.
void testEngineCounts() {
    inChild([] {
        LoadOptions o = countOptions(TierDetect::Count, kNever);
        const std::string prefix = unitLogPrefix();
        CHILD_CHECK(!prefix.empty());
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        const auto actionBefore = sampleSignalAction();
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        CHILD_CHECK(p->tier == TierPolicy::On && e.tierDetect() == TierDetect::Count);
        CHILD_CHECK(e.tierHotCalls() == kNever);
        CHILD_CHECK(e.hotSource() && std::string(e.hotSource()->name()) == "count");
        e.markMainStarted();
        CHILD_CHECK(e.hotMonitor() && e.hotMonitor()->running());
        CHILD_CHECK(p->entry() == kFixtureResult);
        p->finishForExit();
        CHILD_CHECK(sampleSignalAction() == actionBefore);   // no handler was installed
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierPolicy == 1 && t.tierSamples == 0 && t.tierSampledNs == 0 && t.tierPublished == 0);
        CHILD_CHECK(e.tierUnitsOver() == 0);
        // events.csv: the detector on the first line.
        const std::vector<std::string> events = splitOn(readFile(prefix + ".events.csv"), '\n');
        CHILD_CHECK(events[0].find(" tier=on ") != std::string::npos);
        CHILD_CHECK(events[0].find(" tier_detect=count tier_hot_calls=" + std::to_string(kNever)) != std::string::npos);
        // objects.csv: one `counters` row, code size 0, the page's bytes as data.
        uint32_t counterRows = 0;
        for (const std::string &line : splitOn(readFile(prefix + ".objects.csv"), '\n')) {
            const std::vector<std::string> c = splitOn(line, ',');
            if (c[0] != "counters") continue;
            ++counterRows;
            CHILD_CHECK(c.size() == 8 && c[3] == "0" && c[5] == std::to_string(e.counterPage()->bytes()));
        }
        CHILD_CHECK(counterRows == 1);
        // hot.csv: the pairs, the header, and the exact counts.
        const std::vector<std::string> hot = splitOn(readFile(prefix + ".hot.csv"), '\n');
        CHILD_CHECK(hot.size() >= 3);
        CHILD_CHECK(hot[0].find(" detect=count hot_calls=" + std::to_string(kNever) + " counted=") != std::string::npos);
        CHILD_CHECK(hot[0].find(" samples=0 ") != std::string::npos);
        CHILD_CHECK(hot[1] == "unit,samples,cpu_s,state,over_s,calls");
        std::map<uint32_t, std::string> calls;
        for (size_t k = 2; k < hot.size(); ++k) {
            if (hot[k].empty()) continue;
            const std::vector<std::string> c = splitOn(hot[k], ',');
            CHILD_CHECK(c.size() == 6 && c[1] == "0" && c[3] == "cold" && c[4].empty());
            calls[(uint32_t)std::stoul(c[0])] = c[5];
        }
        CHILD_CHECK(calls[unitOf(e, "leaf")] == "1000" && calls[unitOf(e, "even")] == "6");
        CHILD_CHECK(calls[unitOf(e, "spin")] == "5" && calls[unitOf(e, "eco_main")] == "1");
        CHILD_CHECK(!calls.count(unitOf(e, "vsum")));
        return 0;
    });
}

// The rows of an objects.csv as "<kind>,<unit>,<sha256>", sorted.
std::vector<std::string> objectHashes(const std::string &prefix, uint32_t &counterRows) {
    std::vector<std::string> out;
    counterRows = 0;
    const std::vector<std::string> lines = splitOn(readFile(prefix + ".objects.csv"), '\n');
    for (size_t k = 1; k < lines.size(); ++k) {
        const std::vector<std::string> c = splitOn(lines[k], ',');
        if (c.size() < 8) continue;
        if (c[0] == "counters") ++counterRows;
        if (c[0] == "unit" || c[0] == "data") out.push_back(c[0] + "," + c[1] + "," + c[7]);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// NoCountersWhenSample: under the default detector no counter exists and every tier-0 object is
// the one a run without tiering links.
void testNoCountersWhenSample() {
    inChild([] {
        std::vector<std::string> hashes[2];
        for (int tiered = 0; tiered < 2; ++tiered) {
            LoadOptions o = countOptions(TierDetect::Sample, 0);
            o.tier = tiered ? TierPolicy::On : TierPolicy::Off;
            // Far above anything the fixture runs: the sampler runs and nothing tiers.
            o.tierHotNs = 3'600'000ull * 1'000'000ull;
            const std::string prefix = unitLogPrefix();
            setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
            {
                LOAD_OR_FAIL(p, kFixture, o);
                LazyEngine &e = *p->engine;
                CHILD_CHECK((p->tier == TierPolicy::On) == (tiered == 1));
                CHILD_CHECK(e.counterPage() == nullptr);
                for (uint32_t u = 0; u <= e.dataUnitId(); ++u) {
                    CHILD_CHECK(e.unitCounting(u) == UnitCounting::None);
                    CHILD_CHECK(e.request(u).counting == UnitCounting::None);
                }
                auto at = e.jit().lookupAll({std::string(eco::kUnitCounterPrefix) + "leaf"});
                CHILD_CHECK(!at);
                llvm::consumeError(at.takeError());
                e.markMainStarted();
                CHILD_CHECK(p->entry() == kFixtureResult);
                p->finishForExit();
                const std::string head = splitOn(readFile(prefix + ".events.csv"), '\n')[0];
                CHILD_CHECK(head.find("tier_detect") == std::string::npos);
                if (tiered) {
                    const std::vector<std::string> hot = splitOn(readFile(prefix + ".hot.csv"), '\n');
                    CHILD_CHECK(hot.size() >= 2 && hot[1] == "unit,samples,cpu_s,state,over_s");
                    CHILD_CHECK(hot[0].find("detect=") == std::string::npos);
                }
            }
            uint32_t counterRows = 0;
            hashes[tiered] = objectHashes(prefix, counterRows);
            CHILD_CHECK(counterRows == 0 && hashes[tiered].size() >= 5);
        }
        CHILD_CHECK(hashes[0] == hashes[1]);
        return 0;
    });
}

// ForeignCounterRefused: a tier-0 object that names a counter other than its own unit's, or any
// counter when its unit does not count, fails its link with no trace; the unit is then lowered
// and linked as usual.
void testForeignCounterRefused() {
    inChild([] {
        LoadOptions o = countOptions(TierDetect::Count, kNever);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t leaf = unitOf(e, "leaf"), vsum = unitOf(e, "vsum");
        auto refused = [&](uint32_t u, UnitCounting form, const std::string &extra) -> int {
            auto l = lowerWith(e, u, form);
            CHILD_CHECK(!!l);
            if (!extra.empty()) l->externalNames.push_back(extra);
            LazyEngine::MutatorParked parked(e);
            llvm::Error err = e.linkAndPublish(u, std::move(*l));
            CHILD_CHECK(!!err);
            const bool noTrace = err.isA<eco::jit::LinkLeftNoTrace>();
            const std::string text = llvm::toString(std::move(err));
            CHILD_CHECK(noTrace && text.find("CGEN_108") != std::string::npos);
            return 0;
        };
        // Another unit's counter, beside its own.
        CHILD_CHECK(refused(leaf, UnitCounting::Entries, std::string(eco::kUnitCounterPrefix) + "spin") == 0);
        // A name with the prefix that is no unit's.
        CHILD_CHECK(refused(leaf, UnitCounting::None, std::string(eco::kUnitCounterPrefix) + "nobody") == 0);
        // A unit that does not count (pinned) naming its own.
        CHILD_CHECK(refused(vsum, UnitCounting::None, std::string(eco::kUnitCounterPrefix) + "vsum") == 0);
        // Nothing stayed linked: the program runs, and counts.
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kFixtureResult);
        CHILD_CHECK(e.counterPage()->read(leaf) == 1000);
        p->finishForExit();
        return 0;
    });
}

// HotObjectWithCounterRefused: `publishHot` refuses a tier-1 lowering whose external names hold a
// counter, and the unit stays at tier 0.
void testHotObjectWithCounterRefused() {
    inChild([] {
        LoadOptions o = countOptions(TierDetect::Count, kNever);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t leaf = unitOf(e, "leaf");
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kFixtureResult);   // leaf is published
        // The tier-1 lowering as JitTier's cases make it: the unit module of the base facts.
        auto lowerHot = [&]() -> llvm::Expected<eco::LoweredUnit> {
            auto m = e.buildUnitModule(leaf);
            if (!m) return m.takeError();
            return eco::lowerUnitModule(**m, eco::hotUnitRequestFor(e.plan(), leaf, e.request(leaf).lowering));
        };
        // `publishHot` runs on a thread that is not the mutator.
        auto publish = [&](eco::LoweredUnit lowered) {
            std::string text;
            std::thread t([&] {
                if (llvm::Error err = e.publishHot(leaf, std::move(lowered))) text = llvm::toString(std::move(err));
            });
            t.join();
            return text;
        };
        auto bad = lowerHot();
        CHILD_CHECK(!!bad);
        bad->externalNames.push_back(std::string(eco::kUnitCounterPrefix) + "leaf");
        const std::string text = publish(std::move(*bad));
        CHILD_CHECK(text.find("CGEN_108") != std::string::npos && text.find("counter") != std::string::npos);
        // The same lowering without the name is published.
        auto good = lowerHot();
        CHILD_CHECK(!!good);
        for (const std::string &n : good->externalNames) CHILD_CHECK(n.rfind(eco::kUnitCounterPrefix, 0) != 0);
        const std::string ok = publish(std::move(*good));
        if (!ok.empty()) {
            std::fprintf(stderr, "publishHot: %s\n", ok.c_str());
            return 1;
        }
        // Tier-1 code does not count: the word stays where tier 0 left it.
        const uint64_t before = e.counterPage()->read(leaf);
        CHILD_CHECK(before == 1000);
        CHILD_CHECK(p->entry() == kFixtureResult);
        CHILD_CHECK(e.counterPage()->read(leaf) == before);
        p->finishForExit();
        return 0;
    });
}

// TierUpByCount.
struct TierUp {
    std::atomic<uint64_t> hotLo{0}, hotHi{0};      // the tier-1 code of f's unit
    std::atomic<uint32_t> unit{UINT32_MAX};
    std::atomic<int64_t *> stop{nullptr};
    std::atomic<uint64_t> tier1Calls{0};
};
TierUp gTierUp;

extern "C" void ecoCountTestProbe(int64_t) {
    const uint64_t ret = reinterpret_cast<uint64_t>(__builtin_return_address(0));
    const uint64_t lo = gTierUp.hotLo.load(std::memory_order_acquire);
    if (lo != 0 && ret >= lo && ret < gTierUp.hotHi.load(std::memory_order_acquire)) {
        gTierUp.tier1Calls.fetch_add(1, std::memory_order_relaxed);
        if (int64_t *stop = gTierUp.stop.load())
            __atomic_store_n(stop, 1, __ATOMIC_RELAXED);
    }
}

// TierUpByCount: with threshold 1,000 the unit of `f` is found hot by its count, lowered again
// and switched to while main still calls it; the loop ends on the first call that reaches the
// probe from the tier-1 body.
int tierUpByCount(eco::jit::JITLinkerKind linker, TierDetect detect) {
    constexpr uint64_t kThreshold = 1000;
    LoadOptions o = countOptions(detect, kThreshold);
    o.engine.linker = linker;
    o.publishHooks.push_back([](uint32_t unit, int tier, uint64_t lo, uint64_t hi) {
        if (tier == 1 && unit == gTierUp.unit.load()) {
            gTierUp.hotHi.store(hi, std::memory_order_release);
            gTierUp.hotLo.store(lo, std::memory_order_release);
        }
    });
    const auto actionBefore = sampleSignalAction();
    LOAD_OR_FAIL(p, kTierUpProgram, o);
    LazyEngine &e = *p->engine;
    const uint32_t f = unitOf(e, "f");
    gTierUp.unit.store(f);
    CHILD_CHECK(e.unitCounting(f) != UnitCounting::None);
    auto globals = e.jit().lookupAll({"stop", "probe_ptr"});
    CHILD_CHECK(!!globals);
    gTierUp.stop.store(reinterpret_cast<int64_t *>((*globals)[0]));
    *reinterpret_cast<void (**)(int64_t)>((*globals)[1]) = &ecoCountTestProbe;
    e.markMainStarted();
    const int64_t calls = p->entry();
    p->finishForExit();
    const LazyTotals t = p->lazyTotals();
    std::fprintf(stderr, "  %s: %lld calls of f before tier-1 code ran, count %llu\n", e.hotSource()->name(),
                 (long long)calls, (unsigned long long)e.counterPage()->read(f));
    CHILD_CHECK(calls < 300000000);                      // the tier-1 body was reached
    CHILD_CHECK(gTierUp.tier1Calls.load() >= 1);
    CHILD_CHECK(t.tierPublished >= 1 && e.tierState(f) == TierState::Hot);
    CHILD_CHECK(e.hotMonitor()->overAt(f) != 0);
    // The verdict came from a count at or above the threshold, and tier-1 code does not count.
    const uint64_t counted = e.counterPage()->read(f);
    CHILD_CHECK(counted >= kThreshold && counted <= (uint64_t)calls);
    CHILD_CHECK(t.tierSamples == 0 && sampleSignalAction() == actionBefore);
    return 0;
}

void testTierUpByCount() {
    for (eco::jit::JITLinkerKind linker : {eco::jit::JITLinkerKind::RuntimeDyld, eco::jit::JITLinkerKind::JITLink})
        inChild([linker] { return tierUpByCount(linker, TierDetect::Count); });
}

// DrainTakesFinalCount: a drain first takes the counts as the program left them, so a program
// that ends before any periodic scan still tiers every unit at or above the threshold. The scan
// period is a minute, so the only verdicts are the final round's; with the largest threshold
// the same run tiers nothing. No wait is for a time: the drain waits for the queues.
void testDrainTakesFinalCount() {
    for (const uint64_t threshold : {uint64_t(1), kNever}) {
        inChild([threshold] {
            LoadOptions o = countOptions(TierDetect::Count, threshold);
            unsetenv("ECO_JIT_UNIT_MAX_OPS");
            o.tierCountScanNs = 60ull * 1000 * 1000 * 1000;
            o.tierDrainLimit = 120s;
            LOAD_OR_FAIL(p, kPairFixture, o);
            LazyEngine &e = *p->engine;
            const uint32_t u = unitOf(e, "eco_main");
            e.markMainStarted();
            CHILD_CHECK(p->entry() == 3);
            CHILD_CHECK(e.hotMonitor()->overAt(u) == 0);   // no scan yet
            p->finishForExit();
            const LazyTotals t = p->lazyTotals();
            CHILD_CHECK(e.counterPage()->read(u) == 7);
            if (threshold == 1) {
                CHILD_CHECK(e.hotMonitor()->overAt(u) != 0);
                CHILD_CHECK(t.tierQueued == 1 && t.tierPublished == 1);
            } else {
                CHILD_CHECK(e.hotMonitor()->overAt(u) == 0);
                CHILD_CHECK(t.tierQueued == 0 && t.tierPublished == 0);
            }
            return 0;
        });
    }
}

// LoopCounter: under count-loops a unit's word also counts loop iterations, so a unit that loops
// inside few calls reaches a threshold that its entries alone do not.
void testLoopCounter() {
    inChild([] {
        constexpr uint64_t kThreshold = 300;   // spin: 5 entries, 500 latch runs
        for (TierDetect detect : {TierDetect::Count, TierDetect::CountLoops}) {
            const bool loops = detect == TierDetect::CountLoops;
            LoadOptions o = countOptions(detect, kThreshold);
            o.tierDrainLimit = 120s;
            LOAD_OR_FAIL(p, kFixture, o);
            LazyEngine &e = *p->engine;
            const uint32_t spin = unitOf(e, "spin"), leaf = unitOf(e, "leaf"), even = unitOf(e, "even");
            CHILD_CHECK(e.unitCounting(spin) == (loops ? UnitCounting::EntriesAndLoops : UnitCounting::Entries));
            CHILD_CHECK(std::string(e.hotSource()->name()) == (loops ? "count-loops" : "count"));
            e.markMainStarted();
            CHILD_CHECK(p->entry() == kFixtureResult);
            p->finishForExit();   // one last poll, then the drain
            const CounterPage *page = e.counterPage();
            // even and odd have no loop: entries only, under both forms.
            CHILD_CHECK(page->read(even) == 6);
            if (loops) {
                // k calls of m iterations: at least k + k x (m - 1). (A tier-up during the run
                // would stop the count early; spin's five calls are over long before.)
                CHILD_CHECK(page->read(spin) >= 5 + 5 * 99);
                CHILD_CHECK(e.hotMonitor()->overAt(spin) != 0);
            } else {
                CHILD_CHECK(page->read(spin) == 5);
                CHILD_CHECK(e.hotMonitor()->overAt(spin) == 0);
            }
            // leaf has 1,000 entries: over under both, unless it tiered up before reaching them
            // all (then its count is at least the threshold).
            CHILD_CHECK(page->read(leaf) >= kThreshold && e.hotMonitor()->overAt(leaf) != 0);
        }
        return 0;
    });
    // Tier-up by a loop count, in a program whose hot unit is entered once per pass.
    for (eco::jit::JITLinkerKind linker : {eco::jit::JITLinkerKind::JITLink})
        inChild([linker] { return tierUpByCount(linker, TierDetect::CountLoops); });
}

//===----------------------------------------------------------------------===//
// Either detector (`both`, `both-loops`): the sampler and the counters together.
//===----------------------------------------------------------------------===//

// A sampling source's stand-in: it reports the units it is handed, describes a fixed picture,
// and can refuse to start as the sampler does when the signal has another handler.
struct FakeSampleSource final : HotSource {
    bool canStart = true;
    bool started = false;
    int starts = 0, stops = 0, polls = 0;
    std::vector<HotVerdict> next;
    bool start(std::string &why) override {
        ++starts;
        if (!canStart) {
            why = "signal 61 has another handler";
            return false;
        }
        started = true;
        return true;
    }
    void stop() override { ++stops; }
    void poll(int64_t, std::vector<HotVerdict> &over) override {
        ++polls;
        if (!started)
            return;
        over.insert(over.end(), next.begin(), next.end());
        next.clear();
    }
    const char *name() const override { return "sample"; }
    void describe(HotLog &log) override {
        log.pairs = {{"period_ns", "1000000"}, {"samples", "7"},        {"weight", "24"},
                     {"dropped", "0"},         {"stray", "0"},          {"overlaps", "0"},
                     {"log_full", "0"},        {"host_s", "0.002000"},  {"engine_s", "0.000000"},
                     {"theta_ms", "10"},       {"tier1_s", "0.000000"}};
        log.columns = {"samples", "cpu_s"};
        log.rows.clear();
        if (!started)
            return;
        log.rows.push_back({2, {"4", "0.012000"}, {}});
        log.rows.push_back({3, {"1", "0.004000"}, {}});
        log.rows.push_back({5, {"2", "0.008000"}, {}});
    }
    uint64_t score(uint32_t unit) const override { return unit == 2 ? 12'000'000 : 0; }
    eco::jit::HotSourceTotals totals() const override { return {7, 24'000'000, 0}; }
};

// EitherSourcePoll: either source gives a unit its verdict, once; the file has both sources'
// columns and names the source of each verdict; `stop` stops both and the last poll takes the
// final counts.
void testEitherSourcePoll() {
    constexpr uint32_t kUnits = 8;
    uint64_t words[kUnits] = {};
    CountSource::Config c;
    c.counted = {1, 1, 0, 1, 1, 0, 1, 1};
    c.hotCalls = 100;
    auto fakeOwner = std::make_unique<FakeSampleSource>();
    FakeSampleSource *fake = fakeOwner.get();
    auto countOwner = std::make_unique<CountSource>(c);
    countOwner->attach(words);
    EitherSource either(std::move(fakeOwner), std::move(countOwner), kUnits);
    TEST_ASSERT(std::string(either.name()) == "both");
    TEST_ASSERT(!either.sampling() && either.sampleOff().empty());
    HotMonitor::Config mc;
    mc.units = kUnits;
    HotMonitor monitor(either, mc);   // no thread: `pollNow` on this one
    std::vector<uint32_t> told;
    monitor.setOverListener([&](uint32_t unit, uint64_t) { told.push_back(unit); });
    // Nothing before `start`.
    words[7] = 250;
    monitor.pollNow(500'000'000);
    TEST_ASSERT(told.empty());
    std::string why;
    TEST_ASSERT(either.start(why) && why.empty());
    TEST_ASSERT(either.sampling() && either.sampleOff().empty() && fake->starts == 1);
    // Round 1: the sampler names 2 and 3, the counts name 3 and 7. Unit 3 gets one verdict, the
    // sampler's (it is asked first); the sampler's units come first.
    fake->next = {{2, 12'000'000}, {3, 10'000'000}};
    words[0] = 99;
    words[2] = 5000;   // not counted: never read
    words[3] = 100;
    monitor.pollNow(1'000'000'000);
    TEST_ASSERT((told == std::vector<uint32_t>{2, 3, 7}));
    TEST_ASSERT(either.by(2) == EitherSource::By::Sample && either.by(3) == EitherSource::By::Sample);
    TEST_ASSERT(either.by(7) == EitherSource::By::Count && either.by(0) == EitherSource::By::None);
    TEST_ASSERT(either.by(kUnits) == EitherSource::By::None && either.by(UINT32_MAX) == EitherSource::By::None);
    TEST_ASSERT(either.verdictsBy(EitherSource::By::Sample) == 2 && either.verdictsBy(EitherSource::By::Count) == 1);
    TEST_ASSERT(monitor.unitsOver() == 3);
    // Round 2: the sampler names 7 again (it has its verdict by count: nothing) and 0, whose
    // count reaches the threshold in the same round: one verdict, the sampler's.
    told.clear();
    fake->next = {{7, 11'000'000}, {0, 10'000'000}, {kUnits + 3, 10'000'000}};
    words[0] = 100;
    monitor.pollNow(2'000'000'000);
    TEST_ASSERT((told == std::vector<uint32_t>{0}));
    TEST_ASSERT(either.by(0) == EitherSource::By::Sample && either.by(7) == EitherSource::By::Count);
    // Round 3: counts alone.
    told.clear();
    words[1] = 150;
    monitor.pollNow(3'000'000'000);
    TEST_ASSERT((told == std::vector<uint32_t>{1}) && either.by(1) == EitherSource::By::Count);
    TEST_ASSERT(either.verdictsBy(EitherSource::By::Sample) == 3 && either.verdictsBy(EitherSource::By::Count) == 2);
    TEST_ASSERT(monitor.unitsOver() == 5);
    TEST_ASSERT(either.score(2) == 12'000'000 && either.totals().samples == 7);
    // `stop` stops both sources; the last poll finds nothing new (unit 4 is below the threshold).
    words[4] = 7;
    either.stop();
    TEST_ASSERT(fake->stops == 1 && !either.sampling());
    told.clear();
    monitor.pollNow(4'000'000'000);
    TEST_ASSERT(told.empty() && either.count().scans() == 4);
    // The file: the sampler's pairs, the count source's, this source's; `calls` and `by` after
    // `over_s`; one row per unit either source measured.
    HotLog log;
    either.describe(log);
    const std::string text = eco::jit::formatHotCsv(log, monitor, 0, [](uint32_t) { return "cold"; });
    const std::string want =
        "# eco-run hot samples v1 period_ns=1000000 samples=7 weight=24 dropped=0 stray=0 overlaps=0 log_full=0"
        " host_s=0.002000 engine_s=0.000000 theta_ms=10 tier1_s=0.000000 detect=both hot_calls=100 counted=6"
        " scans=4 sampling=on by_sample=3 by_count=2\n"
        "unit,samples,cpu_s,state,over_s,calls,by\n"
        "0,0,0.000000,cold,2.000000,100,sample\n"
        "1,0,0.000000,cold,3.000000,150,count\n"
        "2,4,0.012000,cold,1.000000,0,sample\n"
        "3,1,0.004000,cold,1.000000,100,sample\n"
        "4,0,0.000000,cold,,7,\n"
        "5,2,0.008000,cold,,0,\n"
        "7,0,0.000000,cold,1.000000,250,count\n";
    if (text != want)
        TEST_FAIL("hot.csv of the either source:\n" + text + "expected:\n" + want);
}

// EitherSampleCannotStart: a sampling source that refuses to start leaves the source running on
// counts alone, and says so.
void testEitherSampleCannotStart() {
    constexpr uint32_t kUnits = 4;
    uint64_t words[kUnits] = {};
    CountSource::Config c;
    c.counted = {1, 1, 1, 0};
    c.hotCalls = 10;
    c.loops = true;
    auto fakeOwner = std::make_unique<FakeSampleSource>();
    FakeSampleSource *fake = fakeOwner.get();
    fake->canStart = false;
    fake->next = {{0, 1}};   // never handed over: the source did not start
    auto countOwner = std::make_unique<CountSource>(c);
    countOwner->attach(words);
    EitherSource either(std::move(fakeOwner), std::move(countOwner), kUnits);
    TEST_ASSERT(std::string(either.name()) == "both-loops");
    std::string why;
    TEST_ASSERT(either.start(why) && why.empty());   // the run goes on
    TEST_ASSERT(!either.sampling() && either.sampleOff() == "signal 61 has another handler");
    std::vector<HotVerdict> over;
    words[1] = 10;
    words[3] = 99;   // not counted
    either.poll(1, over);
    TEST_ASSERT(over.size() == 1 && over[0].unit == 1 && over[0].score == 10);
    TEST_ASSERT(either.by(1) == EitherSource::By::Count && either.by(0) == EitherSource::By::None);
    TEST_ASSERT(either.verdictsBy(EitherSource::By::Sample) == 0 && either.verdictsBy(EitherSource::By::Count) == 1);
    either.stop();
    either.stop();   // idempotent for this source; the parts take a second stop
    over.clear();
    words[2] = 10;   // reached after the last periodic scan: the final poll takes it
    either.poll(2, over);
    TEST_ASSERT(over.size() == 1 && over[0].unit == 2);
    HotLog log;
    either.describe(log);
    std::map<std::string, std::string> pairs(log.pairs.begin(), log.pairs.end());
    TEST_ASSERT(pairs["detect"] == "both-loops" && pairs["sampling"] == "off");
    TEST_ASSERT(pairs["by_sample"] == "0" && pairs["by_count"] == "2");
    TEST_ASSERT((log.tailColumns == std::vector<std::string>{"calls", "by"}));
    TEST_ASSERT(log.rows.size() == 2 && log.rows[0].unit == 1 && log.rows[1].unit == 2);
    TEST_ASSERT((log.rows[0].tail == std::vector<std::string>{"10", "count"}));
}

// A handler of somebody else's on the sample signal.
void foreignSampleHandler(int) {}

// One hour in nanoseconds: a theta no unit reaches, so the sampler runs and gives no verdict.
constexpr uint64_t kNeverNs = 3'600'000ull * 1'000'000;

// EngineBoth: tiering on, detector both, neither threshold in reach: the sampler's handler and
// timer are used and tier-0 code counts, the unit log names the detector, and hot.csv has both
// sources' columns with the exact counts and no verdict.
void testEngineBoth() {
    for (TierDetect detect : {TierDetect::Both, TierDetect::BothLoops}) {
        inChild([detect] {
            const bool loops = detect == TierDetect::BothLoops;
            LoadOptions o = countOptions(detect, kNever);
            o.tierHotNs = kNeverNs;
            const std::string prefix = unitLogPrefix();
            CHILD_CHECK(!prefix.empty());
            setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
            LOAD_OR_FAIL(p, kFixture, o);
            LazyEngine &e = *p->engine;
            CHILD_CHECK(p->tier == TierPolicy::On && e.tierDetect() == detect);
            CHILD_CHECK(e.hotSource() && std::string(e.hotSource()->name()) == (loops ? "both-loops" : "both"));
            CHILD_CHECK(e.eitherSource() && !e.eitherSource()->sampling());
            CHILD_CHECK(e.unitCounting(unitOf(e, "leaf")) ==
                        (loops ? UnitCounting::EntriesAndLoops : UnitCounting::Entries));
            CHILD_CHECK(!HotSampler::handlerInstalled());
            e.markMainStarted();
            CHILD_CHECK(e.hotMonitor() && e.hotMonitor()->running());
            CHILD_CHECK(HotSampler::handlerInstalled() && e.eitherSource()->sampling());
            CHILD_CHECK(e.tierSamplingOffDetail().empty() && e.tierPolicy() == TierPolicy::On);
            CHILD_CHECK(p->entry() == kFixtureResult);
            p->finishForExit();
            CHILD_CHECK(!e.eitherSource()->sampling() && !e.hotMonitor()->running());
            const LazyTotals t = p->lazyTotals();
            CHILD_CHECK(t.tierPolicy == 1 && t.tierPublished == 0 && e.tierUnitsOver() == 0);
            const std::vector<std::string> events = splitOn(readFile(prefix + ".events.csv"), '\n');
            CHILD_CHECK(events[0].find(std::string(" tier_detect=") + (loops ? "both-loops" : "both") +
                                       " tier_hot_calls=" + std::to_string(kNever)) != std::string::npos);
            uint32_t counterRows = 0;
            for (const std::string &line : splitOn(readFile(prefix + ".objects.csv"), '\n'))
                counterRows += splitOn(line, ',')[0] == "counters";
            CHILD_CHECK(counterRows == 1);
            const std::vector<std::string> hot = splitOn(readFile(prefix + ".hot.csv"), '\n');
            CHILD_CHECK(hot.size() >= 3);
            CHILD_CHECK(hot[0].find(" theta_ms=3.6e+06 ") != std::string::npos);
            CHILD_CHECK(hot[0].find(std::string(" detect=") + (loops ? "both-loops" : "both") + " hot_calls=" +
                                    std::to_string(kNever) + " counted=") != std::string::npos);
            CHILD_CHECK(hot[0].find(" sampling=on by_sample=0 by_count=0") != std::string::npos);
            CHILD_CHECK(hot[1] == "unit,samples,cpu_s,state,over_s,calls,by");
            std::map<uint32_t, std::string> calls;
            for (size_t k = 2; k < hot.size(); ++k) {
                if (hot[k].empty()) continue;
                const std::vector<std::string> c = splitOn(hot[k], ',');
                CHILD_CHECK(c.size() == 7 && c[4].empty() && c[6].empty());
                calls[(uint32_t)std::stoul(c[0])] = c[5];
            }
            CHILD_CHECK(calls[unitOf(e, "leaf")] == "1000" && calls[unitOf(e, "even")] == "6");
            if (loops) {
                // main's own loops count too
                CHILD_CHECK(std::stoull(calls[unitOf(e, "spin")]) >= 5 + 5 * 99);
                CHILD_CHECK(std::stoull(calls[unitOf(e, "eco_main")]) >= 1);
            } else {
                CHILD_CHECK(calls[unitOf(e, "spin")] == "5" && calls[unitOf(e, "eco_main")] == "1");
            }
            return 0;
        });
    }
}

// BothSamplerCannotStart: somebody else's handler on the sample signal when main starts. The
// sampler refuses, the run goes on with counting alone and tiers by count.
void testBothSamplerCannotStart() {
    inChild([] {
        LoadOptions o = countOptions(TierDetect::Both, 1);
        unsetenv("ECO_JIT_UNIT_MAX_OPS");
        o.tierHotNs = kNeverNs;
        o.tierCountScanNs = 60ull * 1000 * 1000 * 1000;
        o.tierDrainLimit = 120s;
        const std::string prefix = unitLogPrefix();
        CHILD_CHECK(!prefix.empty());
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        LOAD_OR_FAIL(p, kPairFixture, o);
        LazyEngine &e = *p->engine;
        CHILD_CHECK(p->tier == TierPolicy::On && e.eitherSource());
        struct sigaction foreign;
        std::memset(&foreign, 0, sizeof foreign);
        foreign.sa_handler = &foreignSampleHandler;
        sigemptyset(&foreign.sa_mask);
        CHILD_CHECK(sigaction(eco::jit::kTierSampleSignal, &foreign, nullptr) == 0);
        const auto actionBefore = sampleSignalAction();
        const uint32_t u = unitOf(e, "eco_main");
        e.markMainStarted();
        // Tiering stays on; the monitor runs; only the sampler is off, with its own words.
        CHILD_CHECK(e.tierPolicy() == TierPolicy::On && e.tierOff() == eco::jit::TierOff::None);
        CHILD_CHECK(e.hotMonitor()->running() && !e.eitherSource()->sampling());
        CHILD_CHECK(e.tierSamplingOffDetail() == "signal 61 has another handler");
        CHILD_CHECK(e.tierOffDetail().empty());
        CHILD_CHECK(p->entry() == 3);
        p->finishForExit();
        CHILD_CHECK(sampleSignalAction() == actionBefore);   // the foreign handler was left alone
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierSamples == 0 && t.tierQueued == 1 && t.tierPublished == 1);
        CHILD_CHECK(e.eitherSource()->by(u) == EitherSource::By::Count && e.tierState(u) == TierState::Hot);
        const std::vector<std::string> hot = splitOn(readFile(prefix + ".hot.csv"), '\n');
        CHILD_CHECK(hot.size() >= 3);
        CHILD_CHECK(hot[0].find(" sampling=off by_sample=0 by_count=1") != std::string::npos);
        bool found = false;
        for (size_t k = 2; k < hot.size(); ++k) {
            const std::vector<std::string> c = splitOn(hot[k], ',');
            if (c.size() == 7 && c[0] == std::to_string(u))
                found = c[3] == "hot" && !c[4].empty() && c[5] == "7" && c[6] == "count";
        }
        CHILD_CHECK(found);
        return 0;
    });
}

// BothDrainTakesFinalCount: DrainTakesFinalCount with the sampler running beside the counters.
// The drain stops both sources first: the sample timer is gone before the scheduler closes, and
// the final round takes the counts before the drain waits.
void testBothDrainTakesFinalCount() {
    for (const uint64_t threshold : {uint64_t(1), kNever}) {
        inChild([threshold] {
            LoadOptions o = countOptions(TierDetect::Both, threshold);
            unsetenv("ECO_JIT_UNIT_MAX_OPS");
            o.tierHotNs = kNeverNs;
            o.tierCountScanNs = 60ull * 1000 * 1000 * 1000;
            o.tierDrainLimit = 120s;
            LOAD_OR_FAIL(p, kPairFixture, o);
            LazyEngine &e = *p->engine;
            const uint32_t u = unitOf(e, "eco_main");
            e.markMainStarted();
            CHILD_CHECK(e.eitherSource()->sampling() && HotSampler::handlerInstalled());
            CHILD_CHECK(p->entry() == 3);
            CHILD_CHECK(e.hotMonitor()->overAt(u) == 0);   // no scan yet
            p->finishForExit();
            CHILD_CHECK(!e.eitherSource()->sampling());
            const LazyTotals t = p->lazyTotals();
            CHILD_CHECK(e.counterPage()->read(u) == 7);
            if (threshold == 1) {
                CHILD_CHECK(e.hotMonitor()->overAt(u) != 0);
                CHILD_CHECK(e.eitherSource()->by(u) == EitherSource::By::Count);
                CHILD_CHECK(t.tierQueued == 1 && t.tierPublished == 1);
            } else {
                CHILD_CHECK(e.hotMonitor()->overAt(u) == 0);
                CHILD_CHECK(e.eitherSource()->by(u) == EitherSource::By::None);
                CHILD_CHECK(t.tierQueued == 0 && t.tierPublished == 0);
            }
            return 0;
        });
    }
}

// TierUpByEither: the program of TierUpByCount under the either detector, once with only the
// count in reach (the sampler's theta is an hour) and once with only the sampler's theta in
// reach (the count threshold is the largest). Each time `f`'s unit tiers up while main calls it,
// by the source that could see it. Bounded by the program's 3 x 10^8 calls, never by a time.
int tierUpByEither(TierDetect detect, bool bySample) {
    LoadOptions o = countOptions(detect, bySample ? kNever : 1000);
    o.tierHotNs = bySample ? 1'000'000ull : kNeverNs;
    o.publishHooks.push_back([](uint32_t unit, int tier, uint64_t lo, uint64_t hi) {
        if (tier == 1 && unit == gTierUp.unit.load()) {
            gTierUp.hotHi.store(hi, std::memory_order_release);
            gTierUp.hotLo.store(lo, std::memory_order_release);
        }
    });
    LOAD_OR_FAIL(p, kTierUpProgram, o);
    LazyEngine &e = *p->engine;
    const uint32_t f = unitOf(e, "f");
    gTierUp.unit.store(f);
    CHILD_CHECK(e.unitCounting(f) != UnitCounting::None && e.eitherSource());
    auto globals = e.jit().lookupAll({"stop", "probe_ptr"});
    CHILD_CHECK(!!globals);
    gTierUp.stop.store(reinterpret_cast<int64_t *>((*globals)[0]));
    *reinterpret_cast<void (**)(int64_t)>((*globals)[1]) = &ecoCountTestProbe;
    e.markMainStarted();
    CHILD_CHECK(e.eitherSource()->sampling());
    const int64_t calls = p->entry();
    p->finishForExit();
    const LazyTotals t = p->lazyTotals();
    std::fprintf(stderr, "  %s by %s: %lld calls of f before tier-1 code ran, count %llu, %llu samples\n",
                 e.hotSource()->name(), eitherByName(e.eitherSource()->by(f)), (long long)calls,
                 (unsigned long long)e.counterPage()->read(f), (unsigned long long)t.tierSamples);
    CHILD_CHECK(calls < 300000000);
    CHILD_CHECK(gTierUp.tier1Calls.load() >= 1);
    CHILD_CHECK(t.tierPublished >= 1 && e.tierState(f) == TierState::Hot);
    CHILD_CHECK(e.hotMonitor()->overAt(f) != 0);
    if (bySample) {
        CHILD_CHECK(e.eitherSource()->by(f) == EitherSource::By::Sample && t.tierSamples >= 1);
        CHILD_CHECK(e.eitherSource()->verdictsBy(EitherSource::By::Count) == 0);
    } else {
        CHILD_CHECK(e.eitherSource()->by(f) == EitherSource::By::Count);
        CHILD_CHECK(e.counterPage()->read(f) >= 1000);
        CHILD_CHECK(e.eitherSource()->verdictsBy(EitherSource::By::Sample) == 0);
    }
    return 0;
}

void testTierUpByEither() {
    inChild([] { return tierUpByEither(TierDetect::Both, /*bySample=*/false); });
    inChild([] { return tierUpByEither(TierDetect::Both, /*bySample=*/true); });
    inChild([] { return tierUpByEither(TierDetect::BothLoops, /*bySample=*/false); });
}

#endif   // Linux x86-64

}  // namespace

void registerJitCountTests(Testing::TestSuite &suite) {
#if defined(__linux__) && defined(__x86_64__)
    suite.add(Testing::TestCase("JitCount/ObjectHasCounter", testObjectHasCounter));
    suite.add(Testing::TestCase("JitCount/UncountedObjectUnchanged", testUncountedObjectUnchanged));
    suite.add(Testing::TestCase("JitCount/GcReportUnchanged", testGcReportUnchanged));
    suite.add(Testing::TestCase("JitCount/RefusedRequests", testRefusedRequests));
    suite.add(Testing::TestCase("JitCount/CounterPage", testCounterPage));
    suite.add(Testing::TestCase("JitCount/CountSourcePoll", testCountSourcePoll));
    suite.add(Testing::TestCase("JitCount/EngineCounts", testEngineCounts));
    suite.add(Testing::TestCase("JitCount/NoCountersWhenSample", testNoCountersWhenSample));
    suite.add(Testing::TestCase("JitCount/ForeignCounterRefused", testForeignCounterRefused));
    suite.add(Testing::TestCase("JitCount/HotObjectWithCounterRefused", testHotObjectWithCounterRefused));
    suite.add(Testing::TestCase("JitCount/TierUpByCount", testTierUpByCount));
    suite.add(Testing::TestCase("JitCount/DrainTakesFinalCount", testDrainTakesFinalCount));
    suite.add(Testing::TestCase("JitCount/LoopCounter", testLoopCounter));
    suite.add(Testing::TestCase("JitCount/EitherSourcePoll", testEitherSourcePoll));
    suite.add(Testing::TestCase("JitCount/EitherSampleCannotStart", testEitherSampleCannotStart));
    suite.add(Testing::TestCase("JitCount/EngineBoth", testEngineBoth));
    suite.add(Testing::TestCase("JitCount/BothSamplerCannotStart", testBothSamplerCannotStart));
    suite.add(Testing::TestCase("JitCount/BothDrainTakesFinalCount", testBothDrainTakesFinalCount));
    suite.add(Testing::TestCase("JitCount/TierUpByEither", testTierUpByEither));
#else
    (void)suite;
#endif
}
