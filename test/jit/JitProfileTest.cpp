// Tier 0 is the first, unoptimised compile of a unit, the piece of a program that the lazy JIT compiles at a time, and
// tier 1 the optimised recompile of a unit that proves hot. Tier-0 code can count which functions the unit's closure
// calls reach, and tier 1 can turn the likely ones into arms: a test for one target, and a direct call of it. A wrong
// count would not change what a program computes, but can make tier 1 guess badly, and so would be easy to miss. A
// fault in the arms could call the wrong function. These tests check both, and the handling of the profile between.
//
// The fixture is the program of `siteFixture`, in MLIR. It has four functions with one generic call site each, a
// closure call whose target is known only when it runs. How often each site meets each of its targets is fixed, and
// `siteResult` computes the program's result in C++. Most cases load it with one function per unit and with a hot
// threshold that is not reached, so that nothing tiers until the test itself runs a tier job (`tierJob`). Of the cases
// without a program, all but `testArena` use a layout made by hand (`siteLayout`), and `testSiteArmsRule` and
// `testQuantiseSiteJitter` also use snapshots made by hand (`siteSnapshot`).
//
// Each load of a program is done in a forked child, because an engine reserves process-wide state. The cases that also
// run the program need a heap, and are registered apart for the reason given at `registerJitProfileRunTests`.
//
// What the tests establish, on the counting:
//
// - `testArena`: the size of the arena that holds the counts, and what it hands out.
// - `testRefusedRequests`: requests for a profile at tier 1 or of the data unit, and requests with feedback at tier 0,
//   are refused.
// - `testObjectNamesItsBlock`, `testNoCallNoSafepoint`: a profiled object refers to one outside symbol that an
//   unprofiled one does not, the block of words it counts in, and has as many bytes of stack maps.
// - `testForeignProfileRefused`: three objects whose profile block does not fit their unit are not linked.
// - `testAllLostNamesNoBlock`: what the layout says after sites have lost their counting code.
// - `testSiteFeedbackExact`, `testGenericCountedSeparately`: the exact counts of the four sites after a run.
// - `testSmallSlab`, `testNotProfiledWhenOff`: when there is no profile.
//
// On the way from the counts to tier 1:
//
// - `testHashesEqualAcrossTiers`, `testHashChanges`: the hash that matches a function between the tiers.
// - `testSiteArmsRule`, `testQuantiseSiteJitter`: which targets become arms, and that some differences in the counts do
//   not change the choice.
// - `testTierJobReadsProfile`, `testSnapshotAtVerdict`: that a tier job reads the profile and what the unit log then
//   holds, and that the monitor of hot units reads it without the tier job.
// - `testSiteFactsRoundTrip`, `testCacheHitKeepsLayout`: the layout survives the encoding for the object cache, and a
//   run with a filled cache has the layouts of the run that filled it.
// - `testFeedbackFallback`: a tier-1 object made from an earlier run's feedback is found again.
//
// On the arms:
//
// - `testArmsInObservedOrder`, `testArmsRunEqual`: the arms of the four sites, and the program's result with them.
// - `testArmImportCopies`, `testArmDeclFromExtraction`: what the tier-1 module holds for the arms.
// - `testArmsAddNoInstruction`: attaching arms keeps the number of lines of the function's LLVM IR.
// - `testHashMismatchNoArms`, `testUnprofiledObjectUnchanged`: feedback that does not fit changes no byte of the
//   object.
//
// Tiering exists only on Linux x86-64. Elsewhere no case is registered.
//
// No case compares durations, but `testSnapshotAtVerdict` fails if the monitor has not acted within its bounded wait,
// which is at least 2 seconds.
//
// Among what is not tested: compiled functions with more than one generic call site, calls with more than one new
// argument or with a kind other than Int, a unit that has to use the arena's shared sink, feedback in a loop entry, and
// a tier-1 object with arms that the scheduler's own threads lower and publish.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "JitMemoryProgramCache.hpp"
#include "../../runtime/src/codegen/EcoProfile.h"
#include "../../runtime/src/codegen/EcoSplit.h"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/jit/CodeSlab.h"
#include "../../runtime/src/jit/EcoJIT.h"
#include "../../runtime/src/jit/EcoLazyEngine.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/jit/EcoTiering.h"
#include "../../runtime/src/jit/EcoUnitCache.h"
#include "../../runtime/src/jit/EcoUnitDigest.h"
#include "../../runtime/src/jit/EcoUnitLoweringKey.h"
#include "../../runtime/src/jit/EcoUnitScheduler.h"
#include "../../runtime/src/codegen/EcoLoopSwap.h"
#include "../../runtime/src/jit/EcoUnitProfile.h"
#include "../../runtime/src/platform/ProgramStart.hpp"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <atomic>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#endif

namespace {

/// Ends the enclosing function with 1 if `cond` is false, after printing its text and line on stderr. The function must
/// return an `int`. For code that runs in a forked child, whose stderr is shown if it fails.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if defined(__linux__) && defined(__x86_64__)   // tiering, and so profiling, is Linux x86-64 only

using eco::ProfileFunction;
using eco::ProfileLayout;
using eco::UnitProfiling;
using eco::jit::LazyEngine;
using eco::jit::LoadOptions;
using eco::jit::TierDetect;
using eco::jit::TierPolicy;

/// Runs `scenario` in a forked child, and fails the test, with the child's stderr in the message, unless the child
/// exits with status 0. `scenario` returns that status.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

/// A hot threshold that no unit of these programs reaches, so that the engine queues no tier work of its own.
constexpr uint64_t kNever = eco::jit::kTierHotCallsMax;

/// Returns options that load a program with tiering on from optimisation level 0, with `p` as the kind of profile.
/// Units are found hot by counting, at `hotCalls`, and nothing is speculated.
///
/// It changes the environment of the process: it sets `ECO_JIT_UNIT_MAX_OPS` to 0, which gives each function a unit of
/// its own, and removes the four variables in its loop.
LoadOptions profileOptions(UnitProfiling p, uint64_t hotCalls = kNever) {
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    for (const char *v : {"ECO_RUN_TIER", "ECO_RUN_TIER_HOT_MS", "ECO_CALL_CENSUS", "ECO_RUN_UNIT_LOG"})
        unsetenv(v);
    LoadOptions o;
    o.optLevel = 0;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.fatalPrefix = "JitProfile: ";
    o.tier = TierPolicy::On;
    o.tierDetect = TierDetect::CountLoops;
    o.tierHotCalls = hotCalls;
    o.tierProfile = p;
    return o;
}

/// Loads the MLIR program `text` with the options `o`.
llvm::Expected<eco::jit::LinkedProgram> load(const std::string &text, const LoadOptions &o) {
    return eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(text, "profile"), o);
}

/// Declares `p`, the result of `load(text, o)`. If the load failed, prints the error and makes the enclosing function,
/// which must return an `int`, return 1. It is a macro because it declares a name and can return from its caller.
#define LOAD_OR_FAIL(p, text, o)                                                       \
    auto p = load(text, o);                                                            \
    if (!p) {                                                                          \
        std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());     \
        return 1;                                                                      \
    }

/// Returns the id of the unit that holds the function `name`. The program must have that function: for an unknown name
/// the result is the unit of function 0.
uint32_t unitOf(const LazyEngine &e, const std::string &name) {
    return e.plan().index.functions[e.plan().index.byName.lookup(name)].unit;
}

/// Adds to `undefined` the names of the symbols that `object` refers to and does not define. Returns false if the
/// object cannot be parsed; `undefined` may then hold some of the names.
bool undefinedSymbols(llvm::MemoryBufferRef object, std::set<std::string> &undefined) {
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
        if (!name->empty() && (*flags & llvm::object::SymbolRef::SF_Undefined))
            undefined.insert(name->str());
    }
    return true;
}

/// Lowers unit `u` at tier 0 with the engine's own request, but with `p` as the kind of profile. The object is not
/// linked.
llvm::Expected<eco::LoweredUnit> lowerWith(LazyEngine &e, uint32_t u, UnitProfiling p) {
    auto m = e.buildUnitModule(u);
    if (!m) return m.takeError();
    eco::UnitRequest r = e.request(u);
    r.profiling = p;
    return eco::lowerUnitModule(**m, r);
}

/// Checks the size rule for three slabs: the upper limit, a sixteenth of the slab, and none for a slab of 1 MiB. Then
/// checks, in an arena of the sink and two pages, that the sink comes first, that two blocks follow each other after
/// it, that the first and the last word of the first block start as 0, that a snapshot shows a word that was written,
/// and that a block that does not fit and one of no words are refused.
void testArena() {
    const uint64_t page = 4096;
    TEST_ASSERT(eco::jit::profileArenaBytes(1536ull << 20, page) == eco::jit::kTierProfileArenaBytes);
    TEST_ASSERT(eco::jit::profileArenaBytes(256ull << 20, page) == 16ull << 20);
    TEST_ASSERT(eco::jit::profileArenaBytes(1ull << 20, page) == 0);   // 64 KiB, which only the sink would fill
    auto slab = eco::jit::CodeSlab::create(8ull << 20);
    TEST_ASSERT(!!slab);
    std::string error;
    const uint64_t bytes = 8ull * eco::kTierProfileUnitWordsMax + 2 * page;
    auto arena = eco::jit::ProfileArena::create(**slab, bytes, error);
    TEST_ASSERT(arena != nullptr);
    TEST_ASSERT(arena->used() == 8ull * eco::kTierProfileUnitWordsMax && arena->sink() == arena->start());
    const uint64_t a = arena->allocate(3), b = arena->allocate(512);
    TEST_ASSERT(a == arena->start() + 8ull * eco::kTierProfileUnitWordsMax && b == a + 24);
    auto *w = reinterpret_cast<uint64_t *>(a);
    TEST_ASSERT(w[0] == 0 && w[2] == 0);
    w[1] = 7;
    TEST_ASSERT(eco::jit::snapshotProfile(a, 3) == (std::vector<uint64_t>{0, 7, 0}));
    TEST_ASSERT(arena->allocate(1024) == 0);   // two pages have 1024 words, and 515 are taken
    TEST_ASSERT(arena->allocate(0) == 0);
}

/// Gets the tier-1 object of the unit of `name`, from the load's cache if it is found there and otherwise by lowering
/// the unit, and keeps it for `publishHotUnit`. Returns 0 if that worked.
///
/// The work is done on a new thread, as the scheduler does it away from the thread that runs the program, and is over
/// at the return. The job reads the unit's profile if it was not read before, so after `main` has returned the counts
/// it sees are exact.
int tierJob(LazyEngine &e, const char *name) {
    std::atomic<bool> cancel{false};
    eco::jit::TierLowerResult result = eco::jit::TierLowerResult::Abandoned;
    bool prepared = false;
    std::thread t([&] {
        prepared = e.prepareTier(cancel);
        if (prepared) result = e.lowerHot(unitOf(e, name), std::chrono::steady_clock::now(), nullptr);
    });
    t.join();
    CHILD_CHECK(prepared && result == eco::jit::TierLowerResult::Lowered);
    return 0;
}

