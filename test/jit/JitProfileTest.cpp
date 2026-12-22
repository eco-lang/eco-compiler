// The tier-0 target profile and the guarded arms it feeds, of
// plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md (P2, P4; CGEN_112, CGEN_113):
// JitProfile/*. On by default in eco-run's tiered runs since user ruling U20 (the driver sets the
// form; these cases set `LoadOptions::tierProfile` themselves). The cases cover the profiling form
// of a tier-0 request (refusals, the object, no call and no safepoint), the numbering and hash of
// the generic call sites on the translated IR (equal for both tiers, changed by a changed
// function), the site tables of a run, the arm rule and its canonical text, the arena and its
// sink, the small-slab rule, the refusal of a foreign block, the snapshot at the verdict and the
// tier job's read, the cache, and the arms at tier 1. The branch profile of P3 and its cases
// (spanning tree, flow solve, classes, weights) were removed by U20. Every case that loads a
// program runs in a forked child, since an engine reserves process-wide state.
//
// No case asserts how long anything took.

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

void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

constexpr uint64_t kNever = eco::jit::kTierHotCallsMax;

// Tiering on at -O0 under the counting detector, nothing reaching the threshold, profiling `p`,
// one function per unit, no speculation, the environment's tiering variables cleared.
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

llvm::Expected<eco::jit::LinkedProgram> load(const std::string &text, const LoadOptions &o) {
    return eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(text, "profile"), o);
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

llvm::Expected<eco::LoweredUnit> lowerWith(LazyEngine &e, uint32_t u, UnitProfiling p) {
    auto m = e.buildUnitModule(u);
    if (!m) return m.takeError();
    eco::UnitRequest r = e.request(u);
    r.profiling = p;
    return eco::lowerUnitModule(**m, r);
}

// Arena: the size rule, the sink, blocks in order, and exhaustion.
void testArena() {
    const uint64_t page = 4096;
    TEST_ASSERT(eco::jit::profileArenaBytes(1536ull << 20, page) == eco::jit::kTierProfileArenaBytes);
    TEST_ASSERT(eco::jit::profileArenaBytes(256ull << 20, page) == 16ull << 20);
    TEST_ASSERT(eco::jit::profileArenaBytes(1ull << 20, page) == 0);   // 64 KiB < sink + page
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
    w[1] = 7;   // readable and writable
    TEST_ASSERT(eco::jit::snapshotProfile(a, 3) == (std::vector<uint64_t>{0, 7, 0}));
    TEST_ASSERT(arena->allocate(1024) == 0);   // 2 pages - 515 words: no room for 1024 more
    TEST_ASSERT(arena->allocate(0) == 0);
}

// Runs the tier job for `name` on a thread that is not the mutator (as a tier thread would),
// after main returned: the job reads the block once, so its counts are exact.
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

// The text of function `fn` in a module's text (from its `define` line to its closing brace).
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

