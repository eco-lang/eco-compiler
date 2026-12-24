// Tests of how the lazy JIT uses its object cache for tier-1 code. A mistake here can go unnoticed, because the program
// still gives the right result: an object is lowered again in every run, or a bad entry is kept and tried each time.
//
// The JIT compiles a program in units. A unit of functions is normally lowered at tier 0 for its first call. If it
// proves hot, a tier job normally provides a tier-1 object for it, made with more optimisation. With a cache, a tier
// job first looks for a stored tier-1 object, whose entry has the kind `HotUnit`. A hit that passes the engine's checks
// takes the place of a newly lowered object, and an object that had to be lowered is stored once its unit is published.
// `EcoUnitCache.h` describes the cache's interface, and `EcoTiering.h` tiering.
//
// Nearly every case runs one program, `many_units_2000.mlir`, in a forked child, once or several times. The cache is
// `RecordingCache`, which is in memory and records the keys, lookups, links and failures that the engine asks for or
// reports. Tiering is forced: a unit that may tier counts as hot once it is published and main has started, and the
// exit waits up to 120 s for the tier jobs. So which units tier depends neither on a detector nor on how fast the
// machine is. Main calls 50 functions, each in a unit of its own, which is where the bound of 50 in many of the checks
// comes from.
//
// What the cases establish:
//
// - `coldStoresAfterPublish`: with an empty cache, there is one stored tier-1 object for each unit published at tier 1.
//   Compile thread 0 stores it, after main has started. For the units that a tiered and an untiered run both request,
//   the tier-0 modules are the same, and so are the request lines except for the one that asks for counting.
// - `storeFollowsPublication`: the cache hears of each tier-1 object after a tier-1 publication hook has run.
// - `abandonedNotStored`: when the code slab is too small for any tier-1 link, no tier-1 object is stored, and no
//   tier-1 entry is reported as bad.
// - `warmHits`: a second run takes its tier-1 objects from the cache, also with another counting detector.
// - `lookupsOnlyAfterHot`: with one unit selected for tiering, a tier-1 key is computed for that unit alone.
// - `manifestHotAfterMain`: with a program cache, a second run computes no key of a code unit and still hits.
// - `hitsWhileModuleHeld`: tier-1 hits are published although the program's module has not been loaded.
// - `preLinkPrefixRefusesTier0`, `hitRunsHotObjectRefusal`: a tier-0 entry, an object that defines data and one with an
//   initialiser are refused as tier-1 objects. The entry is reported as bad, and the unit is lowered and stored.
// - `linkFailureDeletesAndAbandons`: an entry that needs an unknown symbol is reported as bad, and its unit stays at
//   tier 0.
// - `hitDiagnosticsSilent`: warnings stored with a tier-1 object are not printed.
// - `noStatsRows`: three rows of the lowering statistics count the tier-0 use of the cache only.
// - `tierZeroAbiUnstableNotStored`: a tier-0 object that changed a function's ABI is not stored, and its unit does not
//   tier.
// - `FeedbackKeysApart`: the feedback of a tier-1 request is part of its key lines. It runs no program and does not
//   fork.
//
// Among what is not tested: the cache on disk (see `EcoRunCacheTest.cpp` and `test/eco-run/run_cache_test.py`), loop
// entries, whether a slot already leads to the tier-1 code when its object is stored, and a tier-1 link that fails
// after it has begun.
//
// There are no cases on Windows, and `test/main.cpp` leaves this suite out on macOS. `FeedbackKeysApart` exists only on
// Linux x86-64. The others need tiering, which works only there. Elsewhere, if they are run, they fail; they are not
// skipped.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "JitTestSupport.hpp"
#include "JitMemoryProgramCache.hpp"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/codegen/LoweringStats.h"
#include "../../runtime/src/jit/EcoJIT.h"
#include "../../runtime/src/jit/EcoLazyEngine.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/jit/EcoProgramModuleLoad.h"
#include "../../runtime/src/jit/EcoTiering.h"
#include "../../runtime/src/jit/EcoUnitCache.h"
#include "../../runtime/src/jit/EcoUnitDigest.h"
#include "../../runtime/src/jit/EcoUnitScheduler.h"
#include "../../runtime/src/jit/EcoUnitProfile.h"
#include "../../runtime/src/jit/EcoUnitLoweringKey.h"
#include "../../runtime/src/jit/EcoProgramCache.h"
#include "llvm/Support/BLAKE3.h"

#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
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

/// Makes the enclosing function return 1 if `cond` is false, after printing the condition and its line on stderr. It is
/// a macro so that it can return from the scenario of a forked child, whose result is the child's exit status.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if !defined(_WIN32)   // nearly every case forks a child

using namespace std::chrono_literals;
using eco::jit::CachedKind;
using eco::jit::CachedUnit;
using eco::jit::LazyEngine;
using eco::jit::LazyTotals;
using eco::jit::LoadOptions;
using eco::jit::LowerReason;
using eco::jit::TierPolicy;
using eco::jit::TierSeam;
using eco::jit::TierState;
using eco::jit::UnitCacheKey;

/// What main of the program that `manyUnits` returns gives back.
constexpr int64_t kManyUnitsResult = 1667225;

/// Returns the text of `many_units_2000.mlir`, or an empty text if it cannot be read. The reference is valid for the
/// whole run.
///
/// The program has 2,000 functions f0, f1, ... that call no other function. Main reaches them through a table and calls
/// 50 of them: f0, f40, f80 and so on.
const std::string &manyUnits() {
    static const std::string text = [] {
        std::ifstream in(std::string(REPO_ROOT) + "/test/jit/many_units_2000.mlir");
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }();
    return text;
}

/// Returns `d` as lowercase hexadecimal digits.
std::string hex(const eco::jit::Digest &d) {
    std::string out;
    char b[3];
    for (uint8_t v : d) {
        std::snprintf(b, sizeof b, "%02x", v);
        out += b;
    }
    return out;
}

