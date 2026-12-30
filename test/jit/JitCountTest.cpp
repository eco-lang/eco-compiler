// Tiered `eco-run` finds the units worth compiling again by counting. The first, quick code of a unit (tier 0) adds 1
// to an 8-byte word of memory each time one of the unit's functions is entered, and in one form also each time a loop
// goes round, and a monitor thread compares the words with a threshold. A wrong count would tier the wrong units, and
// a counter that leaked into other code would change objects that are cached and shared. A program can still
// compute the right result with either fault, so a test of results alone could miss them.
//
// A unit is a group of functions that the JIT lowers and links together. Tier 1 is the second, better code of a unit.
// `EcoTiering.h` describes the detectors, `EcoUnitCounters.h` the words and the sources that read them.
//
// The programs are small LLVM-dialect modules in this file: `kFixture`, whose functions are entered a known number of
// times, `kPairFixture`, a unit of three functions, and `kTierUpProgram`, which calls a function until its tier-1 code
// runs. `testGcReportUnchanged` also reads three modules from the repository. `countOptions` gives the settings most
// loads start from. A threshold of `kNever` is one that no unit reaches. `FakeSampleSource` stands in for the sampler
// where no signal is wanted.
//
// An engine reserves state of the whole process, so every case that loads a program does so in a forked child. The
// four cases that load none (`CounterPage`, `CountSourcePoll`, `EitherSourcePoll` and `EitherSampleCannotStart`) run in
// the test process and start no thread.
//
// What the tests establish:
//
// - `ObjectHasCounter`: a counted object leaves one more symbol undefined than an uncounted one, its unit's counter,
//   and the words hold the exact number of entries, also for a unit of several functions.
// - `UncountedObjectUnchanged`: without counting, objects name no counter, the cache key has no line for it, and
//   lowering twice gives the same bytes.
// - `GcReportUnchanged`: counting does not change what an object reports about functions that never collect garbage.
// - `RefusedRequests`: a request for a tier-1 object or for the data unit is refused if it asks for counting.
// - `CounterPage`: the layout of the words, their pages' protection across links, and the failure in a small slab.
// - `CountSourcePoll`: which units `CountSource::poll` reports, and what the source logs.
// - `EngineCounts`: the exact counts in the unit log of a whole run, which uses no signal.
// - `NoCountersWhenSample`: a run that only samples has no counters, and links the same objects as one without tiering.
// - `ForeignCounterRefused` and `HotObjectWithCounterRefused`: the engine refuses a tier-0 object that names a counter
//   other than its unit's own, and a tier-1 object that names its unit's.
// - `TierUpByCount`: a unit found hot by its count gets tier-1 code while the program runs, with both linkers.
// - `DrainTakesFinalCount`: counts reached just before the program ends are still acted on.
// - `LoopCounter`: loop iterations count under `CountLoops` and not under `Count`.
// - `EitherSourcePoll` and `EitherSampleCannotStart`: how `EitherSource` joins a sampling and a counting source.
// - `EngineBoth`, `BothSamplerCannotStart`, `BothDrainTakesFinalCount` and `TierUpByEither`: the engine with a
//   detector that both samples and counts.
//
// No case compares how long two things took. The tier-up cases are bounded by a number of calls, and the cases that
// drain, which means waiting at the exit for the queued tier-1 work, allow 120 s for it. Some cases do rely on a very
// short program ending before the monitor scans or before a unit reaches tier 1: see `testDrainTakesFinalCount` and
// `testLoopCounter`.
//
// Among what is not tested in this file: a `naked` function, a unit too large to tier, the lower threshold that
// `CountSource::setLowBar` gives, and counting together with loop swapping or call-target profiling.
//
// Tiering exists only on Linux x86-64. Elsewhere no case is registered.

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

/// Makes the enclosing function return 1, after printing the condition and its line on stderr, if `cond` is false.
///
/// It is for functions that return `int`, where 0 means success: the scenarios of `inChild` and their helpers. It is a
/// macro because it returns from the function it is used in. A lambda with it returns from the lambda only.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if defined(__linux__) && defined(__x86_64__)   // tiering, and so counting, works only there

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

/// Runs `scenario` in a forked child, and fails the test unless the child exits with 0, which is `scenario`'s result.
///
/// The failure message has what the child wrote to stderr. If the child succeeds, that text is dropped.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

/// What `main` of `kFixture` returns: the 1,000 calls of `leaf`, five sums of 0 to 99 from `spin`, 1 from `even` and 42
/// from `vsum`.
constexpr int64_t kFixtureResult = 1000 + 5 * 4950 + 1 + 42;
/// A program whose functions are entered a known number of times in one run of `main`.
///
/// `leaf` is entered 1,000 times. `spin` is entered 5 times, and each call goes round its loop 100 times. `even` and
/// `odd` call each other, and are entered 6 and 5 times. `vsum` has a vector parameter, so its unit is pinned: it
/// cannot be compiled on a first call, never tiers and never counts. `main` is entered once, and has loops of 1,000 and
/// 5 iterations. The counts are per function only if each is a unit of its own, as `countOptions` arranges.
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