/// Returns the text of the function `fn` in `module`, a module's LLVM IR as text, from the line break before `define`
/// to the closing brace. Returns an empty string if it is not found.
///
/// It starts from the first `@fn(` in the text, so no call of `fn` may stand before its definition.
std::string functionText(const std::string &module, const std::string &fn) {
    size_t at = module.find("@" + fn + "(");
    if (at == std::string::npos)
        at = module.find("@\"" + fn + "\"(");
    if (at == std::string::npos)
        return "";
    const size_t start = module.rfind("\ndefine ", at);
    const size_t end = module.find("\n}\n", at);
    if (start == std::string::npos || end == std::string::npos)
        return "";
    return module.substr(start, end - start + 3);
}

/// A cache of compiled objects in memory. What it is given is stored before `linked` returns, so a later load in the
/// same process finds it.
///
/// Its key covers the content digest, the kind, the head and the request, and nothing about the build or the processor.
/// It has no record of earlier runs to offer.
class MapCache final : public eco::jit::UnitObjectCache {
public:
    std::mutex m;   ///< Guards the other members while an engine uses the cache.
    std::map<std::string, std::pair<std::string, std::string>> entries;   ///< Object and facts, by `hexOf(digest)`.
    uint64_t hits = 0, misses = 0;   ///< Calls of `lookup` that found an entry, and those that did not.
    /// Returns `d` as hexadecimal digits.
    static std::string hexOf(const eco::jit::Digest &d) {
        std::string out;
        char b[3];
        for (uint8_t v : d) {
            std::snprintf(b, sizeof b, "%02x", v);
            out += b;
        }
        return out;
    }
    eco::jit::UnitCacheKey key(eco::jit::CachedKind kind, llvm::StringRef head, eco::jit::LowerReason why,
                               const eco::jit::Digest &content, llvm::StringRef requestLines) override {
        eco::jit::UnitCacheKey k;
        k.digest = content;
        uint64_t h = 1469598103934665603ull ^ static_cast<uint64_t>(kind);
        for (llvm::StringRef s : {head, requestLines})
            for (char c : s) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
        for (int i = 0; i < 8; ++i) k.digest[i] ^= static_cast<uint8_t>(h >> (8 * i));
        k.kind = kind;
        k.head = head.str();
        k.why = why;
        return k;
    }
    std::optional<eco::jit::CachedUnit> lookup(const eco::jit::UnitCacheKey &k) override {
        std::lock_guard<std::mutex> lock(m);
        auto it = entries.find(hexOf(k.digest));
        if (it == entries.end()) {
            ++misses;
            return std::nullopt;
        }
        ++hits;
        eco::jit::CachedUnit u;
        u.object = llvm::MemoryBuffer::getMemBufferCopy(it->second.first, k.objectName);
        u.facts = it->second.second;
        return u;
    }
    void linked(const eco::jit::UnitCacheKey &k, eco::jit::LowerReason,
                std::optional<eco::jit::CachedUnit> toStore) override {
        if (!toStore) return;
        std::lock_guard<std::mutex> lock(m);
        entries[hexOf(k.digest)] = {toStore->object->getBuffer().str(), toStore->facts};
    }
    void loadFailed(const eco::jit::UnitCacheKey &k, llvm::StringRef) override {
        std::lock_guard<std::mutex> lock(m);
        entries.erase(hexOf(k.digest));
    }
    std::vector<std::string> lastRunHeads(eco::jit::CachedKind) override { return {}; }
};

// Running the fixture, and the arms

/// Registers the GC roots of the kernels. It is declared weak, so it is null in a program that does not link its
/// definition.
extern "C" __attribute__((weak)) void Eco_Kernel_register_all_gc_roots();
/// Registers the GC roots of the ordering kernel. Null if it is not linked, as above.
extern "C" __attribute__((weak)) void Eco_Kernel_Order_register_gc_roots();
/// Registers the effect managers, as `ProgramHooks::registerEffectManagers` asks.
extern "C" void eco_register_all_effect_managers();
/// The program of the current `onHeap` call, for its hooks. Not owned, and to be used only during that call.
eco::jit::LinkedProgram *gHeapProgram = nullptr;
/// The body that the current `onHeap` call runs in place of `main`.
std::function<int()> gHeapBody;
/// Runs `body` in place of the program's `main`, by the start sequence of `eco::runProgram`, and waits for it. Returns
/// the result of `body`, or 1 if the sequence failed.
///
/// The fixture allocates closures, so it needs the heap that this gives the thread. That is a new thread, or the
/// calling one if none can be made. The heap is gone at the return, but `p` can still be used to lower units. Calls
/// must not overlap.
int onHeap(eco::jit::LinkedProgram &p, std::function<int()> body) {
    gHeapProgram = &p;
    gHeapBody = std::move(body);
    eco::ProgramHooks hooks;
    hooks.registerKernelGcRoots = [] {
        if (Eco_Kernel_register_all_gc_roots) Eco_Kernel_register_all_gc_roots();
        if (Eco_Kernel_Order_register_gc_roots) Eco_Kernel_Order_register_gc_roots();
    };
    hooks.installStackMap = [](void *) { return gHeapProgram->stackMapsComplete(); };
    hooks.initGlobals = p.initGlobals;
    hooks.registerEffectManagers = &eco_register_all_effect_managers;
    hooks.callMain = [](void *, int64_t *v) {
        *v = gHeapBody();
        return true;
    };
    hooks.newThread = true;
    hooks.honourExitMajorGc = false;
    const eco::ProgramResult r = eco::runProgram(hooks);
    return r.status == eco::ProgramStatus::Ran ? (int)r.mainValue : 1;
}

/// Returns the program that most cases load, as MLIR text in the `eco` dialect, so that the lowering makes the generic
/// call sites and the evaluator descriptors, the records that describe a closure's function.
///
/// The functions that closures are made of:
///
/// - `T0` to `T4` have two Int parameters, and the closure of `Tk` holds the first, `k` + 1. `T4` has 80 volatile
///   loads, which makes it cost more than `kArmImportMaxOps`, the limit for a copy in a tier-1 module.
/// - `W` has 17 Int parameters, and its closure holds 16. That passes the checks of a call site, which admit 20, but a
///   function of more than 16 parameters gets no entry for a direct call, so a call of it runs the slower sequence.
///
/// Four functions each apply a closure to one Int, at their only generic call site. `main` calls the first three for
/// `i` from 0 to 999, and the last for `j` from 0 to 99:
///
/// - `apply1` gets the closure of `T0` each time.
/// - `apply2` gets that of `T1` if `i` is a multiple of 4, so on the first call and 250 times, and otherwise that of
///   `T0`.
/// - `apply5` gets those of `T0` to `T4` in turn, 200 times each: one target more than a site can count separately.
/// - `applyw` gets that of `W`.
std::string siteFixture() {
    std::string t4;
    for (int k = 0; k < 80; ++k)
        t4 += "    %l" + std::to_string(k) + " = llvm.load volatile %fp : !llvm.ptr -> i64\n    %s" +
              std::to_string(k + 1) + " = arith.addi %s" + std::to_string(k) + ", %l" + std::to_string(k) +
              " : i64\n";
    std::string wParams, wCaps, wKinds;
    for (int k = 0; k < 17; ++k)
        wParams += std::string(k ? ", " : "") + "%a" + std::to_string(k) + ": i64";
    for (int k = 0; k < 16; ++k) {
        wCaps += std::string(k ? ", " : "") + "%one";
        wKinds += std::string(k ? ", " : "") + "1";
    }
    std::string wTypes;
    for (int k = 0; k < 16; ++k)
        wTypes += std::string(k ? ", " : "") + "i64";
    auto apply = [](const char *name) {
        return std::string("  func.func @") + name +
               "(%c: !eco.value, %x: i64) -> i64 {\n"
               "    %v = \"eco.papExtend\"(%c, %x) {slot_kinds = array<i8: 1>, remaining_arity = 1 : i64} : (!eco.value, i64) -> i64\n"
               "    return %v : i64\n  }\n";
    };
    auto target = [](int k, const char *op) {
        return "  func.func @T" + std::to_string(k) + "(%a: i64, %b: i64) -> i64 {\n    %r = " + op +
               " %a, %b : i64\n    return %r : i64\n  }\n";
    };
    auto closure = [](int k) {
        const std::string n = std::to_string(k);
        return "    %k" + n + " = arith.constant " + std::to_string(k + 1) + " : i64\n    %p" + n +
               " = \"eco.papCreate\"(%k" + n + ") {slot_kinds = array<i8: 1>, function = @T" + n +
               ", arity = 2 : i64, num_captured = 1 : i64, _result_kind = 1 : i8} : (i64) -> !eco.value\n"
               "    eco.store_global %p" + n + ", @c" + n + "\n";
    };
    std::string m = "module {\n";
    for (const char *g : {"c0", "c1", "c2", "c3", "c4", "cw"})
        m += std::string("  eco.global @") + g + "\n";
    m += "  llvm.mlir.global internal @flag(0 : i64) : i64\n";
    m += target(0, "arith.addi") + target(1, "arith.muli") + target(2, "arith.subi") + target(3, "arith.xori");
    m += "  func.func @T4(%a: i64, %b: i64) -> i64 {\n    %fp = llvm.mlir.addressof @flag : !llvm.ptr\n"
         "    %bb = arith.addi %b, %b : i64\n    %s0 = arith.addi %a, %bb : i64\n" + t4 +
         "    return %s80 : i64\n  }\n";
    m += "  func.func @W(" + wParams + ") -> i64 {\n    %r = arith.addi %a0, %a16 : i64\n    return %r : i64\n  }\n";
    m += apply("apply1") + apply("apply2") + apply("apply5") + apply("applyw");
    m += R"mlir(  func.func @pick2(%i: i64) -> !eco.value {
    %four = arith.constant 4 : i64
    %z = arith.constant 0 : i64
    %m = arith.remui %i, %four : i64
    %c = arith.cmpi eq, %m, %z : i64
    %r = scf.if %c -> !eco.value {
      %a = eco.load_global @c1
      scf.yield %a : !eco.value
    } else {
      %b = eco.load_global @c0
      scf.yield %b : !eco.value
    }
    return %r : !eco.value
  }
  func.func @pick5(%i: i64) -> !eco.value {
    %five = arith.constant 5 : i64
    %z = arith.constant 0 : i64
    %o = arith.constant 1 : i64
    %t = arith.constant 2 : i64
    %th = arith.constant 3 : i64
    %m = arith.remui %i, %five : i64
    %c0 = arith.cmpi eq, %m, %z : i64
    %r = scf.if %c0 -> !eco.value {
      %a = eco.load_global @c0
      scf.yield %a : !eco.value
    } else {
      %c1 = arith.cmpi eq, %m, %o : i64
      %r1 = scf.if %c1 -> !eco.value {
        %a = eco.load_global @c1
        scf.yield %a : !eco.value
      } else {
        %c2 = arith.cmpi eq, %m, %t : i64
        %r2 = scf.if %c2 -> !eco.value {
          %a = eco.load_global @c2
          scf.yield %a : !eco.value
        } else {
          %c3 = arith.cmpi eq, %m, %th : i64
          %r3 = scf.if %c3 -> !eco.value {
            %a = eco.load_global @c3
            scf.yield %a : !eco.value
          } else {
            %a = eco.load_global @c4
            scf.yield %a : !eco.value
          }
          scf.yield %r3 : !eco.value
        }
        scf.yield %r2 : !eco.value
      }
      scf.yield %r1 : !eco.value
    }
    return %r : !eco.value
  }
  func.func @main() -> i64 {
    %one = arith.constant 1 : i64
)mlir";
    for (int k = 0; k < 5; ++k)
        m += closure(k);
    m += "    %pw = \"eco.papCreate\"(" + wCaps + ") {slot_kinds = array<i8: " + wKinds +
         ">, function = @W, arity = 17 : i64, num_captured = 16 : i64, _result_kind = 1 : i8} : (" + wTypes +
         ") -> !eco.value\n    eco.store_global %pw, @cw\n";
    m += R"mlir(    %lb = arith.constant 0 : index
    %ub = arith.constant 1000 : index
    %ubw = arith.constant 100 : index
    %st = arith.constant 1 : index
    %zero = arith.constant 0 : i64
    %acc = scf.for %iv = %lb to %ub step %st iter_args(%a = %zero) -> (i64) {
      %i = arith.index_cast %iv : index to i64
      %g0 = eco.load_global @c0
      %r1 = func.call @apply1(%g0, %i) : (!eco.value, i64) -> i64
      %q2 = func.call @pick2(%i) : (i64) -> !eco.value
      %r2 = func.call @apply2(%q2, %i) : (!eco.value, i64) -> i64
      %q5 = func.call @pick5(%i) : (i64) -> !eco.value
      %r5 = func.call @apply5(%q5, %i) : (!eco.value, i64) -> i64
      %s1 = arith.addi %a, %r1 : i64
      %s2 = arith.addi %s1, %r2 : i64
      %s3 = arith.addi %s2, %r5 : i64
      scf.yield %s3 : i64
    }
    %accw = scf.for %jv = %lb to %ubw step %st iter_args(%b = %acc) -> (i64) {
      %j = arith.index_cast %jv : index to i64
      %gw = eco.load_global @cw
      %rw = func.call @applyw(%gw, %j) : (!eco.value, i64) -> i64
      %s = arith.addi %b, %rw : i64
      scf.yield %s : i64
    }
    return %accw : i64
  }
}
)mlir";
    return m;
}