/// A unit cache in memory that records the engine's calls of `key`, `lookup`, `linked` and `loadFailed`.
///
/// An object given to `linked` is stored by the time the call returns, and entries stay until `loadFailed` removes
/// them, so several runs can share one. The engine calls it from several threads. The mutex `m` guards the maps and
/// `events`, and a test reads them without it only when no program is running.
struct RecordingCache : eco::jit::UnitObjectCache {
    /// What an event records. The first five come from the engine's calls. `Hit` follows the `Lookup` of a lookup that
    /// returned an entry, which the engine may still refuse. `Published` is added by a test's publication hook.
    enum Op { Key, Lookup, Hit, Linked, Failed, Published };
    /// One recorded call. `add` fills in `thread` and `afterMain`.
    struct Event {
        Op op;
        CachedKind kind = CachedKind::CodeUnit;
        std::string head;
        LowerReason why = LowerReason::Start;
        int thread = -1;         ///< The caller's compile thread number, or -1 on any other thread.
        bool afterMain = false;  ///< `mainStarted` when the event was added.
        bool store = false;      ///< For `Linked`: whether an object to store came with the call.
        std::string detail;      ///< For `Failed` the reason, and for `Key` the request lines.
        uint32_t unit = 0;       ///< For `Published`: the unit's number.
    };
    /// The bytes of a stored object, and its facts.
    struct Entry {
        std::string object, facts;
    };
    /// The kind of an object, and its head: the name of its unit's first function, or for the data unit the object's
    /// name.
    using Id = std::pair<CachedKind, std::string>;

    std::mutex m;
    std::map<std::string, Entry> entries;   ///< By the digest of the key, in hexadecimal.
    std::map<Id, std::string> keyOf;        ///< The digest of the last key computed, in hexadecimal.
    std::map<Id, std::string> contentOf;    ///< The content digest that key was computed from.
    std::map<Id, std::string> linesOf;      ///< The request lines that key was computed from.
    std::vector<Event> events;
    /// Whether main has started. The test sets it, just before it tells the engine.
    std::atomic<bool> mainStarted{false};
    /// If set, called in each lookup, on the caller's thread and without `m`, with the key and the result, which it may
    /// change. Set it only when no program is running.
    std::function<void(const UnitCacheKey &, std::optional<CachedUnit> &)> onLookup;

    /// Appends `e` to `events`, with the calling thread and the state of main filled in.
    void add(Event e) {
        e.thread = eco::jit::UnitScheduler::currentThreadNumber();
        e.afterMain = mainStarted.load();
        std::lock_guard<std::mutex> lock(m);
        events.push_back(std::move(e));
    }
    /// Returns a copy of the entry under the last key computed for `kind` and `head`, or nothing if there is none.
    std::optional<Entry> entry(CachedKind kind, const std::string &head) {
        std::lock_guard<std::mutex> lock(m);
        auto k = keyOf.find({kind, head});
        if (k == keyOf.end())
            return std::nullopt;
        auto it = entries.find(k->second);
        if (it == entries.end())
            return std::nullopt;
        return it->second;
    }
    /// Returns copies of the events of `op` and `kind`, in order.
    std::vector<Event> of(Op op, CachedKind kind) {
        std::lock_guard<std::mutex> lock(m);
        std::vector<Event> out;
        for (const Event &e : events)
            if (e.op == op && e.kind == kind)
                out.push_back(e);
        return out;
    }
    /// Forgets the events. The entries and the keys stay.
    void forget() {
        std::lock_guard<std::mutex> lock(m);
        events.clear();
    }

    /// The digest is `content` with a hash of `kind`, `head` and `requestLines` mixed into its first 8 bytes.
    UnitCacheKey key(CachedKind kind, llvm::StringRef head, LowerReason why,
                     const eco::jit::Digest &content, llvm::StringRef requestLines) override {
        UnitCacheKey k;
        k.digest = content;
        uint64_t h = 1469598103934665603ull ^ static_cast<uint64_t>(kind);
        for (llvm::StringRef s : {head, requestLines})
            for (char c : s)
                h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
        for (int i = 0; i < 8; ++i)
            k.digest[i] ^= static_cast<uint8_t>(h >> (8 * i));
        k.kind = kind;
        k.head = head.str();
        k.why = why;
        {
            std::lock_guard<std::mutex> lock(m);
            keyOf[{kind, k.head}] = hex(k.digest);
            contentOf[{kind, k.head}] = hex(content);
            linesOf[{kind, k.head}] = requestLines.str();
        }
        add({Key, kind, k.head, why, -1, false, false, requestLines.str()});
        return k;
    }
    std::optional<CachedUnit> lookup(const UnitCacheKey &k) override {
        std::optional<CachedUnit> out;
        {
            std::lock_guard<std::mutex> lock(m);
            auto it = entries.find(hex(k.digest));
            if (it != entries.end()) {
                CachedUnit u;
                u.object = llvm::MemoryBuffer::getMemBufferCopy(it->second.object, k.objectName);
                u.facts = it->second.facts;
                out = std::move(u);
            }
        }
        if (onLookup)
            onLookup(k, out);
        add({Lookup, k.kind, k.head, k.why});
        if (out)
            add({Hit, k.kind, k.head, k.why});
        return out;
    }
    void linked(const UnitCacheKey &k, LowerReason linkedBy, std::optional<CachedUnit> toStore) override {
        if (toStore) {
            std::lock_guard<std::mutex> lock(m);
            entries[hex(k.digest)] = {toStore->object->getBuffer().str(), toStore->facts};
        }
        add({Linked, k.kind, k.head, linkedBy, -1, false, toStore.has_value()});
    }
    void loadFailed(const UnitCacheKey &k, llvm::StringRef reason) override {
        {
            std::lock_guard<std::mutex> lock(m);
            entries.erase(hex(k.digest));
        }
        add({Failed, k.kind, k.head, k.why, -1, false, false, reason.str()});
    }
    std::vector<std::string> lastRunHeads(CachedKind) override { return {}; }
};