/// A program that is one unit of three functions when units may hold 1024 ops: `main` calls `a` three times, and `a`
/// calls `b`. The unit is entered 1 + 3 + 3 times, and `main` returns 3.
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

/// A program that runs until tier-1 code of its function `f` runs. `main` calls `f` in a loop, and returns the number
/// of calls.
///
/// The loop ends when `@stop` is not 0, or after 3 x 10^8 calls. Each call of `f` calls the function whose address is
/// in `@probe_ptr`. The test must store that address before `main` runs, and the probe sets `@stop` (see
/// `ecoCountTestProbe`).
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

/// The largest counting threshold a load accepts. No program here reaches it, so no unit is found hot by its
/// count.
constexpr uint64_t kNever = eco::jit::kTierHotCallsMax;

/// Returns options for a load at level 0 that tiers, with the detector `detect` and the counting threshold `hotCalls`,
/// where 0 stands for the default threshold. Speculation, which lowers units on spare compile threads before anything
/// calls them, is off.
///
/// It changes the environment of the process, so it is called only in a forked child. `ECO_JIT_UNIT_MAX_OPS=0` makes
/// each function a unit of its own, which a caller can undo by unsetting it before the load. `ECO_RUN_TIER`,
/// `ECO_RUN_TIER_HOT_MS`, `ECO_CALL_CENSUS` and `ECO_RUN_UNIT_LOG` are removed. `ECO_JIT_EAGER` is not, and a value of
/// 1 would turn tiering off.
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

/// Loads the MLIR module in `text` with the options `o`, up to the point where its `main` can be entered.
llvm::Expected<eco::jit::LinkedProgram> load(const std::string &text, const LoadOptions &o) {
    return eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(text, "count"), o);
}

/// Declares `p` as the program loaded from `text` with the options `o`. If the load fails, prints the error on stderr
/// and makes the enclosing function return 1. It expands to several statements.
#define LOAD_OR_FAIL(p, text, o)                                                       \
    auto p = load(text, o);                                                            \
    if (!p) {                                                                          \
        std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());     \
        return 1;                                                                      \
    }

/// Returns the number of the unit that holds the function `name`. The function must exist: for an unknown name the
/// result is the unit of the plan's first function. The engine calls the program's `main` `eco_main`.
uint32_t unitOf(const LazyEngine &e, const std::string &name) {
    return e.plan().index.functions[e.plan().index.byName.lookup(name)].unit;
}

/// Returns the contents of the file at `path`, or an empty string if it cannot be opened.
std::string readFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/// Returns the parts of `s` between the characters `c`, empty ones included. The result has at least one part, so its
/// first element always exists.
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

/// Makes a new directory under `/tmp` and returns a prefix in it for the files of a unit log, or an empty string if
/// that fails. Nothing removes the directory.
std::string unitLogPrefix() {
    char dir[] = "/tmp/eco-count-XXXXXX";
    return mkdtemp(dir) ? std::string(dir) + "/u" : std::string();
}

/// Adds the names of the symbols of `object` to `defined` or `undefined`, whichever applies. Symbols without a name are
/// left out. Returns false if the object cannot be read, and the sets may then hold some of the names.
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

/// Lowers unit `u` of `e` at tier 0, by the engine's own request for it but with the counting form `counting`. Nothing
/// is linked.
llvm::Expected<eco::LoweredUnit> lowerWith(LazyEngine &e, uint32_t u, UnitCounting counting) {
    auto m = e.buildUnitModule(u);
    if (!m) return m.takeError();
    eco::UnitRequest r = e.request(u);
    r.counting = counting;
    return eco::lowerUnitModule(**m, r);
}

/// Returns the lines that `r` contributes to the key under which the unit's object is cached.
std::string keyLines(const eco::UnitRequest &r) {
    std::string out;
    eco::jit::appendUnitRequestKey(r, out);
    return out;
}

/// Returns whether two reports agree on the functions defined, on those marked as never collecting garbage, and on the
/// functions declared to be so.
bool sameReport(const eco::GcLeafPartitionReport &a, const eco::GcLeafPartitionReport &b) {
    return a.allDefs == b.allDefs && a.stampedDefs == b.stampedDefs && a.leafDecls == b.leafDecls;
}