/// Returns the result of `main` in `siteFixture`, computed here.
int64_t siteResult() {
    int64_t r = 0;
    for (int64_t i = 0; i < 1000; ++i) {
        r += 1 + i;
        r += i % 4 == 0 ? 2 * i : 1 + i;
        switch (i % 5) {
        case 0: r += 1 + i; break;
        case 1: r += 2 * i; break;
        case 2: r += 3 - i; break;
        case 3: r += 4 ^ i; break;
        default: r += 5 + 2 * i; break;
        }
    }
    for (int64_t j = 0; j < 100; ++j)
        r += 1 + j;
    return r;
}

/// Returns the symbol of the evaluator descriptor of `t`, a function of the fixture. The end of the name stands for the
/// Int result.
std::string descOf(const char *t) {
    return std::string("__eco_evaldesc___closure_wrapper_typed_") + t + "_ri";
}

/// Copies the words of the one call site of `fn` into `w`, and into `names` the descriptor symbol of each of its pairs:
/// empty for a pair that is not used, and "?" for a descriptor that the engine does not know. `kProfileSiteWords`
/// describes the words.
///
/// The unit of `fn` must be linked. Returns 0, or 1 with a message if the unit has no block or not exactly one site
/// with counting code.
int siteWords(LazyEngine &e, const char *fn, std::vector<uint64_t> &w, std::vector<std::string> &names) {
    const uint32_t u = unitOf(e, fn);
    const ProfileLayout layout = e.profileLayout(u);
    CHILD_CHECK(layout.functions.size() == 1 && layout.functions[0].sites.size() == 1);
    const eco::ProfileSite &site = layout.functions[0].sites[0];
    CHILD_CHECK(!site.lost && site.word >= 0 && site.n == 1 && e.profileBlock(u) != 0);
    const std::vector<uint64_t> words = eco::jit::snapshotProfile(e.profileBlock(u), layout.words);
    w.assign(words.begin() + site.word, words.begin() + site.word + eco::kProfileSiteWords);
    const eco::jit::DescriptorNames *dn = e.descriptorNames();
    CHILD_CHECK(dn != nullptr);
    names.clear();
    for (uint32_t k = 0; k < eco::kProfileSiteEntries; ++k) {
        const std::string *n = w[2 + 2 * k] ? dn->find(w[2 + 2 * k]) : nullptr;
        names.push_back(n ? *n : w[2 + 2 * k] ? "?" : "");
    }
    return 0;
}

/// Checks the words of three sites after one run. `apply1` has counted `T0` 1000 times, `apply2` `T1` 250 times and
/// then `T0` 750 times, and `apply5` `T0` to `T3` 200 times each, in the order in which they came, and 200 others.
/// At all three 1000 closures passed the site's checks and none took the slower sequence.
///
/// If `ECO_TEST_PROFILE_DUMP` names a directory, the fixture is also written there, as `site.mlir`.
void testSiteFeedbackExact() {
    if (const char *dir = std::getenv("ECO_TEST_PROFILE_DUMP")) {
        std::ofstream(std::string(dir) + "/site.mlir") << siteFixture();
    }
    inChild([] {
        LOAD_OR_FAIL(p, siteFixture(), profileOptions(UnitProfiling::Targets));
        LazyEngine &e = *p->engine;
        CHILD_CHECK(onHeap(*p, [&]() -> int {
            e.markMainStarted();
            CHILD_CHECK(p->entry() == siteResult());
            std::vector<uint64_t> w;
            std::vector<std::string> n;
            CHILD_CHECK(siteWords(e, "apply1", w, n) == 0);
            CHILD_CHECK(w[0] == 1000 && w[1] == 0 && n[0] == descOf("T0") && w[3] == 1000);
            CHILD_CHECK(n[1].empty() && n[2].empty() && n[3].empty() && w[10] == 0);
            CHILD_CHECK(siteWords(e, "apply2", w, n) == 0);
            CHILD_CHECK(w[0] == 1000 && w[1] == 0 && n[0] == descOf("T1") && w[3] == 250 && n[1] == descOf("T0") &&
                        w[5] == 750 && n[2].empty() && w[10] == 0);
            CHILD_CHECK(siteWords(e, "apply5", w, n) == 0);
            CHILD_CHECK(w[0] == 1000 && w[1] == 0 && w[10] == 200);
            for (int k = 0; k < 4; ++k)
                CHILD_CHECK(n[k] == descOf(("T" + std::to_string(k)).c_str()) && w[3 + 2 * k] == 200);
            return 0;
        }) == 0);
        p->finishForExit();
        return 0;
    });
}

/// Checks that a closure can be counted both as passing the checks of its site and as taking the slower sequence: at
/// `applyw`, all 100 calls of `W` are counted as both, and under its descriptor. At `apply1` no call took the slower
/// sequence.
void testGenericCountedSeparately() {
    inChild([] {
        LOAD_OR_FAIL(p, siteFixture(), profileOptions(UnitProfiling::Targets));
        LazyEngine &e = *p->engine;
        CHILD_CHECK(onHeap(*p, [&]() -> int {
            e.markMainStarted();
            CHILD_CHECK(p->entry() == siteResult());
            std::vector<uint64_t> w;
            std::vector<std::string> n;
            CHILD_CHECK(siteWords(e, "applyw", w, n) == 0);
            CHILD_CHECK(w[0] == 100 && w[1] == 100 && n[0] == descOf("W") && w[3] == 100 && w[10] == 0);
            CHILD_CHECK(siteWords(e, "apply1", w, n) == 0 && w[1] == 0);
            return 0;
        }) == 0);
        p->finishForExit();
        return 0;
    });
}

/// Returns the lines of a feedback text that describe a call site, which start with `s `.
std::vector<std::string> siteLines(const std::string &text) {
    std::vector<std::string> out;
    std::stringstream ss(text);
    for (std::string line; std::getline(ss, line);)
        if (line.rfind("s ", 0) == 0)
            out.push_back(line);
    return out;
}

/// Returns the layout of a block with one function that has one site, at word 0.
ProfileLayout siteLayout() {
    ProfileLayout l;
    l.words = eco::kProfileSiteWords;
    ProfileFunction f;
    f.member = 0;
    f.hash = "0123456789abcdef";
    f.blocks = 1;
    eco::ProfileSite site;
    site.ordinal = 0;
    site.n = 1;
    site.word = 0;
    f.sites.push_back(site);
    l.functions.push_back(f);
    return l;
}
/// Returns the words of a block with the layout of `siteLayout`, for a site that counted `pairs`, each a descriptor's
/// address and its count, and `other` calls of further targets. There may be at most `kProfileSiteEntries` pairs. The
/// word for the closures that passed the checks is the sum of all counts, and that for the slower sequence is 0.
std::vector<uint64_t> siteSnapshot(std::vector<std::pair<uint64_t, uint64_t>> pairs, uint64_t other) {
    std::vector<uint64_t> w(eco::kProfileSiteWords, 0);
    uint64_t total = other;
    for (size_t k = 0; k < pairs.size(); ++k) {
        w[2 + 2 * k] = pairs[k].first;
        w[3 + 2 * k] = pairs[k].second;
        total += pairs[k].second;
    }
    w[0] = total;
    w[10] = other;
    return w;
}

/// Checks which targets `quantiseProfile` makes arms of, and in what order, on snapshots made by hand.
///
/// With a minimum of 64 calls: a target above half of the total comes first; otherwise the order is by name, and a
/// third target is left out; a target with 4 % or exactly 5 % is no arm; a descriptor without a name is no arm; a
/// target with 10 % is one if the other calls went to further targets; and 50 calls are too few. With a minimum of 0,
/// small counts and a share below 5 % are enough. Without a table of names, or for a lost site, there is no feedback.
///
/// That the calls of unnamed descriptors and of further targets are part of the total is not shown: both cases would
/// pass without them.
void testSiteArmsRule() {
    eco::jit::DescriptorNames names;
    names.add(0x1000, "dB");
    names.add(0x2000, "dA");
    names.add(0x3000, "dC");
    names.seal();
    const ProfileLayout l = siteLayout();
    auto text = [&](std::vector<uint64_t> w, uint64_t min = 64) {
        auto fb = eco::jit::quantiseProfile(l, w, min, nullptr, &names);
        return fb ? siteLines(fb->text) : std::vector<std::string>();
    };
    using V = std::vector<std::string>;
    TEST_ASSERT(text(siteSnapshot({{0x1000, 900}, {0x2000, 100}}, 0)) == V{"s 0 dB dA"});   // dominant first
    TEST_ASSERT(text(siteSnapshot({{0x1000, 400}, {0x2000, 400}, {0x3000, 200}}, 0)) == V{"s 0 dA dB"});
    TEST_ASSERT(text(siteSnapshot({{0x1000, 960}, {0x2000, 40}}, 0)) == V{"s 0 dB"});   // 4 % is no arm
    TEST_ASSERT(text(siteSnapshot({{0x1000, 50}, {0x9000, 950}}, 0)).empty());   // exactly 5 %; 0x9000 has no name
    TEST_ASSERT(text(siteSnapshot({{0x1000, 30}, {0x2000, 20}}, 0)).empty());   // below the minimum
    TEST_ASSERT(text(siteSnapshot({{0x1000, 30}, {0x2000, 1}}, 0), 0) == V{"s 0 dB dA"});
    TEST_ASSERT(text(siteSnapshot({{0x1000, 3}, {0x2000, 3}}, 0), 0) == V{"s 0 dA dB"});
    TEST_ASSERT(text(siteSnapshot({{0x1000, 100}}, 900)) == V{"s 0 dB"});   // 10 % with `other`, 100 % without
    // Without names (no descriptor table yet), no arms.
    TEST_ASSERT(eco::jit::quantiseProfile(l, siteSnapshot({{0x1000, 900}}, 0), 64, nullptr, nullptr) == nullptr);
    // The layout's lost site gives nothing.
    ProfileLayout lost = l;
    lost.functions[0].sites[0].lost = true;
    TEST_ASSERT(eco::jit::quantiseProfile(lost, siteSnapshot({{0x1000, 900}}, 0), 64, nullptr, &names) == nullptr);
}