/// Returns options for a run at base level 0 without speculation, which uses `cache`. The cache is not owned and must
/// outlive the run.
///
/// With `tier`, tiering is on and forced, and the exit waits up to 120 s for the tier jobs. Without it, tiering is off.
/// The function also changes the environment of the process: each function gets a unit of its own, and the variables
/// that set the tier policy and the hot threshold or turn on the call census and the unit log are removed.
LoadOptions options(RecordingCache *cache, bool tier = true) {
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    unsetenv("ECO_RUN_TIER");
    unsetenv("ECO_RUN_TIER_HOT_MS");
    unsetenv("ECO_CALL_CENSUS");
    unsetenv("ECO_RUN_UNIT_LOG");
    LoadOptions o;
    o.optLevel = 0;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.fatalPrefix = "JitTierCache: ";
    o.unitCache = cache;
    if (tier) {
        o.tier = TierPolicy::On;
        o.tierHotNs = 0;
        o.tierDrainLimit = 120s;
    } else {
        o.tier = TierPolicy::Off;
    }
    return o;
}

/// What one run of the program left.
struct Ran {
    LazyTotals totals;
    std::map<std::string, TierState> state;   ///< By head, for the heads that were asked for.
};

/// Loads the program under `o`, runs its main, ends the run as at an exit, tier jobs included, and runs main again.
///
/// Returns false, with a line on stderr, if the load fails, if tiering is not on or off as `o` asks, or if main returns
/// the wrong result either time. `out` is then left alone. Otherwise `out` gets the run's totals and the tier state of
/// the unit of each function in `heads`. Those must be functions of the program, which is not checked.
///
/// `cache->mainStarted` is false during the load and true from just before main. `cache` may be null.
bool run(const LoadOptions &o, RecordingCache *cache, Ran &out,
         const std::vector<std::string> &heads = {}) {
    if (cache)
        cache->mainStarted = false;
    auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(manyUnits(), "tier-cache"), o);
    if (!p) {
        std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
        return false;
    }
    if ((o.tier == TierPolicy::On) != (p->tier == TierPolicy::On)) {
        std::fprintf(stderr, "tiering resolved to %s\n", eco::jit::tierOffName(p->tierOff));
        return false;
    }
    if (cache)
        cache->mainStarted = true;
    p->engine->markMainStarted();
    if (p->entry() != kManyUnitsResult) {
        std::fprintf(stderr, "wrong result\n");
        return false;
    }
    if (p->programStore) {   // The tier jobs first, so that the stored manifest lists their objects.
        p->engine->finishForExit();
        p->programStore->settle();
    }
    p->finishForExit();
    if (p->entry() != kManyUnitsResult) {   // Now through the slots as the tier jobs left them.
        std::fprintf(stderr, "wrong result after the exit\n");
        return false;
    }
    out.totals = p->lazyTotals();
    const LazyEngine &e = *p->engine;
    for (const std::string &h : heads)
        out.state[h] = e.tierState(e.plan().index.functions[e.plan().index.byName.lookup(h)].unit);
    return true;
}

/// Runs `scenario` in a forked child, and fails the test with the child's stderr unless the child exits with status 0.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