// A synchronous in-memory unit cache: every object linked after a miss is kept and found again.
class MapCache final : public eco::jit::UnitObjectCache {
public:
    std::mutex m;
    std::map<std::string, std::pair<std::string, std::string>> entries;   // key -> object, facts
    uint64_t hits = 0, misses = 0;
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

// ---- P4: target feedback and guarded inlining (CGEN_113) ---------------------------------------

// Runs `body` as main on a program thread with a heap (the fixture allocates closures), with
// the program's globals initialised; its result, or 1 when the run failed.
extern "C" __attribute__((weak)) void Eco_Kernel_register_all_gc_roots();
extern "C" __attribute__((weak)) void Eco_Kernel_Order_register_gc_roots();
extern "C" void eco_register_all_effect_managers();
eco::jit::LinkedProgram *gHeapProgram = nullptr;
std::function<int()> gHeapBody;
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


// The P4 fixture (eco dialect, so the closure lowering makes the fast edges and the evaluator
// descriptors). Five targets T0..T4 of two Int parameters, each closed over one Int (k + 1 for
// Tk), and W of 17 parameters closed over 16 (stage arity 17: no saturated entry, so its fast
// edge always falls to the generic sequence). Four one-site functions apply a closure to one Int:
// apply1 always T0's closure; apply2 T1's when i % 4 == 0 (the first call) and T0's otherwise
// (250 : 750); apply5 Tk's for k = i % 5 (200 each: four pairs fill up, T4's go to `other`);
// applyw W's, 100 times. main runs i over 0..999 and j over 0..99. T4's body has 80 volatile loads
// (it is too large for an arm's import copy, kArmImportMaxOps).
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

// The descriptor of target `t` (its typed wrapper's, Int result).
std::string descOf(const char *t) {
    return std::string("__eco_evaldesc___closure_wrapper_typed_") + t + "_ri";
}

// The 11 words of `fn`'s one site after a run, and the names of its four pairs' descriptors.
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

// SiteFeedbackExact: after one run with `targets`, each site's table holds its exact counts:
// one code (apply1: T0 1,000), two (apply2: T1 250 first, then T0 750) and five (apply5: T0..T3
// 200 each in order of appearance, T4's 200 in `other`); `reached` counts every call that passed
// the fast edge's checks; no generic call at these sites.
void testSiteFeedbackExact() {
    if (const char *dir = std::getenv("ECO_TEST_PROFILE_DUMP")) {   // the fixture, for eco-run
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

// GenericCountedSeparately: W's closure passes the fast edge's checks (stage arity 17 is within
// the guard's 20) but its descriptor has no sat[1] (entries stop at 16), so each of its 100 calls
// is `reached` (and in the table) and `generic` too; the other sites have no generic call.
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

// The site lines (`s ...`) of a feedback text.
std::vector<std::string> siteLines(const std::string &text) {
    std::vector<std::string> out;
    std::stringstream ss(text);
    for (std::string line; std::getline(ss, line);)
        if (line.rfind("s ", 0) == 0)
            out.push_back(line);
    return out;
}

// A layout of one function with one site at word 0, and its words: the pairs (desc address,
// count) and `other`.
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

// SiteArmsRule (Design 5, 5a for sites): one share edge (above 5 % of the table, `other`
// included), at most two arms, a target above half the table first and the rest by name; a
// descriptor the table does not name (a kernel's) is no arm but counts in the total; fewer than
// the minimum samples, no arms; minimum 0, every named target with a count.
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
    TEST_ASSERT(text(siteSnapshot({{0x1000, 400}, {0x2000, 400}, {0x3000, 200}}, 0)) == V{"s 0 dA dB"});   // by name, two
    TEST_ASSERT(text(siteSnapshot({{0x1000, 960}, {0x2000, 40}}, 0)) == V{"s 0 dB"});   // 4 % is no arm
    TEST_ASSERT(text(siteSnapshot({{0x1000, 50}, {0x9000, 950}}, 0)).empty());   // 5 % exactly: no arm; unnamed
    TEST_ASSERT(text(siteSnapshot({{0x1000, 30}, {0x2000, 20}}, 0)).empty());   // below the minimum
    TEST_ASSERT(text(siteSnapshot({{0x1000, 30}, {0x2000, 1}}, 0), 0) == V{"s 0 dB dA"});
    TEST_ASSERT(text(siteSnapshot({{0x1000, 3}, {0x2000, 3}}, 0), 0) == V{"s 0 dA dB"});
    TEST_ASSERT(text(siteSnapshot({{0x1000, 100}}, 900)) == V{"s 0 dB"});   // `other` in the total
    // Without names (no descriptor table yet), no arms.
    TEST_ASSERT(eco::jit::quantiseProfile(l, siteSnapshot({{0x1000, 900}}, 0), 64, nullptr, nullptr) == nullptr);
    // The layout's lost site gives nothing.
    ProfileLayout lost = l;
    lost.functions[0].sites[0].lost = true;
    TEST_ASSERT(eco::jit::quantiseProfile(lost, siteSnapshot({{0x1000, 900}}, 0), 64, nullptr, &names) == nullptr);
}

// SiteFactsRoundTrip: the facts section keeps a layout's sites (word, lost), also of a second
// function; a site whose words overlap another's is refused.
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

// QuantiseSiteJitter (P3.5's QuantiseJitter, for sites): two snapshots of one site at different
// counts and shares give one text and digest: three targets below half swapping which is ahead
// (40/35/25 against 33/42/25; two arms by name either way), the dominant one's share moving
// (70 % against 92 %, a third target at 1 % against 3 % below the edge), and a snapshot whose
// `reached` word lags its table (not atomic across words). A swap across the 50 % edge does change
// the order (one edge per decision).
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
    lag[0] = 990;   // reached written before the last counts
    auto e = fb(lag);
    TEST_ASSERT(e && e->text == c->text);
}

// Runs main once with `form`, then the tier job of each of `fns` on another thread and publishes
// it (as the tier threads would), then main again: tier-1 code with the feedback's arms runs.
int tierSites(LazyEngine &e, eco::jit::LinkedProgram &p, std::initializer_list<const char *> fns) {
    e.markMainStarted();
    CHILD_CHECK(p.entry() == siteResult());
    for (const char *fn : fns)
        CHILD_CHECK(tierJob(e, fn) == 0);
    for (const char *fn : fns) {
        CHILD_CHECK(e.publishHotUnit(unitOf(e, fn)));   // its slots now hold the tier-1 bodies
    }
    CHILD_CHECK(p.entry() == siteResult());
    return 0;
}

// ArmsInObservedOrder: the tier jobs' feedback names each site's arms by the rule: apply1 T0;
// apply2 T0 (75 %, above half) before T1; apply5 the first two by name of T0..T3 (none above
// half; T4 only in `other`); applyw W (it has a descriptor, though no sat[1]: the lowering drops
// that arm). The tier-1 lowerings emit and inline arms (summary).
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
            CHILD_CHECK(ps.armsEmitted == 5);   // W's arm has no entry
            CHILD_CHECK(ps.armsInlined >= 1);
            return 0;
        }) == 0);
        p->finishForExit();
        return 0;
    });
}