/// Checks that a profile layout is equal after its unit facts were encoded and decoded, for two functions of which the
/// second also has a lost site without words. A layout in which the words of two sites overlap can be encoded, but its
/// decoding fails.
void testSiteFactsRoundTrip() {
    ProfileLayout l = siteLayout();
    l.words = 2 * eco::kProfileSiteWords;
    ProfileFunction g = l.functions[0];
    g.member = 1;
    g.sites[0].word = (int32_t)eco::kProfileSiteWords;
    g.sites.push_back(eco::ProfileSite{3, 2, -1, true});
    g.blocks = 2;
    l.functions.push_back(g);
    eco::LoweredUnit u;
    u.profile = l;
    eco::LoweredUnit back;
    TEST_ASSERT(!llvm::errorToBool(eco::jit::decodeUnitFacts(eco::jit::encodeUnitFacts(u), back)));
    TEST_ASSERT(back.profile == l);
    eco::LoweredUnit bad;
    bad.profile = l;
    bad.profile.functions[1].sites[0].word = 3;   // inside the first site's words
    eco::LoweredUnit back2;
    TEST_ASSERT(llvm::errorToBool(eco::jit::decodeUnitFacts(eco::jit::encodeUnitFacts(bad), back2)));
}

/// Checks that snapshots of one site with different counts can give the same feedback text, which keeps the key of a
/// cached tier-1 object the same from run to run. Three pairs of snapshots are compared:
///
/// - three targets, none above half, of which two change places as the most frequent (the digests are compared too);
/// - one target above half, with 70 % and then 91 % of the calls, where the second snapshot also has a third target of
///   about 1 %, which is no arm;
/// - the same counts, but in one snapshot the word for the closures that passed the checks is lower than their sum, as
///   it can be when the words are copied while the program counts.
///
/// A target that crosses half of the total can change the text, because it then comes first whatever its name. That is
/// not checked here.
void testQuantiseSiteJitter() {
    eco::jit::DescriptorNames names;
    names.add(0x1000, "dB");
    names.add(0x2000, "dA");
    names.add(0x3000, "dC");
    names.seal();
    const ProfileLayout l = siteLayout();
    auto fb = [&](std::vector<uint64_t> w) { return eco::jit::quantiseProfile(l, w, 64, nullptr, &names); };
    auto a = fb(siteSnapshot({{0x1000, 400}, {0x2000, 350}, {0x3000, 250}}, 0));
    auto b = fb(siteSnapshot({{0x2000, 840}, {0x1000, 660}, {0x3000, 500}}, 0));
    TEST_ASSERT(a && b && a->text == b->text && a->digest == b->digest);
    auto c = fb(siteSnapshot({{0x1000, 700}, {0x2000, 300}}, 0));
    auto d = fb(siteSnapshot({{0x1000, 9200}, {0x2000, 800}, {0x3000, 100}}, 0));
    TEST_ASSERT(c && d && c->text == d->text && siteLines(c->text) == std::vector<std::string>{"s 0 dB dA"});
    std::vector<uint64_t> lag = siteSnapshot({{0x1000, 700}, {0x2000, 300}}, 0);
    lag[0] = 990;   // as if it had been read before the last ten calls
    auto e = fb(lag);
    TEST_ASSERT(e && e->text == c->text);
}

/// Runs `main` at tier 0, gets the tier-1 objects of the units of `fns` with `tierJob`, publishes them, and runs `main`
/// again, now with their tier-1 code. Returns 0 if each step worked and both runs gave `siteResult`.
///
/// Call it once for an engine, in `onHeap`. It tells the engine that `main` starts. It publishes on the calling thread,
/// the program's own, which runs none of the program's code at that moment.
int tierSites(LazyEngine &e, eco::jit::LinkedProgram &p, std::initializer_list<const char *> fns) {
    e.markMainStarted();
    CHILD_CHECK(p.entry() == siteResult());
    for (const char *fn : fns)
        CHILD_CHECK(tierJob(e, fn) == 0);
    for (const char *fn : fns) {
        CHILD_CHECK(e.publishHotUnit(unitOf(e, fn)));   // its slot now holds the tier-1 body
    }
    CHILD_CHECK(p.entry() == siteResult());
    return 0;
}

/// Checks the arms that the tier jobs choose for the four sites from the counts of a run, and what the lowering did.
///
/// `apply1` gets `T0`. `apply2` gets `T0`, which has 75 % of the calls, before `T1`. `apply5` gets `T0` and `T1`, the
/// first two by name of four equal ones. `applyw` gets `W`. Of these six arms five are built, because `W` has no entry
/// for a direct call, and at least one is inlined.
void testArmsInObservedOrder() {
    inChild([] {
        LoadOptions o = profileOptions(UnitProfiling::Targets);
        o.verbose = true;   // an abandoned tier-up says why
        LOAD_OR_FAIL(p, siteFixture(), o);
        LazyEngine &e = *p->engine;
        CHILD_CHECK(onHeap(*p, [&]() -> int {
            CHILD_CHECK(tierSites(e, *p, {"apply1", "apply2", "apply5", "applyw"}) == 0);
            auto lines = [&](const char *fn) {
                auto fb = e.profileFeedback(unitOf(e, fn));
                return fb ? siteLines(fb->text) : std::vector<std::string>();
            };
            using V = std::vector<std::string>;
            CHILD_CHECK(lines("apply1") == V{"s 0 " + descOf("T0")});
            CHILD_CHECK(lines("apply2") == (V{"s 0 " + descOf("T0") + " " + descOf("T1")}));
            CHILD_CHECK(lines("apply5") == (V{"s 0 " + descOf("T0") + " " + descOf("T1")}));
            CHILD_CHECK(lines("applyw") == V{"s 0 " + descOf("W")});
            const eco::jit::ProfileSummary ps = e.profileSummary();
            std::fprintf(stderr, "  sites %llu fed %llu armed %llu arms %llu emitted %llu inlined %llu\n",
                         (unsigned long long)ps.sites, (unsigned long long)ps.sitesFed,
                         (unsigned long long)ps.sitesArmed, (unsigned long long)ps.arms,
                         (unsigned long long)ps.armsEmitted, (unsigned long long)ps.armsInlined);
            CHILD_CHECK(ps.sitesArmed == 4 && ps.arms == 6);
            CHILD_CHECK(ps.armsEmitted == 5);   // all but W's, which has no entry to call
            CHILD_CHECK(ps.armsInlined >= 1);
            return 0;
        }) == 0);
        p->finishForExit();
        return 0;
    });
}

/// Checks that the program's result is the same when the four sites run at tier 1, in one child with five arms and in
/// another with none, which `ECO_SAT_ARMS=0` asks for.
///
/// With the arms, `apply5` also meets `T2` to `T4`, which match none of its two. Which path a call takes is not
/// observed, only the result. `pick2` and `pick5` stay at tier 0. A tier-1 object may not have writable data, and the
/// choice that `pick5` makes could become a jump table in such a section.
void testArmsRunEqual() {
    for (const char *arms : {"1", "0"})
        inChild([arms] {
            setenv("ECO_SAT_ARMS", arms, 1);
            LoadOptions o = profileOptions(UnitProfiling::Targets);
            o.verbose = true;
            LOAD_OR_FAIL(p, siteFixture(), o);
            LazyEngine &e = *p->engine;
            CHILD_CHECK(onHeap(*p, [&]() -> int {
                CHILD_CHECK(tierSites(e, *p, {"apply1", "apply2", "apply5", "applyw"}) == 0);
                const eco::jit::ProfileSummary ps = e.profileSummary();
                CHILD_CHECK(arms[0] == '1' ? ps.armsEmitted == 5 : ps.armsEmitted == 0);
                CHILD_CHECK(p->entry() == siteResult());
                return 0;
            }) == 0);
            p->finishForExit();
            return 0;
        });
}