/// Returns whether `part` occurs in `s`.
bool contains(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

/// Returns the request lines `lines` without the one that asks tier-0 code to count.
std::string withoutCounting(const std::string &lines) {
    std::string out;
    std::stringstream ss(lines);
    for (std::string line; std::getline(ss, line);)
        if (line.rfind("counting=", 0) != 0)
            out += line + "\n";
    return out;
}

/// Checks what a tiered run with an empty cache stores, and that tiering changes tier-0 requests only in their
/// counting.
///
/// As many tier-1 objects are linked as units are published at tier 1, and as many units reach the tier-1 publication
/// hook. Each object is stored by compile thread 0 after main has started, for the reason `TierUp`, and its facts name
/// only bodies that begin with `__eco_hot.`. Each tier-1 key is computed after main has started. None of this checks
/// that an object is stored after its unit was published, which `testStoreFollowsPublication` is for.
///
/// An untiered run then computes no tier-1 key. For each code unit that both runs request, the digest of the module is
/// the same, and the request lines differ at most in the counting line. The untiered run has no such line, and the
/// tiered run asks at least 50 units to count entries and loops.
void testColdStoresAfterPublish() {
    inChild([] {
        static RecordingCache cache, plain;
        LoadOptions o = options(&cache);
        static std::mutex pm;
        static std::set<uint32_t> published;
        o.publishHooks.push_back([](uint32_t unit, int tier, uint64_t, uint64_t) {
            if (tier == 1) {
                std::lock_guard<std::mutex> lock(pm);
                published.insert(unit);
            }
        });
        Ran r;
        CHILD_CHECK(run(o, &cache, r));
        const auto hotLinked = cache.of(RecordingCache::Linked, CachedKind::HotUnit);
        CHILD_CHECK(r.totals.tierPublished >= 50 && r.totals.tierAbandoned == 0);
        CHILD_CHECK(hotLinked.size() == r.totals.tierPublished);
        CHILD_CHECK(published.size() == r.totals.tierPublished);
        for (const auto &e : hotLinked) {
            CHILD_CHECK(e.why == LowerReason::TierUp && e.thread == 0 && e.store && e.afterMain);
            auto stored = cache.entry(CachedKind::HotUnit, e.head);
            CHILD_CHECK(stored.has_value());
            eco::LoweredUnit facts;
            CHILD_CHECK(!llvm::errorToBool(eco::jit::decodeUnitFacts(stored->facts, facts)));
            CHILD_CHECK(!facts.bodies.empty());
            for (const std::string &b : facts.bodies)
                CHILD_CHECK(b.rfind("__eco_hot.", 0) == 0);
        }
        for (const auto &e : cache.of(RecordingCache::Key, CachedKind::HotUnit))
            CHILD_CHECK(e.afterMain && e.why == LowerReason::TierUp);
        CHILD_CHECK(cache.of(RecordingCache::Failed, CachedKind::HotUnit).empty());
        Ran off;
        CHILD_CHECK(run(options(&plain, /*tier=*/false), &plain, off));
        CHILD_CHECK(plain.of(RecordingCache::Key, CachedKind::HotUnit).empty());
        size_t compared = 0, counted = 0;
        for (const auto &[id, lines] : plain.linesOf) {
            if (id.first != CachedKind::CodeUnit)
                continue;
            auto it = cache.linesOf.find(id);
            if (it == cache.linesOf.end())
                continue;
            CHILD_CHECK(cache.contentOf[id] == plain.contentOf[id]);
            CHILD_CHECK(withoutCounting(it->second) == lines);
            CHILD_CHECK(!contains(lines, "counting="));
            counted += contains(it->second, "counting=entries+loops") ? 1 : 0;
            ++compared;
        }
        CHILD_CHECK(compared >= 50 && counted >= 50);
        return 0;
    });
}

/// Checks that the cache hears of a tier-1 object only after a tier-1 publication hook has run.
///
/// Among the hook's events and those of tier-1 `linked` calls, the two alternate, beginning with the hook, and there
/// are as many pairs as published units. The hooks run on compile thread 0. The case does not check that both events of
/// a pair are of the same unit. The hook runs before the unit's slots change, so the case does not show that they had
/// changed when the object was stored.
void testStoreFollowsPublication() {
    inChild([] {
        static RecordingCache cache;
        LoadOptions o = options(&cache);
        o.publishHooks.push_back([](uint32_t unit, int tier, uint64_t, uint64_t) {
            if (tier == 1) {
                RecordingCache::Event e{RecordingCache::Published, CachedKind::HotUnit};
                e.unit = unit;
                cache.add(std::move(e));
            }
        });
        Ran r;
        CHILD_CHECK(run(o, &cache, r));
        // Events of other kinds may lie between the two of a pair.
        size_t pairs = 0;
        bool lastWasPublished = false;
        std::lock_guard<std::mutex> lock(cache.m);
        for (const auto &e : cache.events) {
            if (e.op == RecordingCache::Published) {
                CHILD_CHECK(!lastWasPublished && e.thread == 0);
                lastWasPublished = true;
            } else if (e.op == RecordingCache::Linked && e.kind == CachedKind::HotUnit) {
                CHILD_CHECK(lastWasPublished);
                lastWasPublished = false;
                ++pairs;
            }
        }
        CHILD_CHECK(!lastWasPublished && pairs == r.totals.tierPublished && pairs >= 50);
        return 0;
    });
}

/// Checks what happens to the cache when the code slab is too small for any tier-1 link to leave `kTierSlabReserve`
/// free.
///
/// With an empty cache, every unit chosen for tier 1 is abandoned, and the cache hears of no tier-1 object, linked or
/// bad. After a run with a slab of the normal size has filled the cache, a run with the small slab hits, abandons every
/// unit again, and reports none of the tier-1 entries as bad.
void testAbandonedNotStored() {
    inChild([] {
        static RecordingCache cache;
        LoadOptions small = options(&cache);
        small.engine.codeSlabBytes = eco::jit::kTierSlabReserve / 2;   // The reserve can never be free.
        Ran r;
        CHILD_CHECK(run(small, &cache, r));
        CHILD_CHECK(r.totals.tierQueued >= 50 && r.totals.tierPublished == 0);
        CHILD_CHECK(r.totals.tierAbandoned == r.totals.tierQueued);
        CHILD_CHECK(cache.of(RecordingCache::Linked, CachedKind::HotUnit).empty());
        CHILD_CHECK(cache.of(RecordingCache::Failed, CachedKind::HotUnit).empty());
        CHILD_CHECK(!cache.of(RecordingCache::Lookup, CachedKind::HotUnit).empty());
        Ran warm;
        CHILD_CHECK(run(options(&cache), &cache, warm));
        CHILD_CHECK(warm.totals.tierPublished >= 50);
        cache.forget();
        Ran again;
        CHILD_CHECK(run(small, &cache, again));
        CHILD_CHECK(again.totals.tierPublished == 0 && again.totals.tierAbandoned == again.totals.tierQueued);
        CHILD_CHECK(cache.of(RecordingCache::Hit, CachedKind::HotUnit).size() >= 50);
        CHILD_CHECK(cache.of(RecordingCache::Failed, CachedKind::HotUnit).empty());
        CHILD_CHECK(cache.of(RecordingCache::Linked, CachedKind::HotUnit).empty());
        return 0;
    });
}

/// Checks that a second run on the same cache publishes as many units at tier 1 as the first, and that every tier-1
/// lookup hits, with no tier-1 object stored and no tier-1 entry reported as bad.
///
/// This is done with the default detector and with one that counts entries only. The tier-0 code of the second counts
/// differently and so has keys of its own, with fewer than 50 hits, but tier-1 requests do not depend on the counting.
void testWarmHits() {
    inChild([] {
        static RecordingCache cache;
        Ran cold;
        CHILD_CHECK(run(options(&cache), &cache, cold));
        const size_t stored = cache.of(RecordingCache::Linked, CachedKind::HotUnit).size();
        CHILD_CHECK(stored == cold.totals.tierPublished && stored >= 50);
        for (eco::jit::TierDetect detect : {eco::jit::kDefaultTierDetect, eco::jit::TierDetect::Count}) {
            cache.forget();
            LoadOptions o = options(&cache);
            o.tierDetect = detect;
            Ran warm;
            CHILD_CHECK(run(o, &cache, warm));
            CHILD_CHECK(warm.totals.tierPublished == cold.totals.tierPublished);
            CHILD_CHECK(warm.totals.tierAbandoned == 0);
            const auto lookups = cache.of(RecordingCache::Lookup, CachedKind::HotUnit);
            const auto hits = cache.of(RecordingCache::Hit, CachedKind::HotUnit);
            CHILD_CHECK(lookups.size() == hits.size() && hits.size() == warm.totals.tierPublished);
            for (const auto &e : cache.of(RecordingCache::Linked, CachedKind::HotUnit))
                CHILD_CHECK(!e.store && e.why == LowerReason::TierUp);
            CHILD_CHECK(cache.of(RecordingCache::Failed, CachedKind::HotUnit).empty());
            const size_t codeHits = cache.of(RecordingCache::Hit, CachedKind::CodeUnit).size();
            if (detect == eco::jit::kDefaultTierDetect)
                CHILD_CHECK(codeHits >= 50);
            else
                CHILD_CHECK(codeHits < 50);
        }
        return 0;
    });
}

/// Checks that a second run finds objects of code units through the manifest, the program cache's list of object keys.
///
/// The second run computes no key of a code unit at either tier, which would take the unit's module. It publishes as
/// many units at tier 1 as the first, and every tier-1 lookup hits, on a compile thread and after main has started. No
/// tier-1 object is stored again, and at least 50 tier-0 lookups hit.
void testManifestHotAfterMain() {
    inChild([] {
        static RecordingCache cache;
        static MemoryProgramCache prog;
        eco::jit::ProgramKey key;
        key.digest[0] = 1;
        LoadOptions o = options(&cache);
        o.programCache = &prog;
        o.programKey = key;
        Ran cold;
        CHILD_CHECK(run(o, &cache, cold));
        CHILD_CHECK(cold.totals.tierPublished >= 50);
        CHILD_CHECK(prog.items.count(eco::jit::ProgramItem::Manifest) == 1);
        cache.forget();
        Ran warm;
        CHILD_CHECK(run(o, &cache, warm));
        CHILD_CHECK(warm.totals.tierPublished == cold.totals.tierPublished);
        CHILD_CHECK(cache.of(RecordingCache::Key, CachedKind::HotUnit).empty());
        CHILD_CHECK(cache.of(RecordingCache::Key, CachedKind::CodeUnit).empty());
        const auto lookups = cache.of(RecordingCache::Lookup, CachedKind::HotUnit);
        const auto hits = cache.of(RecordingCache::Hit, CachedKind::HotUnit);
        CHILD_CHECK(hits.size() == lookups.size() && hits.size() == warm.totals.tierPublished);
        for (const auto &e : lookups)
            CHILD_CHECK(e.afterMain && e.why == LowerReason::TierUp && e.thread >= 0);
        for (const auto &e : cache.of(RecordingCache::Linked, CachedKind::HotUnit))
            CHILD_CHECK(!e.store && e.why == LowerReason::TierUp);
        CHILD_CHECK(cache.of(RecordingCache::Hit, CachedKind::CodeUnit).size() >= 50);
        return 0;
    });
}

/// Checks that tier-1 hits are published although the program's module is not there.
///
/// With a filled program cache, the module is loaded in the background. Here that load is held until the exit, so it
/// never runs. The case waits up to about 20 s for as many tier-1 publications as in the first run, before it ends the
/// run. They must all come from the cache without a tier-1 key being computed. The case would fail if building the
/// facts for tier-1 lowering waited for the module and kept the tier jobs from running.
void testHitsWhileModuleHeld() {
    inChild([] {
        static RecordingCache cache;
        static MemoryProgramCache prog;
        eco::jit::ProgramKey key;
        key.digest[0] = 2;
        LoadOptions o = options(&cache);
        o.programCache = &prog;
        o.programKey = key;
        Ran cold;
        CHILD_CHECK(run(o, &cache, cold));
        CHILD_CHECK(cold.totals.tierPublished >= 50);
        cache.forget();
        o.moduleLoadHold = eco::jit::ModuleLoadHold::UntilExit;
        auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(manyUnits(), "tier-cache"), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        CHILD_CHECK(p->engine->moduleLoad() != nullptr);
        cache.mainStarted = true;
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == kManyUnitsResult);
        // This must come before `finishForExit`, which gives up the held load.
        bool all = false;
        for (int i = 0; i < 2000 && !all; ++i) {
            all = p->lazyTotals().tierPublished >= cold.totals.tierPublished;
            if (!all) std::this_thread::sleep_for(10ms);
        }
        const LazyTotals before = p->lazyTotals();
        std::fprintf(stderr, "  published %u of %u before the exit, %u parked, %u lookups\n", before.tierPublished,
                     cold.totals.tierPublished, before.tierParked, before.tierLookups);
        CHILD_CHECK(all);
        CHILD_CHECK(std::string(p->engine->moduleLoad()->stateName()) != "loaded");
        p->finishForExit();
        CHILD_CHECK(p->entry() == kManyUnitsResult);
        const auto hits = cache.of(RecordingCache::Hit, CachedKind::HotUnit);
        CHILD_CHECK(hits.size() == cold.totals.tierPublished);
        CHILD_CHECK(cache.of(RecordingCache::Key, CachedKind::HotUnit).empty());
        return 0;
    });
}