// MissTakesFastEdge and ArmFromAnotherUnit: with the arms published, main's output is unchanged:
// T2..T4's closures at apply5 match no arm and take the fast edge, W's the generic sequence; the
// arms' entries are other units' functions (one function per unit), imported and inlined. Also
// under ECO_SAT_ARMS=0 (no arm emitted) the output is the same. (pick5 stays at tier 0: its
// tier-1 object has a switch table in .data.rel.ro, which CGEN_107 refuses; known, not P4's.)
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

// ArmImportCopies: apply2's tier-1 unit module with its resolved feedback holds both arms'
// saturated entries as `available_externally` copies and their descriptors as declarations;
// the lowering emits both arms, inlines them, and no import copy reaches RS4GC (it would fail);
// its object no longer calls the entries.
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
            // Unresolved feedback (the key's form) gives no arm: the entries are not known.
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

// ArmDeclFromExtraction: an arm symbol too large to copy (T4, above kArmImportMaxOps) and a
// descriptor come into the tier-1 unit module as extraction's declarations (hidden program
// symbols, no body, no initializer), and the split's fact check passes; a small function (T0)
// comes as an import copy.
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

// ArmsAddNoInstruction (SiteDigestsUnchanged's premise for arms, Design 12): the census of
// apply2's tier-1 module with its resolved feedback has the same instructions as without it;
// only the call-site attribute `eco-sat-arms` differs.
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

// ---- the profile's infrastructure (P2), on the site fixture ------------------------------------

// The function index of `name`.
uint32_t fnOf(const LazyEngine &e, const std::string &name) { return e.plan().index.byName.lookup(name); }

// Links `name`'s unit without running anything (the resolver lowers and publishes it, as a first
// call would), so its tier-0 object's block and layout exist. No heap is needed.
int linkUnit(LazyEngine &e, const char *name) {
    CHILD_CHECK(e.resolve(fnOf(e, name)) != nullptr);
    return 0;
}

// The units of the site fixture with a generic call site (one each).
constexpr const char *kSiteUnits[] = {"apply1", "apply2", "apply5", "applyw"};

// RefusedRequests: no profiling form at tier 1 or for the data unit, no feedback at tier 0; a
// unit with a site gets its layout, one without none.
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

// ObjectNamesItsBlock: a profiled object leaves exactly one more symbol undefined than the
// unprofiled one, its unit's block; its GC report and bodies are the same (no call, no
// safepoint: CGEN_108's argument); a unit without a generic call site gets no layout and names
// no block.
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

// NoCallNoSafepoint: a profiled tier-0 object of each unit with a site has the unprofiled one's
// stack-map section size (the probes add no safepoint) and only its block as a new undefined
// symbol (they call nothing).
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