/// Checks what the tier-1 module of `apply2` holds for its two arms, and the object made from it.
///
/// Resolving the feedback names the direct entries of `T0` and `T1` and keeps the digest. The module then has the two
/// entries as `available_externally` copies, and the two descriptors as declarations. The lowering builds and inlines
/// both arms, and the object refers to neither entry, nor to its slot. The lowering would fail if a copy were left when
/// the GC safepoints are inserted, unless it was marked as free of collection.
///
/// With the feedback as it was before it was resolved, a lowering builds no arm.
void testArmImportCopies() {
    inChild([] {
        LOAD_OR_FAIL(p, siteFixture(), profileOptions(UnitProfiling::Targets));
        LazyEngine &e = *p->engine;
        CHILD_CHECK(onHeap(*p, [&]() -> int {
            e.markMainStarted();
            CHILD_CHECK(p->entry() == siteResult());
            CHILD_CHECK(tierJob(e, "apply2") == 0);
            const uint32_t u = unitOf(e, "apply2");
            auto fb = e.profileFeedback(u);
            CHILD_CHECK(fb != nullptr);
            auto mod = e.sourceModule();
            CHILD_CHECK(!!mod);
            const eco::SplitFactsParams tp = eco::splitFactsParamsForLevel(eco::jit::kTierUpLevel);
            auto facts = eco::buildSplitFacts(*mod, tp.imports, tp.leafMaxOps, tp.soloThreshold);
            CHILD_CHECK(!!facts);
            auto resolved = eco::resolveFeedbackArms(**facts, fb);
            CHILD_CHECK(resolved && resolved->digest == fb->digest && resolved->functions.size() == 1 &&
                        resolved->functions[0].sites.size() == 1);
            const eco::FeedbackSite &site = resolved->functions[0].sites[0];
            CHILD_CHECK(site.entries.size() == 2 && site.entries[0] == "__closure_sat_T0_n1_ri" &&
                        site.entries[1] == "__closure_sat_T1_n1_ri");
            const std::vector<std::string> extra = eco::armImportNames(**facts, *resolved);
            auto m = eco::buildUnitModuleFor(*mod, **facts, e.plan(), u, extra);
            CHILD_CHECK(!!m);
            for (const std::string &entry : site.entries) {
                auto f = (*m)->lookupSymbol<mlir::LLVM::LLVMFuncOp>(entry);
                CHILD_CHECK(f && !f.isExternal() && f.getLinkage() == mlir::LLVM::Linkage::AvailableExternally);
            }
            for (const std::string &d : resolved->functions[0].sites[0].descs) {
                auto g = (*m)->lookupSymbol<mlir::LLVM::GlobalOp>(d);
                CHILD_CHECK(g && g.getInitializerRegion().empty() && !g.getValueAttr());
            }
            eco::UnitRequest hot = eco::hotUnitRequestFor(e.plan(), u, e.request(u).lowering);
            hot.feedback = resolved;
            auto lowered = eco::lowerUnitModule(**m, hot);
            CHILD_CHECK(!!lowered && lowered->abiStable);
            std::fprintf(stderr, "  applied sites %u arms %u emitted %u inlined %u\n", lowered->profileApplied.sites,
                         lowered->profileApplied.arms, lowered->profileApplied.armsEmitted,
                         lowered->profileApplied.armsInlined);
            CHILD_CHECK(lowered->profileApplied.sites == 1 && lowered->profileApplied.arms == 2 &&
                        lowered->profileApplied.armsEmitted == 2 && lowered->profileApplied.armsInlined == 2);
            std::set<std::string> undef;
            CHILD_CHECK(undefinedSymbols(lowered->object->getMemBufferRef(), undef));
            for (const std::string &entry : site.entries)
                CHILD_CHECK(undef.count(entry) == 0 && undef.count("__eco_slot." + entry) == 0);
            // The unresolved feedback names no entry to call.
            eco::UnitRequest bare = hot;
            bare.feedback = fb;
            auto m2 = e.buildUnitModule(u);
            CHILD_CHECK(!!m2);
            auto plain = eco::lowerUnitModule(**m2, bare);
            CHILD_CHECK(!!plain && plain->profileApplied.arms == 0 && plain->profileApplied.armsEmitted == 0);
            return 0;
        }) == 0);
        p->finishForExit();
        return 0;
    });
}

/// Checks how a function and a descriptor that no member of a unit refers to come into its module when they are asked
/// for, as those of an arm are. `T4` is too large to copy, and becomes a hidden declaration, as does its descriptor.
/// `T0` is small and becomes an `available_externally` copy. A name that the program does not have is ignored.
void testArmDeclFromExtraction() {
    inChild([] {
        LOAD_OR_FAIL(p, siteFixture(), profileOptions(UnitProfiling::Targets));
        LazyEngine &e = *p->engine;
        auto mod = e.sourceModule();
        CHILD_CHECK(!!mod);
        const eco::SplitFactsParams tp = eco::splitFactsParamsForLevel(eco::jit::kTierUpLevel);
        auto facts = eco::buildSplitFacts(*mod, tp.imports, tp.leafMaxOps, tp.soloThreshold);
        CHILD_CHECK(!!facts);
        const uint32_t u = unitOf(e, "apply1");
        auto m = eco::buildUnitModuleFor(*mod, **facts, e.plan(), u, {"T4", "T0", descOf("T4")});
        CHILD_CHECK(!!m);
        auto t4 = (*m)->lookupSymbol<mlir::LLVM::LLVMFuncOp>("T4");
        CHILD_CHECK(t4 && t4.isExternal() && t4.getVisibility_() == mlir::LLVM::Visibility::Hidden);
        auto t0 = (*m)->lookupSymbol<mlir::LLVM::LLVMFuncOp>("T0");
        CHILD_CHECK(t0 && !t0.isExternal() && t0.getLinkage() == mlir::LLVM::Linkage::AvailableExternally);
        auto d = (*m)->lookupSymbol<mlir::LLVM::GlobalOp>(descOf("T4"));
        CHILD_CHECK(d && d.getInitializerRegion().empty() && d.getVisibility_() == mlir::LLVM::Visibility::Hidden);
        // Unknown names are ignored.
        auto m2 = eco::buildUnitModuleFor(*mod, **facts, e.plan(), u, {"no_such_symbol"});
        CHILD_CHECK(!!m2);
        p->finishForExit();
        return 0;
    });
}

/// Checks that attaching the arms to `apply2` changes the text of its LLVM IR but not the number of its lines. The
/// lines themselves are not compared, so this shows only that no instruction was added or removed on balance.
void testArmsAddNoInstruction() {
    inChild([] {
        LOAD_OR_FAIL(p, siteFixture(), profileOptions(UnitProfiling::Targets));
        LazyEngine &e = *p->engine;
        CHILD_CHECK(onHeap(*p, [&]() -> int {
            e.markMainStarted();
            CHILD_CHECK(p->entry() == siteResult());
            CHILD_CHECK(tierJob(e, "apply2") == 0);
            const uint32_t u = unitOf(e, "apply2");
            auto mod = e.sourceModule();
            CHILD_CHECK(!!mod);
            const eco::SplitFactsParams tp = eco::splitFactsParamsForLevel(eco::jit::kTierUpLevel);
            auto facts = eco::buildSplitFacts(*mod, tp.imports, tp.leafMaxOps, tp.soloThreshold);
            CHILD_CHECK(!!facts);
            auto resolved = eco::resolveFeedbackArms(**facts, e.profileFeedback(u));
            CHILD_CHECK(resolved != nullptr);
            auto census = [&](std::shared_ptr<const eco::UnitFeedback> f) -> std::string {
                auto m = eco::buildUnitModuleFor(*mod, **facts, e.plan(), u);
                if (!m) { llvm::consumeError(m.takeError()); return ""; }
                eco::UnitRequest r = eco::hotUnitRequestFor(e.plan(), u, e.request(u).lowering);
                r.feedback = std::move(f);
                auto t = eco::feedbackCensus(**m, r, nullptr);
                if (!t) { llvm::consumeError(t.takeError()); return ""; }
                return functionText(*t, "apply2");
            };
            const std::string plain = census(nullptr), armed = census(resolved);
            CHILD_CHECK(!plain.empty() && !armed.empty() && plain != armed);
            CHILD_CHECK(armed.find("eco-sat-arms") != std::string::npos || armed.find("#") != std::string::npos);
            auto lines = [](const std::string &t) {
                size_t n = 0;
                for (char c : t) n += c == '\n';
                return n;
            };
            CHILD_CHECK(lines(plain) == lines(armed));
            return 0;
        }) == 0);
        p->finishForExit();
        return 0;
    });
}

// The engine around the profile, on the same fixture

/// Returns the index of the function `name` in the program, which must have it: for an unknown name the result is 0.
uint32_t fnOf(const LazyEngine &e, const std::string &name) { return e.plan().index.byName.lookup(name); }

/// Has the unit of `name` published, as a first call would, but calls nothing, so no heap is needed.
/// Returns 0 if that worked. Its profile block and layout exist afterwards, if it has them.
int linkUnit(LazyEngine &e, const char *name) {
    CHILD_CHECK(e.resolve(fnOf(e, name)) != nullptr);
    return 0;
}

/// The functions of `siteFixture` that have a generic call site, one each. In a load with one function per unit they
/// are also the heads, or first functions, of four units.
constexpr const char *kSiteUnits[] = {"apply1", "apply2", "apply5", "applyw"};

/// Checks that the lowering refuses a profile at tier 1, a profile of the data unit, and feedback at tier 0, each with
/// a message of its own, and that the engine's own request for the data unit asks for no profile. A tier-0 lowering
/// with a profile gives `apply1` a layout with one site and `T0`, which has none, an empty one.
void testRefusedRequests() {
    inChild([] {
        LoadOptions o = profileOptions(UnitProfiling::Targets);
        LOAD_OR_FAIL(p, siteFixture(), o);
        LazyEngine &e = *p->engine;
        const uint32_t apply1 = unitOf(e, "apply1");
        CHILD_CHECK(e.request(apply1).profiling == UnitProfiling::Targets);
        CHILD_CHECK(e.request(e.dataUnitId()).profiling == UnitProfiling::None);
        // The refusal is the request's: every case lowers apply1's module.
        auto refused = [&](eco::UnitRequest r, const char *what) -> int {
            auto m = e.buildUnitModule(apply1);
            CHILD_CHECK(!!m);
            auto l = eco::lowerUnitModule(**m, r);
            CHILD_CHECK(!l);
            const std::string text = llvm::toString(l.takeError());
            CHILD_CHECK(text.find("CGEN_112") != std::string::npos && text.find(what) != std::string::npos);
            return 0;
        };
        eco::UnitRequest hot = eco::hotUnitRequestFor(e.plan(), apply1, e.request(apply1).lowering);
        hot.profiling = UnitProfiling::Targets;
        CHILD_CHECK(refused(hot, "tier-1") == 0);
        eco::UnitRequest data = e.request(e.dataUnitId());
        data.profiling = UnitProfiling::Targets;
        CHILD_CHECK(refused(data, "data unit") == 0);
        auto l = lowerWith(e, apply1, UnitProfiling::Targets);
        CHILD_CHECK(!!l && l->profile.functions.size() == 1 && l->profile.functions[0].sites.size() == 1 &&
                    l->profile.words == eco::kProfileSiteWords);
        auto t0 = lowerWith(e, unitOf(e, "T0"), UnitProfiling::Targets);
        CHILD_CHECK(!!t0 && t0->profile.empty());
        eco::UnitRequest r0 = e.request(apply1);
        auto fb = std::make_shared<eco::UnitFeedback>();
        fb->digest = std::string(64, '0');
        r0.feedback = fb;
        CHILD_CHECK(refused(r0, "tier-0") == 0);
        p->finishForExit();
        return 0;
    });
}

/// Checks, for each unit with a call site, that its profiled object refers to exactly one outside symbol that the
/// unprofiled one does not refer to: the unit's profile block. The names of the bodies and the lists of the GC report
/// compared here are the same for both objects. For three units without a call site, the layout is empty and the object
/// names no profile block.
void testObjectNamesItsBlock() {
    inChild([] {
        LoadOptions o = profileOptions(UnitProfiling::Targets);
        LOAD_OR_FAIL(p, siteFixture(), o);
        LazyEngine &e = *p->engine;
        for (const char *name : kSiteUnits) {
            const uint32_t u = unitOf(e, name);
            auto plain = lowerWith(e, u, UnitProfiling::None);
            auto prof = lowerWith(e, u, UnitProfiling::Targets);
            CHILD_CHECK(plain && prof);
            std::set<std::string> pu, qu;
            CHILD_CHECK(undefinedSymbols(plain->object->getMemBufferRef(), pu));
            CHILD_CHECK(undefinedSymbols(prof->object->getMemBufferRef(), qu));
            std::set<std::string> more;
            for (const std::string &n : qu)
                if (!pu.count(n)) more.insert(n);
            CHILD_CHECK(more == std::set<std::string>{std::string(eco::kUnitProfilePrefix) + name});
            CHILD_CHECK(plain->profile.empty() && prof->profile.functions.size() == 1);
            CHILD_CHECK(prof->gcReport.allDefs == plain->gcReport.allDefs &&
                        prof->gcReport.stampedDefs == plain->gcReport.stampedDefs &&
                        prof->gcReport.leafDecls == plain->gcReport.leafDecls);
            CHILD_CHECK(prof->bodies == plain->bodies && prof->abiStable);
            const auto &names = prof->externalNames;
            CHILD_CHECK(std::count(names.begin(), names.end(), std::string(eco::kUnitProfilePrefix) + name) == 1);
        }
        for (const char *name : {"T0", "pick2", "eco_main"}) {
            auto none = lowerWith(e, unitOf(e, name), UnitProfiling::Targets);
            CHILD_CHECK(none && none->profile.empty());
            std::set<std::string> lu;
            CHILD_CHECK(undefinedSymbols(none->object->getMemBufferRef(), lu));
            for (const std::string &n : lu) CHILD_CHECK(n.rfind(eco::kUnitProfilePrefix, 0) != 0);
        }
        p->finishForExit();
        return 0;
    });
}