/// Checks that a tier-1 key is computed only for a unit that tiers.
///
/// The cache is first filled by a run in which at least 50 units tier, so a lookup of any of them would hit. In a
/// second run only the unit of f40 is selected for tiering. One key is computed, for f40 and after main has started. It
/// hits, and f40 is the one unit published at tier 1.
void testLookupsOnlyAfterHot() {
    inChild([] {
        static RecordingCache cache;
        Ran cold;
        CHILD_CHECK(run(options(&cache), &cache, cold));
        const size_t all = cache.of(RecordingCache::Key, CachedKind::HotUnit).size();
        CHILD_CHECK(all >= 50);   // Without a selection there are many.
        cache.forget();
        LoadOptions o = options(&cache);
        o.tierSelect.kind = eco::jit::TierSelection::Kind::Heads;
        o.tierSelect.heads = {"f40"};
        Ran one;
        CHILD_CHECK(run(o, &cache, one, {"f40", "f80"}));
        const auto keys = cache.of(RecordingCache::Key, CachedKind::HotUnit);
        CHILD_CHECK(keys.size() == 1 && keys[0].head == "f40" && keys[0].afterMain);
        CHILD_CHECK(cache.of(RecordingCache::Hit, CachedKind::HotUnit).size() == 1);
        CHILD_CHECK(one.totals.tierPublished == 1);
        CHILD_CHECK(one.state["f40"] == TierState::Hot && one.state["f80"] != TierState::Hot);
        return 0;
    });
}