/// Checks the symbols of counted objects, and the counts after a run.
///
/// For the units of `leaf`, `even` and `spin`, the engine's request counts entries. The counted object defines the same
/// symbols as the uncounted one and leaves the same ones undefined, and one more: the counter named after the unit's
/// head, its first function. `externalNames` has that name once, and the uncounted unit's has it not at all.
///
/// The words of the three are 0 before `main`. After it they hold the exact number of entries, as do those of `odd` and
/// `main`, and after a second run those of the three hold twice that. The pinned `vsum` is not counted. Nothing tiers
/// and no sample is taken.
///
/// A second program shows that a unit of three functions has one word, which is increased by the entries to each.
void testObjectHasCounter() {
    inChild([] {
        LoadOptions o = countOptions(TierDetect::Count, kNever);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t leaf = unitOf(e, "leaf"), even = unitOf(e, "even"), spin = unitOf(e, "spin");
        const uint32_t mainU = unitOf(e, "eco_main"), vsum = unitOf(e, "vsum");
        const uint32_t odd = unitOf(e, "odd");
        CHILD_CHECK(even != odd);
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
        CHILD_CHECK(!e.tierEligible(vsum) && e.unitCounting(vsum) == UnitCounting::None);
        CHILD_CHECK(e.request(vsum).counting == UnitCounting::None && page->read(vsum) == 0);
        CHILD_CHECK(p->entry() == kFixtureResult);
        CHILD_CHECK(page->read(leaf) == 2000 && page->read(even) == 12 && page->read(spin) == 10);
        p->finishForExit();
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierPublished == 0 && t.tierQueued == 0 && t.tierSamples == 0);
        return 0;
    });
    inChild([] {
        LoadOptions o = countOptions(TierDetect::Count, kNever);
        setenv("ECO_JIT_UNIT_MAX_OPS", "1024", 1);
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

/// Checks that a run without tiering has no trace of counting, for each unit of `kFixture` but the data unit: the
/// request does not count, its key lines do not mention counting, two lowerings give the same bytes, and no symbol or
/// external name is a counter.
///
/// Also checks that a request that counts has the key line `counting=entries` or `counting=entries+loops`, that the key
/// lines of the three forms differ, and that two counted lowerings of the unit of `even` give the same bytes.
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
        eco::UnitRequest r = e.request(unitOf(e, "leaf"));
        const std::string none = keyLines(r);
        r.counting = UnitCounting::Entries;
        const std::string entries = keyLines(r);
        r.counting = UnitCounting::EntriesAndLoops;
        const std::string loops = keyLines(r);
        CHILD_CHECK(entries.find("\ncounting=entries\n") != std::string::npos);
        CHILD_CHECK(loops.find("\ncounting=entries+loops\n") != std::string::npos);
        CHILD_CHECK(none != entries && entries != loops && none != loops);
        auto c1 = lowerWith(e, unitOf(e, "even"), UnitCounting::Entries);
        auto c2 = lowerWith(e, unitOf(e, "even"), UnitCounting::Entries);
        CHILD_CHECK(c1 && c2 && c1->object->getBuffer() == c2->object->getBuffer());
        return 0;
    });
}