/// Checks, for each unit with a call site, that the stack map sections of its profiled object have as many bytes as
/// those of the unprofiled one. The counting code is added after the pass that makes safepoints, so a call in it would
/// not show here. `testObjectNamesItsBlock` shows that the profiled object refers to no outside function that the
/// unprofiled one does not refer to.
void testNoCallNoSafepoint() {
    inChild([] {
        LOAD_OR_FAIL(p, siteFixture(), profileOptions(UnitProfiling::Targets));
        LazyEngine &e = *p->engine;
        auto stackMapBytes = [](llvm::MemoryBufferRef object) -> int64_t {
            auto obj = llvm::object::ObjectFile::createObjectFile(object);
            if (!obj) {
                llvm::consumeError(obj.takeError());
                return -1;
            }
            int64_t bytes = 0;
            for (const llvm::object::SectionRef &sec : (*obj)->sections()) {
                auto name = sec.getName();
                if (name && *name == ".llvm_stackmaps") bytes += (int64_t)sec.getSize();
                if (!name) llvm::consumeError(name.takeError());
            }
            return bytes;
        };
        for (const char *name : kSiteUnits) {
            const uint32_t u = unitOf(e, name);
            auto plain = lowerWith(e, u, UnitProfiling::None);
            auto prof = lowerWith(e, u, UnitProfiling::Targets);
            CHILD_CHECK(plain && prof);
            const int64_t a = stackMapBytes(plain->object->getMemBufferRef());
            const int64_t b = stackMapBytes(prof->object->getMemBufferRef());
            std::fprintf(stderr, "  %s: stack maps %lld / %lld bytes\n", name, (long long)a, (long long)b);
            CHILD_CHECK(a >= 0 && a == b);
        }
        p->finishForExit();
        return 0;
    });
}

/// Checks, for each unit that may tier, that the profile layout computed from its tier-0 module equals the one computed
/// from its tier-1 module, which is cloned from the same program with the split facts of the tier-1 level. That covers
/// the hashes, the sites and their words. At least four functions with a site must have been compared.
void testHashesEqualAcrossTiers() {
    inChild([] {
        LoadOptions o = profileOptions(UnitProfiling::Targets);
        unsetenv("ECO_JIT_UNIT_MAX_OPS");   // the default size, so a unit can have several members
        LOAD_OR_FAIL(p, siteFixture(), o);
        LazyEngine &e = *p->engine;
        auto mod = e.sourceModule();
        CHILD_CHECK(!!mod);
        const eco::SplitFactsParams tp = eco::splitFactsParamsForLevel(eco::jit::kTierUpLevel);
        auto tierFacts = eco::buildSplitFacts(*mod, tp.imports, tp.leafMaxOps, tp.soloThreshold);
        CHILD_CHECK(!!tierFacts);
        uint32_t compared = 0;
        for (uint32_t u = 0; u < e.plan().units.size(); ++u) {
            if (!e.tierEligible(u)) continue;
            auto base = e.buildUnitModule(u);
            auto hot = eco::buildUnitModuleFor(*mod, **tierFacts, e.plan(), u);
            CHILD_CHECK(base && hot);
            auto lb = eco::profileCensus(**base, e.request(u));
            auto lh = eco::profileCensus(**hot, eco::hotUnitRequestFor(e.plan(), u, e.request(u).lowering));
            CHILD_CHECK(lb && lh);
            CHILD_CHECK(*lb == *lh);
            compared += (uint32_t)lb->functions.size();
        }
        std::fprintf(stderr, "  %u functions with sites compared\n", compared);
        CHILD_CHECK(compared >= 4);
        p->finishForExit();
        return 0;
    });
}

/// Checks what changes the hash of a function. In three variants of the fixture `apply1` also combines the call's
/// result with a constant. Another constant gives the same hash, and another operation a different one.
void testHashChanges() {
    auto census = [](const std::string &text, std::string &hash) {
        ForkedChild::ChildResult r = ForkedChild::runInChild([&] {
            LoadOptions o = profileOptions(UnitProfiling::Targets);
            LOAD_OR_FAIL(p, text, o);
            LazyEngine &e = *p->engine;
            const uint32_t u = unitOf(e, "apply1");
            auto m = e.buildUnitModule(u);
            CHILD_CHECK(!!m);
            auto layout = eco::profileCensus(**m, e.request(u));
            CHILD_CHECK(!!layout && layout->functions.size() == 1);
            std::fprintf(stderr, "HASH=%s\n", layout->functions[0].hash.c_str());
            p->finishForExit();
            return 0;
        });
        const size_t at = r.stderrText.find("HASH=");
        if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0 || at == std::string::npos) {
            std::fprintf(stderr, "%s\n", r.stderrText.c_str());
            return false;
        }
        hash = r.stderrText.substr(at + 5, 16);
        return true;
    };
    const std::string fixture = siteFixture();
    const std::string from =
        "  func.func @apply1(%c: !eco.value, %x: i64) -> i64 {\n"
        "    %v = \"eco.papExtend\"(%c, %x) {slot_kinds = array<i8: 1>, remaining_arity = 1 : i64} : (!eco.value, i64) -> i64\n"
        "    return %v : i64\n  }\n";
    auto variant = [&](const char *k, const char *op) {
        std::string s = fixture;
        const size_t at = s.find(from);
        TEST_ASSERT(at != std::string::npos);
        return s.replace(at, from.size(),
                         std::string("  func.func @apply1(%c: !eco.value, %x: i64) -> i64 {\n"
                                     "    %v = \"eco.papExtend\"(%c, %x) {slot_kinds = array<i8: 1>, remaining_arity = 1 : i64} : (!eco.value, i64) -> i64\n"
                                     "    %k = arith.constant ") + k + " : i64\n    %r = " + op +
                             " %v, %k : i64\n    return %r : i64\n  }\n");
    };
    std::string h0, hConst, hOp;
    TEST_ASSERT(census(variant("10", "arith.muli"), h0));
    TEST_ASSERT(census(variant("11", "arith.muli"), hConst));
    TEST_ASSERT(census(variant("10", "arith.xori"), hOp));
    std::fprintf(stderr, "  hashes %s %s %s\n", h0.c_str(), hConst.c_str(), hOp.c_str());
    TEST_ASSERT(h0.size() == 16 && h0 == hConst);
    TEST_ASSERT(hOp != h0);
}

/// Checks that in a code slab of 1 MiB, too small for the arena, the profile is turned off with a reason, `apply1` is
/// not profiled, and the program still gives the right result.
void testSmallSlab() {
    inChild([] {
        LoadOptions o = profileOptions(UnitProfiling::Targets);
        o.engine.codeSlabBytes = 1u << 20;
        LOAD_OR_FAIL(p, siteFixture(), o);
        LazyEngine &e = *p->engine;
        CHILD_CHECK(e.profileArena() == nullptr && e.profileOff().rfind("slab", 0) == 0);
        CHILD_CHECK(e.unitProfiling(unitOf(e, "apply1")) == UnitProfiling::None);
        CHILD_CHECK(e.request(unitOf(e, "apply1")).profiling == UnitProfiling::None);
        CHILD_CHECK(onHeap(*p, [&]() -> int {
            e.markMainStarted();
            CHILD_CHECK(p->entry() == siteResult());
            return 0;
        }) == 0);
        p->finishForExit();
        return 0;
    });
}

/// Checks that the engine does not link a tier-0 object whose profile block does not fit its unit: one that names the
/// block of another unit too, one that names a block although it was lowered without a profile, and one whose layout
/// has words although it names no block. Each error says that nothing stayed linked, and `apply1` and `apply2` have
/// no block. Both can then still be linked, and get blocks of their own.
void testForeignProfileRefused() {
    inChild([] {
        LoadOptions o = profileOptions(UnitProfiling::Targets);
        LOAD_OR_FAIL(p, siteFixture(), o);
        LazyEngine &e = *p->engine;
        const uint32_t apply1 = unitOf(e, "apply1"), apply2 = unitOf(e, "apply2"), t0 = unitOf(e, "T0");
        auto refused = [&](uint32_t u, UnitProfiling form, const std::string &extra, bool dropOwn) -> int {
            auto l = lowerWith(e, u, form);
            CHILD_CHECK(!!l);
            if (!extra.empty()) l->externalNames.push_back(extra);
            if (dropOwn)
                l->externalNames.erase(std::remove_if(l->externalNames.begin(), l->externalNames.end(),
                                                      [](const std::string &n) {
                                                          return n.rfind(eco::kUnitProfilePrefix, 0) == 0;
                                                      }),
                                       l->externalNames.end());
            LazyEngine::MutatorParked parked(e);
            llvm::Error err = e.linkAndPublish(u, std::move(*l));
            CHILD_CHECK(!!err);
            const bool noTrace = err.isA<eco::jit::LinkLeftNoTrace>();
            const std::string text = llvm::toString(std::move(err));
            CHILD_CHECK(noTrace && text.find("CGEN_112") != std::string::npos);
            return 0;
        };
        CHILD_CHECK(refused(apply1, UnitProfiling::Targets, std::string(eco::kUnitProfilePrefix) + "apply2", false) == 0);
        CHILD_CHECK(refused(t0, UnitProfiling::None, std::string(eco::kUnitProfilePrefix) + "T0", false) == 0);
        CHILD_CHECK(refused(apply2, UnitProfiling::Targets, "", true) == 0);
        CHILD_CHECK(e.profileBlock(apply1) == 0 && e.profileBlock(apply2) == 0);
        e.markMainStarted();
        CHILD_CHECK(linkUnit(e, "apply1") == 0 && linkUnit(e, "apply2") == 0);
        CHILD_CHECK(e.profileBlock(apply1) != 0 && e.profileLayout(apply1).words == eco::kProfileSiteWords);
        CHILD_CHECK(e.profileBlock(apply2) != 0 && e.profileBlock(apply2) != e.profileBlock(apply1));
        p->finishForExit();
        return 0;
    });
}