/// Fills `cache` with one run, then runs the program again with `edit` changing the results of tier-1 lookups.
///
/// `edit` gets the key and the result, which is empty for a miss, and may replace it. It is called on the engine's
/// compile threads. `out` and `heads` are those of the second run, as for `run`. The events of the first run are
/// forgotten. Returns false if a run fails or if the first published fewer than 50 units at tier 1.
bool editedRun(RecordingCache &cache,
               std::function<void(const UnitCacheKey &, std::optional<CachedUnit> &)> edit, Ran &out,
               const std::vector<std::string> &heads) {
    Ran cold;
    if (!run(options(&cache), &cache, cold) || cold.totals.tierPublished < 50)
        return false;
    cache.forget();
    cache.onLookup = [edit](const UnitCacheKey &k, std::optional<CachedUnit> &u) {
        if (k.kind == CachedKind::HotUnit)
            edit(k, u);
    };
    const bool ok = run(options(&cache), &cache, out, heads);
    cache.onLookup = nullptr;
    return ok;
}

/// Returns copies of the tier-1 events of `op` for the unit whose head is `head`, in order.
std::vector<RecordingCache::Event> hotOf(RecordingCache &cache, RecordingCache::Op op,
                                         const std::string &head) {
    std::vector<RecordingCache::Event> out;
    for (const auto &e : cache.of(op, CachedKind::HotUnit))
        if (e.head == head)
            out.push_back(e);
    return out;
}

/// Checks that a tier-0 entry is refused where a tier-1 one is wanted.
///
/// The lookup of f40's tier-1 object returns its tier-0 entry, whose facts name the body `__eco_body.f40`. That is the
/// one tier-1 entry reported as bad, with that reason. A new tier-1 object is stored for f40, which ends at tier 1, and
/// no unit is abandoned.
void testPreLinkPrefixRefusesTier0() {
    inChild([] {
        static RecordingCache cache;
        Ran r;
        CHILD_CHECK(editedRun(
            cache,
            [](const UnitCacheKey &k, std::optional<CachedUnit> &u) {
                if (k.head != "f40")
                    return;
                auto code = cache.entry(CachedKind::CodeUnit, "f40");
                if (!code)
                    return;
                CachedUnit c;
                c.object = llvm::MemoryBuffer::getMemBufferCopy(code->object, k.objectName);
                c.facts = code->facts;
                u = std::move(c);
            },
            r, {"f40"}));
        const auto failed = hotOf(cache, RecordingCache::Failed, "f40");
        CHILD_CHECK(failed.size() == 1);
        CHILD_CHECK(contains(failed[0].detail, "the facts name __eco_body.f40 for member f40"));
        CHILD_CHECK(cache.of(RecordingCache::Failed, CachedKind::HotUnit).size() == 1);
        const auto linked = hotOf(cache, RecordingCache::Linked, "f40");
        CHILD_CHECK(linked.size() == 1 && linked[0].store);
        CHILD_CHECK(r.state["f40"] == TierState::Hot && r.totals.tierAbandoned == 0);
        return 0;
    });
}

/// Checks that a hit is refused if its object holds what a tier-1 object must not, although its facts are right and it
/// defines the body.
///
/// The object returned for f40 also defines a global variable, and the one for f80 has an initialiser. These two
/// entries are reported as bad, each with its reason, and no other tier-1 entry is. New tier-1 objects are stored for
/// both units, which end at tier 1, and no unit is abandoned.
void testHitRunsHotObjectRefusal() {
    inChild([] {
        static RecordingCache cache;
        static const std::string withData = JitTestSupport::compileIR(
            "define i64 @__eco_hot.f40(i64 %x) { ret i64 7 }\n@g = global i64 0\n");
        static const std::string withInit = JitTestSupport::compileIR(
            "define i64 @__eco_hot.f80(i64 %x) { ret i64 7 }\n"
            "define internal void @init() { ret void }\n"
            "@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] "
            "[{ i32, ptr, ptr } { i32 65535, ptr @init, ptr null }]\n");
        Ran r;
        CHILD_CHECK(editedRun(
            cache,
            [](const UnitCacheKey &k, std::optional<CachedUnit> &u) {
                if (!u || (k.head != "f40" && k.head != "f80"))
                    return;
                u->object = llvm::MemoryBuffer::getMemBufferCopy(k.head == "f40" ? withData : withInit,
                                                                 k.objectName);
            },
            r, {"f40", "f80"}));
        const auto data = hotOf(cache, RecordingCache::Failed, "f40");
        const auto init = hotOf(cache, RecordingCache::Failed, "f80");
        CHILD_CHECK(data.size() == 1 && init.size() == 1);
        CHILD_CHECK(contains(data[0].detail, "defines g, not a body"));
        CHILD_CHECK(contains(init[0].detail, "initialiser section "));
        CHILD_CHECK(cache.of(RecordingCache::Failed, CachedKind::HotUnit).size() == 2);
        for (const char *head : {"f40", "f80"}) {
            const auto linked = hotOf(cache, RecordingCache::Linked, head);
            CHILD_CHECK(linked.size() == 1 && linked[0].store);
            CHILD_CHECK(r.state[head] == TierState::Hot);
        }
        CHILD_CHECK(r.totals.tierAbandoned == 0);
        return 0;
    });
}