/// Checks that counting does not change an object's report about gc-leaf functions, those that never collect garbage.
///
/// The report is what the engine relies on when it links code that assumes a callee cannot collect. For each unit that
/// may tier, in `kFixture` and in three modules from the repository, both counting forms must give the report, the
/// bodies and the `abiStable` of the uncounted lowering. At least five units of `kFixture` and one of each other module
/// are compared. The case does not check that the reports have any entries.
void testGcReportUnchanged() {
    for (const char *path : {"", "test/codegen/closure_higher_order.mlir", "test/eco-run/mlir/init_globals_gc.mlir",
                             "test/codegen/call_indirect_many_captured.mlir"}) {
        const std::string file = path;
        inChild([file] {
            LoadOptions o = countOptions(TierDetect::Sample, 0);
            o.tier = TierPolicy::Off;
            if (!file.empty())   // the modules from files use units of several functions
                setenv("ECO_JIT_UNIT_MAX_OPS", "1024", 1);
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

/// Checks that `lowerUnitModule` refuses both counting forms for a tier-1 object and for the data unit, with an error
/// that names the rule, and that `hotUnitRequestFor` and `dataUnitRequest` make requests that do not count.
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
            CHILD_CHECK(hot.counting == UnitCounting::None);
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

/// Checks `CounterPage` on a slab of its own, without an engine.
///
/// The words are 8 bytes apart from the start of the slab, begin as 0, and can be written directly. Reading a unit that
/// does not exist gives 0. After each of three links, packed, on fresh pages and packed again, the slab's record shows
/// the pages still read-write and never used for code, and a word can still be written. The code of the links lies
/// above the pages. A slab that is too small gives no page and the slab's own error text, and none of it is used.
///
/// The case assumes pages of 4,096 bytes.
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
    // Ordinary stores, as counted code makes them.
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
        *reinterpret_cast<uint64_t *>(page->address(7)) += 1;
    }
    TEST_ASSERT(page->read(7) == 44);
    auto small = eco::jit::CodeSlab::create(16 * 1024);
    TEST_ASSERT(!!small);
    std::string full;
    TEST_ASSERT(CounterPage::create(**small, 10000, full) == nullptr);
    TEST_ASSERT(full.rfind(eco::jit::CodeSlab::kExhaustedPrefix, 0) == 0);
    TEST_ASSERT((*small)->usedBytes() == 0);
}

/// Checks `CountSource` by calling `poll` directly, on words that the test writes.
///
/// A poll reports nothing before `start` or before the words are attached. After that it reports, in the order of their
/// numbers, the counted units whose word is at least the threshold, each once however far its count goes on. A unit
/// that is not counted is not reported, and its score is 0. The log has the source's settings and the count of each
/// counted unit whose word is not 0. The source keeps no sample totals.
///
/// A second source, with a threshold of 1 and named for counting loops, reports a unit at its first entry.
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
    words[0] = 1000;
    source.poll(1, over);
    TEST_ASSERT(over.empty() && source.scans() == 0);
    TEST_ASSERT(source.start(why) && why.empty());
    source.poll(2, over);
    TEST_ASSERT(over.empty() && source.scans() == 0 && source.score(0) == 0);
    source.attach(words);
    words[0] = 99;
    words[2] = 5000;   // not a counted unit
    words[3] = 100;    // exactly the threshold
    words[7] = 250;
    words[4] = 7;
    source.poll(3, over);
    TEST_ASSERT(over.size() == 2 && source.scans() == 1);
    TEST_ASSERT(over[0].unit == 3 && over[0].score == 100);
    TEST_ASSERT(over[1].unit == 7 && over[1].score == 250);
    TEST_ASSERT(source.verdicts() == 2);
    words[3] = 100000;
    words[0] = 100;
    over.clear();
    source.poll(4, over);
    TEST_ASSERT(over.size() == 1 && over[0].unit == 0 && over[0].score == 100);
    over.clear();
    source.poll(5, over);
    TEST_ASSERT(over.empty() && source.scans() == 3);
    TEST_ASSERT(source.score(3) == 100000 && source.score(2) == 0 && source.score(99) == 0);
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

/// Returns the process's handler for the sample signal and its flags, to compare with those at another time. The signal
/// mask of the action is not included.
std::pair<void *, int> sampleSignalAction() {
    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sigaction(eco::jit::kTierSampleSignal, nullptr, &sa);
    return {reinterpret_cast<void *>(sa.sa_sigaction), sa.sa_flags};
}

/// Checks a whole run that counts entries and in which no unit reaches the threshold.
///
/// The engine uses a source named "count", and its monitor runs once `main` is marked as started. The run leaves the
/// handler of the sample signal as it was, takes no sample and tiers nothing. In the unit log, the first line of
/// `events.csv` names the detector and the threshold, `objects.csv` has one row for the counters, with no code and with
/// the size of the pages as data, and `hot.csv` has the exact counts of `leaf`, `even`, `spin` and `main`, marks each
/// listed unit as cold, and has no row for the pinned `vsum`.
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
        CHILD_CHECK(sampleSignalAction() == actionBefore);
        const LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.tierPolicy == 1 && t.tierSamples == 0 && t.tierSampledNs == 0 && t.tierPublished == 0);
        CHILD_CHECK(e.tierUnitsOver() == 0);
        const std::vector<std::string> events = splitOn(readFile(prefix + ".events.csv"), '\n');
        CHILD_CHECK(events[0].find(" tier=on ") != std::string::npos);
        CHILD_CHECK(events[0].find(" tier_detect=count tier_hot_calls=" + std::to_string(kNever)) != std::string::npos);
        uint32_t counterRows = 0;
        for (const std::string &line : splitOn(readFile(prefix + ".objects.csv"), '\n')) {
            const std::vector<std::string> c = splitOn(line, ',');
            if (c[0] != "counters") continue;
            ++counterRows;
            CHILD_CHECK(c.size() == 8 && c[3] == "0" && c[5] == std::to_string(e.counterPage()->bytes()));
        }
        CHILD_CHECK(counterRows == 1);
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

/// Returns the rows of the unit log's `objects.csv` that describe a code or data unit, each as
/// `<kind>,<unit>,<sha256>` and sorted. `prefix` is that of the log. Sets `counterRows` to the number of rows for
/// counters.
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

/// Checks that a run that finds hot units by sampling alone has no counters. The default detector counts, so the case
/// selects `Sample`.
///
/// `kFixture` runs once without tiering and once with it. In both, no unit's request counts, there is no counter page,
/// the counter of `leaf` is not a symbol of the program, and the unit log does not name a detector or list counters.
/// The two runs log the same units and data objects with the same hashes. The sampling threshold is an hour of
/// CPU time, which no unit reaches.
void testNoCountersWhenSample() {
    inChild([] {
        std::vector<std::string> hashes[2];
        for (int tiered = 0; tiered < 2; ++tiered) {
            LoadOptions o = countOptions(TierDetect::Sample, 0);
            o.tier = tiered ? TierPolicy::On : TierPolicy::Off;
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

/// Checks that `linkAndPublish` refuses a tier-0 object whose external names hold a counter that is not its unit's own.
///
/// The name is added to the list of a correct object. Three are tried: the counter of another unit, one that belongs to
/// no unit, and that of the pinned `vsum`, which does not count. Each time the error says that nothing stayed linked
/// and names the rule. The program then runs, and the unit of `leaf`, refused twice, counts exactly.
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
        CHILD_CHECK(refused(leaf, UnitCounting::Entries, std::string(eco::kUnitCounterPrefix) + "spin") == 0);
        CHILD_CHECK(refused(leaf, UnitCounting::None, std::string(eco::kUnitCounterPrefix) + "nobody") == 0);
        CHILD_CHECK(refused(vsum, UnitCounting::None, std::string(eco::kUnitCounterPrefix) + "vsum") == 0);
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kFixtureResult);
        CHILD_CHECK(e.counterPage()->read(leaf) == 1000);
        p->finishForExit();
        return 0;
    });
}

/// Checks that `publishHot` refuses a tier-1 object whose external names hold a counter. The name tried is the unit's
/// own.
///
/// The same lowering without the added name names no counter and is published. A second run of `main` then leaves the
/// count of `leaf` as it was, so its tier-1 code does not count.
void testHotObjectWithCounterRefused() {
    inChild([] {
        LoadOptions o = countOptions(TierDetect::Count, kNever);
        LOAD_OR_FAIL(p, kFixture, o);
        LazyEngine &e = *p->engine;
        const uint32_t leaf = unitOf(e, "leaf");
        e.markMainStarted();
        CHILD_CHECK(p->entry() == kFixtureResult);   // so `leaf` is published, as `publishHot` requires
        // The module is made with the split facts of the run's own level, not with those of tier 1 as in a real
        // tier-up.
        auto lowerHot = [&]() -> llvm::Expected<eco::LoweredUnit> {
            auto m = e.buildUnitModule(leaf);
            if (!m) return m.takeError();
            return eco::lowerUnitModule(**m, eco::hotUnitRequestFor(e.plan(), leaf, e.request(leaf).lowering));
        };
        // `publishHot` must not be called on the thread that runs the program.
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
        auto good = lowerHot();
        CHILD_CHECK(!!good);
        for (const std::string &n : good->externalNames) CHILD_CHECK(n.rfind(eco::kUnitCounterPrefix, 0) != 0);
        const std::string ok = publish(std::move(*good));
        if (!ok.empty()) {
            std::fprintf(stderr, "publishHot: %s\n", ok.c_str());
            return 1;
        }
        const uint64_t before = e.counterPage()->read(leaf);
        CHILD_CHECK(before == 1000);
        CHILD_CHECK(p->entry() == kFixtureResult);
        CHILD_CHECK(e.counterPage()->read(leaf) == before);
        p->finishForExit();
        return 0;
    });
}

/// What the probe of `kTierUpProgram` needs to know, and what it has seen.
///
/// The test fills it in, the publication hook does so on a compile thread, and the probe reads it on the thread that
/// runs the program.
struct TierUp {
    /// The addresses of the tier-1 code of `f`'s unit, from `hotLo` up to but not including `hotHi`. Both are 0 until
    /// it is published, and `hotHi` is set first.
    std::atomic<uint64_t> hotLo{0}, hotHi{0};
    std::atomic<uint32_t> unit{UINT32_MAX};        ///< The unit of `f`, or `UINT32_MAX` before the load.
    /// The program's `@stop`, or null before the load. Not owned. It is valid as long as the program's engine.
    std::atomic<int64_t *> stop{nullptr};
    std::atomic<uint64_t> tier1Calls{0};           ///< How many calls of the probe came from the tier-1 code.
};
/// The one `TierUp` of the process. Each case that uses it runs in a forked child, and so starts with a fresh one.
TierUp gTierUp;

/// Ends the loop of `kTierUpProgram` if it was called from the tier-1 code of `f`, and otherwise does nothing.
///
/// `f` calls it through `@probe_ptr`. Its return address tells which code of `f` made the call.
extern "C" void ecoCountTestProbe(int64_t) {
    const uint64_t ret = reinterpret_cast<uint64_t>(__builtin_return_address(0));
    const uint64_t lo = gTierUp.hotLo.load(std::memory_order_acquire);
    if (lo != 0 && ret >= lo && ret < gTierUp.hotHi.load(std::memory_order_acquire)) {
        gTierUp.tier1Calls.fetch_add(1, std::memory_order_relaxed);
        if (int64_t *stop = gTierUp.stop.load())
            __atomic_store_n(stop, 1, __ATOMIC_RELAXED);
    }
}

/// Runs `kTierUpProgram` with `linker`, the detector `detect`, which must count without sampling, and a threshold of
/// 1,000. Returns 0 if the checks hold, and otherwise 1. It must run in a forked child.
///
/// It checks that tier-1 code of `f` called the probe before the limit of calls, that the unit of `f` was found hot and
/// is at tier 1, that its count is at least the threshold and no more than the number of calls, and that no sample was
/// taken and the handler of the sample signal is as it was.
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
    CHILD_CHECK(calls < 300000000);
    CHILD_CHECK(gTierUp.tier1Calls.load() >= 1);
    CHILD_CHECK(t.tierPublished >= 1 && e.tierState(f) == TierState::Hot);
    CHILD_CHECK(e.hotMonitor()->overAt(f) != 0);
    const uint64_t counted = e.counterPage()->read(f);
    CHILD_CHECK(counted >= kThreshold && counted <= (uint64_t)calls);
    CHILD_CHECK(t.tierSamples == 0 && sampleSignalAction() == actionBefore);
    return 0;
}