/// Checks that the feedback of `apply2` does not exist after a run and does after its tier job, with the expected text,
/// and what the unit log holds at the exit: the kind of profile in its header, one row for the arena, one row of
/// `profile.csv` for each of the four units with a layout, and the first line of `feedback.txt`. The row of `apply2`
/// shows its two arms and that its profile was read for tier 1. Those of the others show that it was read at the exit.
///
/// The directory it makes under `/tmp` is left behind.
void testTierJobReadsProfile() {
    inChild([] {
        LoadOptions o = profileOptions(UnitProfiling::Targets);
        char dir[] = "/tmp/eco-profile-XXXXXX";
        CHILD_CHECK(mkdtemp(dir) != nullptr);
        const std::string prefix = std::string(dir) + "/u";
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        LOAD_OR_FAIL(p, siteFixture(), o);
        LazyEngine &e = *p->engine;
        const uint32_t a2 = unitOf(e, "apply2");
        CHILD_CHECK(onHeap(*p, [&]() -> int {
            e.markMainStarted();
            CHILD_CHECK(p->entry() == siteResult());
            CHILD_CHECK(e.profileFeedback(a2) == nullptr);
            CHILD_CHECK(tierJob(e, "apply2") == 0);
            return 0;
        }) == 0);
        p->finishForExit();
        auto fb = e.profileFeedback(a2);
        CHILD_CHECK(fb != nullptr && fb->digest.size() == 64 && fb->functions.size() == 1);
        CHILD_CHECK(fb->text == "m 0 " + e.profileLayout(a2).functions[0].hash + "\ns 0 " + descOf("T0") + " " +
                                    descOf("T1") + "\n");
        std::ifstream ev(prefix + ".events.csv");
        std::string first;
        std::getline(ev, first);
        CHILD_CHECK(first.find(" tier_profile=targets") != std::string::npos);
        std::ifstream ob(prefix + ".objects.csv");
        std::string line;
        uint32_t arenaRows = 0;
        while (std::getline(ob, line))
            arenaRows += line.rfind("profile,-7,", 0) == 0;
        CHILD_CHECK(arenaRows == 1);
        std::ifstream pc(prefix + ".profile.csv");
        std::getline(pc, line);
        CHILD_CHECK(line == "unit,functions,matched,mismatch,sites,armed,arms,emitted,inlined,fallback,void,read");
        uint32_t rows = 0, tierRows = 0;
        while (std::getline(pc, line)) {
            if (line.empty()) continue;
            ++rows;
            std::fprintf(stderr, "  profile.csv: %s\n", line.c_str());
            if (line.rfind(std::to_string(a2) + ",", 0) == 0) {
                ++tierRows;
                // functions 1, matched 1, mismatch 0, sites 1, armed 1, arms 2, emitted 2, ..., read at tier-up
                CHILD_CHECK(line.rfind(std::to_string(a2) + ",1,1,0,1,1,2,2,", 0) == 0);
                CHILD_CHECK(line.size() > 7 && line.substr(line.size() - 7) == ",0,tier");
            } else {
                CHILD_CHECK(line.size() > 7 && line.substr(line.size() - 7) == ",0,exit");
            }
        }
        CHILD_CHECK(rows == 4 && tierRows == 1);
        std::ifstream fd(prefix + ".feedback.txt");
        CHILD_CHECK(std::getline(fd, line) && line.rfind("# eco-run feedback v2 ", 0) == 0);
        return 0;
    });
}

/// Checks that there is no profile unless it is asked for in a run that starts at level 0. With `None`, the default of
/// `LoadOptions`, there is no arena, no unit is profiled, the block of `apply1` has no address even after its unit is
/// linked, and the engine keeps no names of descriptors. With `Targets` at base level 1, there is no arena and `apply1`
/// is not profiled.
void testNotProfiledWhenOff() {
    inChild([] {
        LoadOptions o = profileOptions(UnitProfiling::None);
        CHILD_CHECK(LoadOptions().tierProfile == UnitProfiling::None);
        LOAD_OR_FAIL(p, siteFixture(), o);
        LazyEngine &e = *p->engine;
        CHILD_CHECK(e.profileArena() == nullptr);
        for (uint32_t u = 0; u <= e.dataUnitId(); ++u)
            CHILD_CHECK(e.unitProfiling(u) == UnitProfiling::None && e.request(u).profiling == UnitProfiling::None);
        e.markMainStarted();
        CHILD_CHECK(linkUnit(e, "apply1") == 0);
        auto at = e.jit().lookupAll({std::string(eco::kUnitProfilePrefix) + "apply1"});
        CHILD_CHECK(!at);
        llvm::consumeError(at.takeError());
        CHILD_CHECK(e.descriptorNames() == nullptr);
        p->finishForExit();
        return 0;
    });
    inChild([] {
        LoadOptions o = profileOptions(UnitProfiling::Targets);
        o.optLevel = 1;
        LOAD_OR_FAIL(p, siteFixture(), o);
        LazyEngine &e = *p->engine;
        CHILD_CHECK(e.profileArena() == nullptr && e.unitProfiling(unitOf(e, "apply1")) == UnitProfiling::None);
        p->finishForExit();
        return 0;
    });
}

/// Checks that the monitor, which looks for hot units, reads the profile itself when it finds one, so that the feedback
/// does not depend on how long the tier job is queued.
///
/// `tierHoldLower` makes a tier job wait before it reads the profile, until the exit cancels it. The feedback of
/// `apply2` must appear all the same, with its two arms, within a wait of 2000 sleeps of a millisecond. At the end no
/// tier work may be in flight. That the job had not gone on by then is not checked.
void testSnapshotAtVerdict() {
    inChild([] {
        LoadOptions o = profileOptions(UnitProfiling::Targets, /*hotCalls=*/256);
        o.tierCountScanNs = 1'000'000;
        o.tierHoldLower = true;
        LOAD_OR_FAIL(p, siteFixture(), o);
        LazyEngine &e = *p->engine;
        CHILD_CHECK(onHeap(*p, [&]() -> int {
            e.markMainStarted();
            CHILD_CHECK(p->entry() == siteResult());
            const uint32_t a2 = unitOf(e, "apply2");
            std::shared_ptr<const eco::UnitFeedback> fb;
            for (int k = 0; k < 2000 && !(fb = e.profileFeedback(a2)); ++k)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHILD_CHECK(fb != nullptr);
            CHILD_CHECK(siteLines(fb->text) == (std::vector<std::string>{"s 0 " + descOf("T0") + " " + descOf("T1")}));
            CHILD_CHECK(e.profileSummary().read >= 1);
            return 0;
        }) == 0);
        p->finishForExit();
        CHILD_CHECK(eco::jit::UnitScheduler::tierWorkInFlightForTest() == 0);
        return 0;
    });
}

/// Checks that the profile leaves alone what it does not concern. `T0`, which has no call site, gives the same object
/// with and without a profile. A tier-1 lowering of `apply1` gives the same object without feedback and with feedback
/// for a member that the unit does not have, which is counted as a mismatch. In a load without a profile, the requests
/// of four units have neither a profile nor feedback, and neither do the lines they add to a cache key.
void testUnprofiledObjectUnchanged() {
    inChild([] {
        LOAD_OR_FAIL(p, siteFixture(), profileOptions(UnitProfiling::Targets));
        LazyEngine &e = *p->engine;
        const uint32_t t0 = unitOf(e, "T0"), a1 = unitOf(e, "apply1");
        auto a = lowerWith(e, t0, UnitProfiling::None);
        auto b = lowerWith(e, t0, UnitProfiling::Targets);
        CHILD_CHECK(a && b && a->object->getBuffer() == b->object->getBuffer() && b->profile.empty());
        auto m = e.buildUnitModule(a1);
        CHILD_CHECK(!!m);
        eco::UnitRequest hot = eco::hotUnitRequestFor(e.plan(), a1, e.request(a1).lowering);
        auto plain = eco::lowerUnitModule(**m, hot);
        auto fb = std::make_shared<eco::UnitFeedback>();
        eco::FeedbackFunction ff;
        ff.member = 7;   // no such member
        ff.hash = std::string(16, '0');
        ff.sites.push_back({0, 1, {descOf("T0")}, {"__closure_sat_T0_n1_ri"}});
        fb->functions.push_back(ff);
        fb->text = "m 7 0000000000000000\ns 0 " + descOf("T0") + "\n";
        fb->digest = std::string(64, 'a');
        hot.feedback = fb;
        auto m2 = e.buildUnitModule(a1);
        CHILD_CHECK(!!m2);
        auto stray = eco::lowerUnitModule(**m2, hot);
        CHILD_CHECK(plain && stray && plain->object->getBuffer() == stray->object->getBuffer());
        CHILD_CHECK(stray->profileApplied.mismatch == 1 && stray->profileApplied.arms == 0 &&
                    plain->profileApplied.matched == 0 && plain->profileApplied.mismatch == 0);
        p->finishForExit();
        return 0;
    });
    inChild([] {
        LOAD_OR_FAIL(p, siteFixture(), profileOptions(UnitProfiling::None));
        LazyEngine &e = *p->engine;
        for (const char *name : {"apply1", "applyw", "T0", "eco_main"}) {
            eco::UnitRequest r = e.request(unitOf(e, name));
            CHILD_CHECK(r.profiling == UnitProfiling::None && !r.feedback);
            std::string lines;
            eco::jit::appendUnitRequestKey(r, lines);
            CHILD_CHECK(lines.find("profiling=") == std::string::npos && lines.find("feedback=") == std::string::npos);
        }
        p->finishForExit();
        return 0;
    });
}

/// Checks that feedback with a wrong hash is not used: the lowering counts a mismatch, attaches no arm, and its object
/// is that of a lowering without feedback, byte for byte. With the right hash the function matches and its site is
/// given two arms. Whether those are built is not checked: the module here lacks the copies that `armImportNames` asks
/// for.
void testHashMismatchNoArms() {
    inChild([] {
        LOAD_OR_FAIL(p, siteFixture(), profileOptions(UnitProfiling::Targets));
        LazyEngine &e = *p->engine;
        CHILD_CHECK(onHeap(*p, [&]() -> int {
            e.markMainStarted();
            CHILD_CHECK(p->entry() == siteResult());
            CHILD_CHECK(tierJob(e, "apply2") == 0);
            return 0;
        }) == 0);
        const uint32_t u = unitOf(e, "apply2");
        auto mod = e.sourceModule();
        CHILD_CHECK(!!mod);
        const eco::SplitFactsParams tp = eco::splitFactsParamsForLevel(eco::jit::kTierUpLevel);
        auto facts = eco::buildSplitFacts(*mod, tp.imports, tp.leafMaxOps, tp.soloThreshold);
        CHILD_CHECK(!!facts);
        auto good = eco::resolveFeedbackArms(**facts, e.profileFeedback(u));
        CHILD_CHECK(good != nullptr && good->functions.size() == 1);
        auto bad = std::make_shared<eco::UnitFeedback>(*good);
        bad->functions[0].hash[0] = bad->functions[0].hash[0] == '0' ? '1' : '0';
        bad->digest = std::string(64, 'b');
        eco::UnitRequest hot = eco::hotUnitRequestFor(e.plan(), u, e.request(u).lowering);
        auto lower = [&](std::shared_ptr<const eco::UnitFeedback> f) {
            eco::UnitRequest r = hot;
            r.feedback = std::move(f);
            auto m = e.buildUnitModule(u);
            if (!m) return llvm::Expected<eco::LoweredUnit>(m.takeError());
            return eco::lowerUnitModule(**m, r);
        };
        auto plain = lower(nullptr), mism = lower(bad), match = lower(good);
        CHILD_CHECK(plain && mism && match);
        CHILD_CHECK(mism->profileApplied.mismatch == 1 && mism->profileApplied.matched == 0 &&
                    mism->profileApplied.arms == 0);
        CHILD_CHECK(mism->object->getBuffer() == plain->object->getBuffer());
        CHILD_CHECK(match->profileApplied.matched == 1 && match->profileApplied.sites == 1 &&
                    match->profileApplied.arms == 2);
        p->finishForExit();
        return 0;
    });
}