/// Checks what follows when a tier-1 hit passes the checks of the lookup but is refused at its publication.
///
/// The facts returned for f40 name an external symbol that does not exist, which the engine finds before the link
/// begins. Compile thread 0 reports f40's entry as bad, once, and it is gone afterwards. Unlike an entry refused at the
/// lookup, it is not replaced: f40 is abandoned, and no tier-1 object of it is linked or stored. It is the only unit
/// abandoned, and f80 ends at tier 1.
void testLinkFailureDeletesAndAbandons() {
    inChild([] {
        static RecordingCache cache;
        Ran r;
        CHILD_CHECK(editedRun(
            cache,
            [](const UnitCacheKey &k, std::optional<CachedUnit> &u) {
                if (!u || k.head != "f40")
                    return;
                eco::LoweredUnit facts;
                if (llvm::errorToBool(eco::jit::decodeUnitFacts(u->facts, facts)))
                    return;
                facts.externalNames.push_back("eco_tier_cache_test_no_such_symbol");
                u->facts = eco::jit::encodeUnitFacts(facts);
            },
            r, {"f40", "f80"}));
        const auto failed = cache.of(RecordingCache::Failed, CachedKind::HotUnit);
        CHILD_CHECK(failed.size() == 1 && failed[0].head == "f40" && failed[0].thread == 0);
        CHILD_CHECK(hotOf(cache, RecordingCache::Linked, "f40").empty());
        CHILD_CHECK(r.state["f40"] == TierState::Abandoned && r.state["f80"] == TierState::Hot);
        CHILD_CHECK(r.totals.tierAbandoned == 1);
        CHILD_CHECK(!cache.entry(CachedKind::HotUnit, "f40").has_value());
        return 0;
    });
}

/// Checks that a warning put into the facts of the tier-1 hits does not appear on the child's stderr.
///
/// In the run with the warning, at least 50 tier-1 lookups hit and no tier-1 entry is reported as bad.
void testHitDiagnosticsSilent() {
    ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        static RecordingCache cache;
        Ran ran;
        CHILD_CHECK(editedRun(
            cache,
            [](const UnitCacheKey &, std::optional<CachedUnit> &u) {
                if (!u)
                    return;
                eco::LoweredUnit facts;
                if (llvm::errorToBool(eco::jit::decodeUnitFacts(u->facts, facts)))
                    return;
                facts.diagnostics = "warning: injected by the tier cache test\n";
                u->facts = eco::jit::encodeUnitFacts(facts);
            },
            ran, {}));
        CHILD_CHECK(cache.of(RecordingCache::Hit, CachedKind::HotUnit).size() >= 50);
        CHILD_CHECK(cache.of(RecordingCache::Failed, CachedKind::HotUnit).empty());
        return 0;
    });
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
    TEST_ASSERT(r.stderrText.find("injected by the tier cache test") == std::string::npos);
}

/// Returns the last field, the number of calls, of the first row of `csv` whose name is `name`, or 0 if there is none.
///
/// `csv` is what `LoweringStats::print` writes, with the columns `section,name,seconds,calls`.
uint64_t statCalls(const std::string &csv, const std::string &name) {
    std::stringstream ss(csv);
    for (std::string line; std::getline(ss, line);) {
        const std::string want = "," + name + ",";
        const size_t at = line.find(want);
        if (at == std::string::npos)
            continue;
        return std::strtoull(line.substr(line.rfind(',') + 1).c_str(), nullptr, 10);
    }
    return 0;
}

/// Checks that the use of the cache by tier jobs is not counted in the lowering statistics.
///
/// In a second run, with at least 50 tier-1 hits, the rows for computing digests, for lookups and for checking hits
/// have exactly as many calls as the cache saw tier-0 keys, lookups and hits of code units. Other rows are not checked.
void testNoStatsRows() {
    inChild([] {
        static RecordingCache cache;
        Ran cold;
        CHILD_CHECK(run(options(&cache), &cache, cold));
        cache.forget();
        char path[] = "/tmp/eco-tier-cache-stats-XXXXXX";
        const int fd = mkstemp(path);
        CHILD_CHECK(fd >= 0);
        close(fd);
        static eco::LoweringStats stats;
        LoadOptions o = options(&cache);
        o.stats = &stats;
        Ran warm;
        CHILD_CHECK(run(o, &cache, warm));
        setenv("ECO_LOWERING_STATS_CSV", path, 1);
        std::string text;
        llvm::raw_string_ostream os(text);
        stats.print(os);
        unsetenv("ECO_LOWERING_STATS_CSV");
        std::ifstream in(path);
        std::stringstream csv;
        csv << in.rdbuf();
        std::remove(path);
        const size_t hotHits = cache.of(RecordingCache::Hit, CachedKind::HotUnit).size();
        CHILD_CHECK(hotHits >= 50 && hotHits == warm.totals.tierPublished);
        const uint64_t digests = statCalls(csv.str(), "  cache digest");
        CHILD_CHECK(digests >= 50);
        CHILD_CHECK(digests == cache.of(RecordingCache::Key, CachedKind::CodeUnit).size());
        CHILD_CHECK(statCalls(csv.str(), "  cache lookup") ==
                    cache.of(RecordingCache::Lookup, CachedKind::CodeUnit).size());
        CHILD_CHECK(statCalls(csv.str(), "  cache check") ==
                    cache.of(RecordingCache::Hit, CachedKind::CodeUnit).size());
        return 0;
    });
}