// HashesEqualAcrossTiers: for every unit of the fixture, the numbering of the unit module
// extracted with the base facts and of the tier-1 unit module (the tier level's facts over the
// same frozen module) is the same: hashes, sites, words.
void testHashesEqualAcrossTiers() {
    inChild([] {
        LoadOptions o = profileOptions(UnitProfiling::Targets);
        unsetenv("ECO_JIT_UNIT_MAX_OPS");   // the default unit size: units of several members too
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

// HashChanges: in a variant of apply1 that scales the call's result, a changed constant keeps the
// hash; a changed opcode changes it.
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

// SmallSlab: in a 1 MiB slab the arena does not fit; profiling is off for the run, the run is not.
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

// ForeignProfileRefused: a tier-0 object that names another unit's block, or a block when its unit
// does not profile, or whose facts say words without naming its block, fails its link with no
// trace; the units then link and profile as usual.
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

// TierJobReadsProfile: after a run, a unit's tier job reads its block once and keeps the
// feedback of its table (apply2: T0 at 75 % first, then T1); the unit log names the form, has the
// arena row, one profile.csv row per unit whose tier-0 object linked with a layout (apply2 read
// `tier` with its arms, the others at `exit`), and feedback.txt.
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

// NotProfiledWhenOff: with the form None (the default of every LoadOptions) no unit profiles, no
// arena exists and no block is defined; at a base level above 0 the form changes nothing (Design 2).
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

// SnapshotAtVerdict (P3.5, Design 5a (e), kept for the sites by U20): a profiled unit's block is
// read in the monitor poll that finds it hot, not by its tier job: with every tier job held until
// the exit, apply2's feedback exists while its job has not run, read for tier-up, with its arms.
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

// UnprofiledObjectUnchanged: what profiling does not concern is byte-identical. A unit without a
// generic call site lowers to the same object with and without the form; a tier-1 lowering
// without feedback, or with a feedback for no member it has, is the same object; and with
// profiling off the request is the one an unprofiled engine makes.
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

// HashMismatchNoArms: a resolved feedback whose hash is not the tier-1 function's gives no arm:
// the lowering counts a mismatch and its object is the plain one's byte for byte; the right hash
// matches and sets the arms.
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

// CacheHitKeepsLayout: a profiled tier-0 object taken from the cache brings its layout in its
// facts, so its unit gets its block and the layout a fresh lowering gives.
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

// FeedbackFallback (U21, JITC_001's lookup fallback): a tier-1 object stays keyed by the feedback
// that built it, and a later run whose feedback differs finds it through the program manifest,
// which recorded the feedback of the request it keyed. Run 1 (the default minimum) tiers apply2
// with arms T0 T1 and stores it. Run 2's feedback has no arms (a minimum no site reaches): its own
// lookup misses, the fallback with run 1's feedback hits, and the published object (with run 1's
// arms) gives the right result. Run 3, the fallback off: a miss, lowered afresh, and the manifest
// now records run 3's request (no feedback). Run 4 has arms again: the fallback finds run 3's
// object with no feedback. A fallback hit records nothing in the manifest.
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
        CHILD_CHECK(r2.ps.armsEmitted == 0);   // nothing lowered at tier 1: the object came from run 1
        CHILD_CHECK(runOnce(never, false, r3) == 0);
        CHILD_CHECK(!r3.withFeedback && r3.ps.fallbackLookups == 0 && r3.ps.fallbackHits == 0);
        CHILD_CHECK(runOnce(-1, true, r4) == 0);
        CHILD_CHECK(r4.withFeedback && r4.ps.tierHits == 0 && r4.ps.fallbackHits == 1);
        return 0;
    });
}

// AllLostNamesNoBlock (found by the P3 self-compile with branches, kept for sites): the layout a
// lowering reports follows the object. With every site lost the object names no block, so the
// layout has no words, every function and site lost; with some sites placed it keeps its words
// and marks the lost sites only.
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
    // All lost: the object names no block.
    eco::settleProfileLayout(l, all, /*namesBlock=*/false);
    TEST_ASSERT(l.words == 0 && l.functions.size() == 1 && l.functions[0].lost && !l.empty());
    TEST_ASSERT(l.functions[0].sites[0].lost && l.functions[0].sites[0].word < 0);
    // Some placed: the block is named, the words stay, only the lost site is marked.
    eco::settleProfileLayout(partial, some, /*namesBlock=*/true);
    TEST_ASSERT(partial.words == 2 * eco::kProfileSiteWords && partial.functions[0].sites[0].lost &&
                !partial.functions[1].sites[0].lost && !partial.functions[0].lost);
    TEST_ASSERT(partial.functions[1].sites[0].word == (int32_t)eco::kProfileSiteWords);
    // The facts round trip of the cleared layout (a cache hit of such an object).
    eco::LoweredUnit u;
    u.profile = l;
    eco::LoweredUnit back;
    TEST_ASSERT(!llvm::errorToBool(eco::jit::decodeUnitFacts(eco::jit::encodeUnitFacts(u), back)));
    TEST_ASSERT(back.profile == l);
}

#endif   // Linux x86-64

}  // namespace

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

// The cases that run a program on a heap (onHeap: a new mutator thread). Each runs in a spawned
// process of its own: in the whole suite an earlier case leaves the test binary's main thread
// with a live heap, which a forked child inherits, and the program's thread would then be a
// second mutator (HEAP_007).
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