/// Checks that a second load with the same cache gives the four units with a call site the layouts of the first load,
/// and a profile block. In it the cache must have been hit at least four times. The hits are counted over all objects,
/// so that these four units were among them is not checked.
void testCacheHitKeepsLayout() {
    inChild([] {
        static MapCache cache;
        std::map<std::string, ProfileLayout> first;
        for (int run = 0; run < 2; ++run) {
            LoadOptions o = profileOptions(UnitProfiling::Targets);
            o.unitCache = &cache;
            const uint64_t hitsBefore = cache.hits;
            LOAD_OR_FAIL(p, siteFixture(), o);
            LazyEngine &e = *p->engine;
            e.markMainStarted();
            for (const char *name : kSiteUnits) {
                CHILD_CHECK(linkUnit(e, name) == 0);
                const ProfileLayout l = e.profileLayout(unitOf(e, name));
                CHILD_CHECK(l.words == eco::kProfileSiteWords && e.profileBlock(unitOf(e, name)) != 0);
                if (run == 0) first[name] = l;
                else CHILD_CHECK(l == first[name]);
            }
            p->finishForExit();
            if (run == 1) {
                std::fprintf(stderr, "  run 2: %llu hits\n", (unsigned long long)(cache.hits - hitsBefore));
                CHILD_CHECK(cache.hits - hitsBefore >= 4);
            }
        }
        return 0;
    });
}

/// Checks that a tier-1 object made with one run's feedback is found by a later run that has other feedback. The
/// program's manifest makes that possible, which records for a unit the feedback of the last request whose key was
/// computed.
///
/// Four loads share the caches. Each brings `apply2` to tier 1, from a cached object or a new one, and checks the
/// program's result before and after:
///
/// 1. With the usual minimum of calls, there is feedback, and no tier-1 object is found.
/// 2. With a minimum that no site reaches, there is none. The second lookup, with the feedback that the manifest
///    recorded, finds the object of load 1.
/// 3. As load 2, but with the second lookup turned off. Nothing is looked up that way.
/// 4. As load 1. There is feedback again, but the manifest now has the request of load 3, which had none, so the first
///    lookup finds nothing and the second finds the object of load 3.
void testFeedbackFallback() {
    inChild([] {
        static MapCache cache;
        static MemoryProgramCache prog;
        eco::jit::ProgramKey key;
        key.digest[0] = 3;
        struct Run {
            eco::jit::ProfileSummary ps;
            bool withFeedback = false;
        };
        auto runOnce = [&](int64_t min, bool fallback, Run &out) -> int {
            LoadOptions o = profileOptions(UnitProfiling::Targets);
            o.unitCache = &cache;
            o.programCache = &prog;
            o.programKey = key;
            o.tierProfileMin = min;
            o.tierFeedbackFallback = fallback;
            o.verbose = true;
            LOAD_OR_FAIL(p, siteFixture(), o);
            LazyEngine &e = *p->engine;
            const uint32_t a2 = unitOf(e, "apply2");
            CHILD_CHECK(onHeap(*p, [&]() -> int {
                CHILD_CHECK(tierSites(e, *p, {"apply2"}) == 0);
                return 0;
            }) == 0);
            out.ps = e.profileSummary();
            out.withFeedback = e.profileFeedback(a2) != nullptr;
            p->engine->finishForExit();
            if (p->programStore)
                p->programStore->settle();
            p->finishForExit();
            std::fprintf(stderr, "  min %lld fallback %d: feedback %d, tier hits %llu, fallback %llu of %llu\n",
                         (long long)min, (int)fallback, (int)out.withFeedback, (unsigned long long)out.ps.tierHits,
                         (unsigned long long)out.ps.fallbackHits, (unsigned long long)out.ps.fallbackLookups);
            return 0;
        };
        const int64_t never = int64_t(1) << 32;
        Run r1, r2, r3, r4;
        CHILD_CHECK(runOnce(-1, true, r1) == 0);
        CHILD_CHECK(r1.withFeedback && r1.ps.tierHits == 0 && r1.ps.fallbackHits == 0);
        CHILD_CHECK(prog.items.count(eco::jit::ProgramItem::Manifest) == 1);
        CHILD_CHECK(runOnce(never, true, r2) == 0);
        CHILD_CHECK(!r2.withFeedback && r2.ps.fallbackLookups == 1 && r2.ps.fallbackHits == 1);
        CHILD_CHECK(r2.ps.armsEmitted == 0);   // always 0 for a unit without feedback
        CHILD_CHECK(runOnce(never, false, r3) == 0);
        CHILD_CHECK(!r3.withFeedback && r3.ps.fallbackLookups == 0 && r3.ps.fallbackHits == 0);
        CHILD_CHECK(runOnce(-1, true, r4) == 0);
        CHILD_CHECK(r4.withFeedback && r4.ps.tierHits == 0 && r4.ps.fallbackHits == 1);
        return 0;
    });
}

/// Checks how `settleProfileLayout` corrects a layout for sites that have lost their counting code. If the only site is
/// lost and the object names no block, the layout has no words and its function and site are marked as lost. If one of
/// two is lost, only that one is marked, and the words stay. The layout without words is also equal after its facts
/// were encoded and decoded.
void testAllLostNamesNoBlock() {
    ProfileLayout l = siteLayout();
    eco::ProfilePoints all;
    all.sites.resize(1);
    all.siteLost = {1};
    ProfileLayout partial = l;
    ProfileFunction g = l.functions[0];
    g.member = 2;
    g.sites[0].word = (int32_t)eco::kProfileSiteWords;
    partial.functions.push_back(g);
    partial.words = 2 * eco::kProfileSiteWords;
    eco::ProfilePoints some;
    some.sites.resize(2);
    some.sites[1].function = 1;
    some.siteLost = {1, 0};
    eco::settleProfileLayout(l, all, /*namesBlock=*/false);
    TEST_ASSERT(l.words == 0 && l.functions.size() == 1 && l.functions[0].lost && !l.empty());
    TEST_ASSERT(l.functions[0].sites[0].lost && l.functions[0].sites[0].word < 0);
    eco::settleProfileLayout(partial, some, /*namesBlock=*/true);
    TEST_ASSERT(partial.words == 2 * eco::kProfileSiteWords && partial.functions[0].sites[0].lost &&
                !partial.functions[1].sites[0].lost && !partial.functions[0].lost);
    TEST_ASSERT(partial.functions[1].sites[0].word == (int32_t)eco::kProfileSiteWords);
    eco::LoweredUnit u;
    u.profile = l;
    eco::LoweredUnit back;
    TEST_ASSERT(!llvm::errorToBool(eco::jit::decodeUnitFacts(eco::jit::encodeUnitFacts(u), back)));
    TEST_ASSERT(back.profile == l);
}

#endif   // Linux x86-64

}  // namespace

// These cases do not run the program, so a fork of the test process is enough for those that load it.
void registerJitProfileTests(Testing::TestSuite &suite) {
#if defined(__linux__) && defined(__x86_64__)
    suite.add(Testing::TestCase("JitProfile/RefusedRequests", testRefusedRequests));
    suite.add(Testing::TestCase("JitProfile/ObjectNamesItsBlock", testObjectNamesItsBlock));
    suite.add(Testing::TestCase("JitProfile/HashesEqualAcrossTiers", testHashesEqualAcrossTiers));
    suite.add(Testing::TestCase("JitProfile/HashChanges", testHashChanges));
    suite.add(Testing::TestCase("JitProfile/Arena", testArena));
    suite.add(Testing::TestCase("JitProfile/ForeignProfileRefused", testForeignProfileRefused));
    suite.add(Testing::TestCase("JitProfile/NotProfiledWhenOff", testNotProfiledWhenOff));
    suite.add(Testing::TestCase("JitProfile/NoCallNoSafepoint", testNoCallNoSafepoint));
    suite.add(Testing::TestCase("JitProfile/UnprofiledObjectUnchanged", testUnprofiledObjectUnchanged));
    suite.add(Testing::TestCase("JitProfile/SiteArmsRule", testSiteArmsRule));
    suite.add(Testing::TestCase("JitProfile/QuantiseSiteJitter", testQuantiseSiteJitter));
    suite.add(Testing::TestCase("JitProfile/SiteFactsRoundTrip", testSiteFactsRoundTrip));
    suite.add(Testing::TestCase("JitProfile/ArmDeclFromExtraction", testArmDeclFromExtraction));
    suite.add(Testing::TestCase("JitProfile/CacheHitKeepsLayout", testCacheHitKeepsLayout));
    suite.add(Testing::TestCase("JitProfile/AllLostNamesNoBlock", testAllLostNamesNoBlock));
#else
    (void)suite;
#endif
}

// These cases run the program on a thread with a heap (`onHeap`), so each gets a spawned process. Unless a test
// allows more, a process may have only one live heap. In the process of the whole suite an earlier case can have left
// one on the main thread, and a forked child would keep it, so the program's thread could not have its own.
void registerJitProfileRunTests(IsolatedTestRunner::IsolatedTestCaseSuite &suite) {
#if defined(__linux__) && defined(__x86_64__)
    suite.add(Testing::TestCase("JitProfile/SmallSlab", testSmallSlab));
    suite.add(Testing::TestCase("JitProfile/TierJobReadsProfile", testTierJobReadsProfile));
    suite.add(Testing::TestCase("JitProfile/SnapshotAtVerdict", testSnapshotAtVerdict));
    suite.add(Testing::TestCase("JitProfile/HashMismatchNoArms", testHashMismatchNoArms));
    suite.add(Testing::TestCase("JitProfile/SiteFeedbackExact", testSiteFeedbackExact));
    suite.add(Testing::TestCase("JitProfile/GenericCountedSeparately", testGenericCountedSeparately));
    suite.add(Testing::TestCase("JitProfile/ArmsInObservedOrder", testArmsInObservedOrder));
    suite.add(Testing::TestCase("JitProfile/ArmsRunEqual", testArmsRunEqual));
    suite.add(Testing::TestCase("JitProfile/ArmImportCopies", testArmImportCopies));
    suite.add(Testing::TestCase("JitProfile/ArmsAddNoInstruction", testArmsAddNoInstruction));
    suite.add(Testing::TestCase("JitProfile/FeedbackFallback", testFeedbackFallback));
#else
    (void)suite;
#endif
}