/// Checks that a tier-0 object whose lowering changed a function's ABI is linked but not stored.
///
/// The seam marks the fresh tier-0 object of f40 so. The engine relies on this rule when it takes every tier-0 hit to
/// have kept the ABI. The objects of the other code units are stored. The unit of f40 is abandoned, and no tier-1 key
/// is computed for it, while f80 ends at tier 1.
void testTierZeroAbiUnstableNotStored() {
    inChild([] {
        static RecordingCache cache;
        LoadOptions o = options(&cache);
        o.tierSeam = [](TierSeam point, uint32_t, eco::LoweredUnit *lowered) -> bool {
            if (point == TierSeam::TierZeroLowered && lowered->bodies.size() == 1 &&
                lowered->bodies[0] == "__eco_body.f40") {
                lowered->abiStable = false;
                lowered->abiChanged = {"f40"};
            }
            return false;
        };
        Ran r;
        CHILD_CHECK(run(o, &cache, r, {"f40", "f80"}));
        CHILD_CHECK(r.state["f40"] == TierState::Abandoned && r.state["f80"] == TierState::Hot);
        size_t f40 = 0, others = 0;
        for (const auto &e : cache.of(RecordingCache::Linked, CachedKind::CodeUnit)) {
            if (e.head == "f40") {
                CHILD_CHECK(!e.store);
                ++f40;
            } else {
                CHILD_CHECK(e.store);
                ++others;
            }
        }
        CHILD_CHECK(f40 == 1 && others >= 50);
        CHILD_CHECK(!cache.entry(CachedKind::CodeUnit, "f40").has_value());
        CHILD_CHECK(hotOf(cache, RecordingCache::Key, "f40").empty());
        return 0;
    });
}

#if defined(__linux__) && defined(__x86_64__)
/// Checks that the key lines of a tier-1 request tell apart requests with different feedback.
///
/// Feedback is the list of targets, called arms, that tier-1 code tests for at a call through a closure. It is made
/// from the call counts that tier-0 code records. Here two snapshots with different counts but the same arms give the
/// same digest and the same lines. One with the arms in the other order gives another digest and other lines. A request
/// without feedback gives lines without `feedback=`, and one with it has its digest there.
void testFeedbackKeysApart() {
    // One function with one call site, whose words begin at word 0.
    eco::ProfileLayout l;
    eco::ProfileFunction f;
    f.hash = "0123456789abcdef";
    f.blocks = 1;
    f.sites = {eco::ProfileSite{0, 1, 0, false}};
    l.functions.push_back(f);
    l.words = eco::kProfileSiteWords;
    eco::jit::DescriptorNames names;
    names.add(0x1000, "dB");
    names.add(0x2000, "dA");
    names.seal();
    // The site's words when the target dB was called `b` times and dA `a` times. Words 2 to 5 are two pairs of a
    // descriptor's address and its count.
    auto words = [](uint64_t b, uint64_t a) {
        std::vector<uint64_t> w(eco::kProfileSiteWords, 0);
        w[0] = a + b;
        w[2] = 0x1000;
        w[3] = b;
        w[4] = 0x2000;
        w[5] = a;
        return w;
    };
    auto a = eco::jit::quantiseProfile(l, words(900, 100), 64, nullptr, &names);    // arms dB, dA
    auto a2 = eco::jit::quantiseProfile(l, words(940, 60), 64, nullptr, &names);    // arms dB, dA
    auto b = eco::jit::quantiseProfile(l, words(100, 900), 64, nullptr, &names);    // arms dA, dB
    TEST_ASSERT(a && a2 && b);
    TEST_ASSERT(a->text == a2->text && a->digest == a2->digest && a->digest != b->digest);
    eco::UnitRequest r;
    r.moduleName = "eco-unit-f";
    r.owned = {"f"};
    r.bodyPrefix = eco::kHotBodyPrefix;
    auto lines = [&](std::shared_ptr<const eco::UnitFeedback> fb) {
        eco::UnitRequest q = r;
        q.feedback = std::move(fb);
        std::string out;
        eco::jit::appendUnitRequestKey(q, out);
        return out;
    };
    const std::string none = lines(nullptr), la = lines(a), la2 = lines(a2), lb = lines(b);
    TEST_ASSERT(la == la2 && la != lb && la != none && lb != none);
    TEST_ASSERT(none.find("feedback=") == std::string::npos);
    TEST_ASSERT(la.find("feedback=" + a->digest) != std::string::npos);
}
#endif

#endif   // !_WIN32

}   // namespace

void registerJitTierCacheTests(Testing::TestSuite &suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("JitTierCache/coldStoresAfterPublish", testColdStoresAfterPublish));
    suite.add(Testing::TestCase("JitTierCache/storeFollowsPublication", testStoreFollowsPublication));
    suite.add(Testing::TestCase("JitTierCache/abandonedNotStored", testAbandonedNotStored));
    suite.add(Testing::TestCase("JitTierCache/warmHits", testWarmHits));
    suite.add(Testing::TestCase("JitTierCache/lookupsOnlyAfterHot", testLookupsOnlyAfterHot));
    suite.add(Testing::TestCase("JitTierCache/manifestHotAfterMain", testManifestHotAfterMain));
    suite.add(Testing::TestCase("JitTierCache/hitsWhileModuleHeld", testHitsWhileModuleHeld));
    suite.add(Testing::TestCase("JitTierCache/preLinkPrefixRefusesTier0", testPreLinkPrefixRefusesTier0));
    suite.add(Testing::TestCase("JitTierCache/hitRunsHotObjectRefusal", testHitRunsHotObjectRefusal));
    suite.add(Testing::TestCase("JitTierCache/linkFailureDeletesAndAbandons", testLinkFailureDeletesAndAbandons));
    suite.add(Testing::TestCase("JitTierCache/hitDiagnosticsSilent", testHitDiagnosticsSilent));
    suite.add(Testing::TestCase("JitTierCache/noStatsRows", testNoStatsRows));
    suite.add(Testing::TestCase("JitTierCache/tierZeroAbiUnstableNotStored", testTierZeroAbiUnstableNotStored));
#if defined(__linux__) && defined(__x86_64__)
    suite.add(Testing::TestCase("JitTierCache/FeedbackKeysApart", testFeedbackKeysApart));
#endif
#else
    (void)suite;
#endif
}