/// Runs `tierUpByCount` with a detector that counts entries, once with each linker.
void testTierUpByCount() {
    for (eco::jit::JITLinkerKind linker : {eco::jit::JITLinkerKind::RuntimeDyld, eco::jit::JITLinkerKind::JITLink})
        inChild([linker] { return tierUpByCount(linker, TierDetect::Count); });
}

/// Checks that a run that drains looks at the counts once more when the program has ended, before it waits for the
/// queued tier-1 work.
///
/// The time between two scans is a minute, so `kPairFixture` ends before the first, and its one unit has not been found
/// hot. With a threshold of 1, `finishForExit` then finds it hot and tiers it. With `kNever` it tiers nothing. The
/// drain waits for at most 120 s.
void testDrainTakesFinalCount() {
    for (const uint64_t threshold : {uint64_t(1), kNever}) {
        inChild([threshold] {
            LoadOptions o = countOptions(TierDetect::Count, threshold);
            setenv("ECO_JIT_UNIT_MAX_OPS", "1024", 1);
            o.tierCountScanNs = 60ull * 1000 * 1000 * 1000;
            o.tierDrainLimit = 120s;
            LOAD_OR_FAIL(p, kPairFixture, o);
            LazyEngine &e = *p->engine;
            const uint32_t u = unitOf(e, "eco_main");
            e.markMainStarted();
            CHILD_CHECK(p->entry() == 3);
            CHILD_CHECK(e.hotMonitor()->overAt(u) == 0);   // no scan so far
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

/// Checks that `CountLoops` counts loop iterations and `Count` does not.
///
/// `kFixture` runs under both with a threshold of 300. `spin` is entered 5 times and goes round its loop 500 times, so
/// only `CountLoops` finds it hot. The count of `even`, which has no loop, is the number of its entries under both, and
/// `leaf` is found hot by its entries under both.
///
/// Last, `tierUpByCount` runs with `CountLoops` and JITLink. Its function `f` has no loop, so there too `f` becomes hot
/// by its entries.
void testLoopCounter() {
    inChild([] {
        constexpr uint64_t kThreshold = 300;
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
            p->finishForExit();
            const CounterPage *page = e.counterPage();
            CHILD_CHECK(page->read(even) == 6);
            if (loops) {
                // The exact count is 5 + 5 * 100. This relies on `spin` not reaching tier 1 before its five calls are
                // over, because tier-1 code does not count.
                CHILD_CHECK(page->read(spin) >= 5 + 5 * 99);
                CHILD_CHECK(e.hotMonitor()->overAt(spin) != 0);
            } else {
                CHILD_CHECK(page->read(spin) == 5);
                CHILD_CHECK(e.hotMonitor()->overAt(spin) == 0);
            }
            // Not compared with 1,000: `leaf` may reach tier 1 during the run, and then stops counting.
            CHILD_CHECK(page->read(leaf) >= kThreshold && e.hotMonitor()->overAt(leaf) != 0);
        }
        return 0;
    });
    for (eco::jit::JITLinkerKind linker : {eco::jit::JITLinkerKind::JITLink})
        inChild([linker] { return tierUpByCount(linker, TierDetect::CountLoops); });
}

//===----------------------------------------------------------------------===//
// Sampling and counting together: `EitherSource`, and the detectors `Both` and `BothLoops`.
//===----------------------------------------------------------------------===//

/// A sampling source for tests, which measures nothing: it reports the units the test hands it, and its log, scores and
/// totals are fixed.
///
/// Its log has the pairs and columns of `HotSampler`, as `EitherSource` expects. Until it has started it reports
/// nothing and logs no rows. It has no lock, so it is for one thread.
struct FakeSampleSource final : HotSource {
    bool canStart = true;            ///< If false, `start` fails with the sampler's text for a foreign handler.
    bool started = false;            ///< Whether a `start` has succeeded. `stop` does not clear it.
    int starts = 0, stops = 0, polls = 0;
    std::vector<HotVerdict> next;    ///< What the next `poll` reports, once started. That poll empties it.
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

/// Checks how `EitherSource` joins the reports of a `FakeSampleSource` and a `CountSource`, through a `HotMonitor`
/// whose `pollNow` the test calls.
///
/// Nothing is reported before `start`. A unit that either source finds hot is reported once, and `by` says which source
/// was first. If both find it in the same poll, that is the sampling source, whose units also come first. A unit that
/// does not exist is ignored. `score` and `totals` are those of the sampling source. After `stop`, a poll still scans
/// the counts, and finds nothing new here.
///
/// The text of `hot.csv` is compared whole. It has the pairs and columns of both sources, and a row for each unit that
/// either measured.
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
    HotMonitor monitor(either, mc);
    std::vector<uint32_t> told;
    monitor.setOverListener([&](uint32_t unit, uint64_t) { told.push_back(unit); });
    words[7] = 250;
    monitor.pollNow(500'000'000);
    TEST_ASSERT(told.empty());
    std::string why;
    TEST_ASSERT(either.start(why) && why.empty());
    TEST_ASSERT(either.sampling() && either.sampleOff().empty() && fake->starts == 1);
    // The sampling source reports 2 and 3, the counts 3 and 7.
    fake->next = {{2, 12'000'000}, {3, 10'000'000}};
    words[0] = 99;
    words[2] = 5000;   // not a counted unit
    words[3] = 100;
    monitor.pollNow(1'000'000'000);
    TEST_ASSERT((told == std::vector<uint32_t>{2, 3, 7}));
    TEST_ASSERT(either.by(2) == EitherSource::By::Sample && either.by(3) == EitherSource::By::Sample);
    TEST_ASSERT(either.by(7) == EitherSource::By::Count && either.by(0) == EitherSource::By::None);
    TEST_ASSERT(either.by(kUnits) == EitherSource::By::None && either.by(UINT32_MAX) == EitherSource::By::None);
    TEST_ASSERT(either.verdictsBy(EitherSource::By::Sample) == 2 && either.verdictsBy(EitherSource::By::Count) == 1);
    TEST_ASSERT(monitor.unitsOver() == 3);
    // The sampling source reports 7, which was found by its count before, 0, whose count reaches the threshold in this
    // round too, and a unit that does not exist.
    told.clear();
    fake->next = {{7, 11'000'000}, {0, 10'000'000}, {kUnits + 3, 10'000'000}};
    words[0] = 100;
    monitor.pollNow(2'000'000'000);
    TEST_ASSERT((told == std::vector<uint32_t>{0}));
    TEST_ASSERT(either.by(0) == EitherSource::By::Sample && either.by(7) == EitherSource::By::Count);
    told.clear();
    words[1] = 150;
    monitor.pollNow(3'000'000'000);
    TEST_ASSERT((told == std::vector<uint32_t>{1}) && either.by(1) == EitherSource::By::Count);
    TEST_ASSERT(either.verdictsBy(EitherSource::By::Sample) == 3 && either.verdictsBy(EitherSource::By::Count) == 2);
    TEST_ASSERT(monitor.unitsOver() == 5);
    TEST_ASSERT(either.score(2) == 12'000'000 && either.totals().samples == 7);
    words[4] = 7;   // below the threshold
    either.stop();
    TEST_ASSERT(fake->stops == 1 && !either.sampling());
    told.clear();
    monitor.pollNow(4'000'000'000);
    TEST_ASSERT(told.empty() && either.count().scans() == 4);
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

/// Checks that an `EitherSource` whose sampling source cannot start goes on with counting alone.
///
/// `start` succeeds, and `sampling` and `sampleOff` say what is missing. Units are still reported by their counts, also
/// by a poll after `stop`, which may be called twice. The log says that sampling is off and that both verdicts came
/// from counts. The count source is one that counts loops, so the name is "both-loops".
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
    fake->next = {{0, 1}};   // must not be reported, as the source does not start
    auto countOwner = std::make_unique<CountSource>(c);
    countOwner->attach(words);
    EitherSource either(std::move(fakeOwner), std::move(countOwner), kUnits);
    TEST_ASSERT(std::string(either.name()) == "both-loops");
    std::string why;
    TEST_ASSERT(either.start(why) && why.empty());
    TEST_ASSERT(!either.sampling() && either.sampleOff() == "signal 61 has another handler");
    std::vector<HotVerdict> over;
    words[1] = 10;
    words[3] = 99;   // not a counted unit
    either.poll(1, over);
    TEST_ASSERT(over.size() == 1 && over[0].unit == 1 && over[0].score == 10);
    TEST_ASSERT(either.by(1) == EitherSource::By::Count && either.by(0) == EitherSource::By::None);
    TEST_ASSERT(either.verdictsBy(EitherSource::By::Sample) == 0 && either.verdictsBy(EitherSource::By::Count) == 1);
    either.stop();
    either.stop();
    over.clear();
    words[2] = 10;   // reached after `stop`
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

/// Does nothing. It is a handler for the sample signal that is not the sampler's.
void foreignSampleHandler(int) {}

/// A sampling threshold of one hour of CPU time, in nanoseconds. No program here reaches it, so a sampler finds no
/// unit hot.
constexpr uint64_t kNeverNs = 3'600'000ull * 1'000'000;

/// Checks a whole run under `Both` and under `BothLoops` in which no unit reaches either threshold.
///
/// The sampler starts, and installs its handler, when `main` is marked as started and not before, and it has stopped
/// after `finishForExit`. Nothing tiers. The first line of `events.csv` names the detector and the counting threshold,
/// and `objects.csv` has one row for the counters. `hot.csv` has the columns of both sources, no verdict, and the exact
/// counts of `leaf` and `even`. Those of `spin` and `main` are exact under `Both`, and under `BothLoops` are checked
/// only for a lower bound. Whether any sample was taken is not checked.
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
                // The iterations count as well, those of the loops in `main` included.
                CHILD_CHECK(std::stoull(calls[unitOf(e, "spin")]) >= 5 + 5 * 99);
                CHILD_CHECK(std::stoull(calls[unitOf(e, "eco_main")]) >= 1);
            } else {
                CHILD_CHECK(calls[unitOf(e, "spin")] == "5" && calls[unitOf(e, "eco_main")] == "1");
            }
            return 0;
        });
    }
}

/// Checks that a run under `Both` tiers by counting alone if the sample signal has a foreign handler when `main`
/// starts.
///
/// Tiering stays on and the monitor runs. `tierSamplingOffDetail` has the sampler's reason, and `tierOffDetail` is
/// empty. The foreign handler is still installed at the end, and no sample was taken. The one unit of `kPairFixture` is
/// found hot by the scan at the exit, as in `testDrainTakesFinalCount`, and its row in `hot.csv` says that it is hot,
/// with a count of 7, by its count.
void testBothSamplerCannotStart() {
    inChild([] {
        LoadOptions o = countOptions(TierDetect::Both, 1);
        setenv("ECO_JIT_UNIT_MAX_OPS", "1024", 1);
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
        CHILD_CHECK(e.tierPolicy() == TierPolicy::On && e.tierOff() == eco::jit::TierOff::None);
        CHILD_CHECK(e.hotMonitor()->running() && !e.eitherSource()->sampling());
        CHILD_CHECK(e.tierSamplingOffDetail() == "signal 61 has another handler");
        CHILD_CHECK(e.tierOffDetail().empty());
        CHILD_CHECK(p->entry() == 3);
        p->finishForExit();
        CHILD_CHECK(sampleSignalAction() == actionBefore);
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

/// Checks the same as `testDrainTakesFinalCount` under `Both`, with the sampler running beside the counters.
///
/// The sampler has stopped after `finishForExit`, and with a threshold of 1 the unit was found by its count.
void testBothDrainTakesFinalCount() {
    for (const uint64_t threshold : {uint64_t(1), kNever}) {
        inChild([threshold] {
            LoadOptions o = countOptions(TierDetect::Both, threshold);
            setenv("ECO_JIT_UNIT_MAX_OPS", "1024", 1);
            o.tierHotNs = kNeverNs;
            o.tierCountScanNs = 60ull * 1000 * 1000 * 1000;
            o.tierDrainLimit = 120s;
            LOAD_OR_FAIL(p, kPairFixture, o);
            LazyEngine &e = *p->engine;
            const uint32_t u = unitOf(e, "eco_main");
            e.markMainStarted();
            CHILD_CHECK(e.eitherSource()->sampling() && HotSampler::handlerInstalled());
            CHILD_CHECK(p->entry() == 3);
            CHILD_CHECK(e.hotMonitor()->overAt(u) == 0);   // no scan so far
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

/// Runs `kTierUpProgram` under `detect`, which must be `Both` or `BothLoops`, with only one of the two thresholds
/// within reach. Returns 0 if the checks hold, and otherwise 1. It must run in a forked child.
///
/// If `bySample`, a millisecond of sampled CPU time makes a unit hot, and the counting threshold is `kNever`. Otherwise
/// 1,000 counts do, and the sampling threshold is `kNeverNs`. It checks that tier-1 code of `f` called the probe before
/// the program's limit of calls, that the unit of `f` is at tier 1, that the source within reach found it, and that the
/// other source found no unit.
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

/// Runs `tierUpByEither` under `Both` with each source within reach, and under `BothLoops` with the counts within
/// reach.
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
