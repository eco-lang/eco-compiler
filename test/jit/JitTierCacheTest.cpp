// Tier-1 objects in the unit cache (plans/eco-run-tiering-07-cache.md, JITC_001, JITC_003): a tier
// job looks its unit up under kind `hot` after main, a hit is checked and published with no backend
// work, a miss is stored only once the unit's slots were redirected, and a bad entry is deleted.
// The cases are registered as JitTierCache/<name>. Each runs in a forked child against a
// synchronous in-memory cache that records every call; the real cache (EcoRunCache) is covered by
// EcoRunCacheTest.cpp and test/eco-run/run_cache_test.py.
//
// Every tiered run is forced (theta 0) with a drain, so which units tier does not depend on a
// detector or on time. No case asserts how long anything took.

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

#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if !defined(_WIN32)   // every case forks a child: POSIX only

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

constexpr int64_t kManyUnitsResult = 1667225;

// 2,000 one-function units reached through a table, of which main calls f0, f40, f80, ...
// (gen_many_units.py).
const std::string &manyUnits() {
    static const std::string text = [] {
        std::ifstream in(std::string(REPO_ROOT) + "/test/jit/many_units_2000.mlir");
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }();
    return text;
}

std::string hex(const eco::jit::Digest &d) {
    std::string out;
    char b[3];
    for (uint8_t v : d) {
        std::snprintf(b, sizeof b, "%02x", v);
        out += b;
    }
    return out;
}

/**
 * A synchronous in-memory unit cache that records what the engine asks of it, in order.
 * `onLookup` may replace or edit what a lookup returns.
 */
struct RecordingCache : eco::jit::UnitObjectCache {
    enum Op { Key, Lookup, Hit, Linked, Failed, Published };
    struct Event {
        Op op;
        CachedKind kind = CachedKind::CodeUnit;
        std::string head;
        LowerReason why = LowerReason::Start;
        int thread = -1;         // the compile thread number of the caller
        bool afterMain = false;  // `mainStarted` when the call was made
        bool store = false;      // Linked: a copy came with it
        std::string detail;      // Failed: the reason; Key: the request lines
        uint32_t unit = 0;       // Published: the unit
    };
    struct Entry {
        std::string object, facts;
    };
    using Id = std::pair<CachedKind, std::string>;   // kind and head

    std::mutex m;
    std::map<std::string, Entry> entries;   // by key
    std::map<Id, std::string> keyOf;        // the last key computed for a kind and head
    std::map<Id, std::string> contentOf;    // its content digest
    std::map<Id, std::string> linesOf;      // its request lines
    std::vector<Event> events;
    std::atomic<bool> mainStarted{false};
    std::function<void(const UnitCacheKey &, std::optional<CachedUnit> &)> onLookup;

    void add(Event e) {
        e.thread = eco::jit::UnitScheduler::currentThreadNumber();
        e.afterMain = mainStarted.load();
        std::lock_guard<std::mutex> lock(m);
        events.push_back(std::move(e));
    }
    // The entry of `kind` and `head`, if one is stored.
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
    // The events of `op` and `kind`.
    std::vector<Event> of(Op op, CachedKind kind) {
        std::lock_guard<std::mutex> lock(m);
        std::vector<Event> out;
        for (const Event &e : events)
            if (e.op == op && e.kind == kind)
                out.push_back(e);
        return out;
    }
    void forget() {
        std::lock_guard<std::mutex> lock(m);
        events.clear();
    }

    UnitCacheKey key(CachedKind kind, llvm::StringRef head, LowerReason why,
                     const eco::jit::Digest &content, llvm::StringRef requestLines) override {
        UnitCacheKey k;
        k.digest = content;
        uint64_t h = 1469598103934665603ull ^ static_cast<uint64_t>(kind);   // FNV-1a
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

// Base -O0, no speculation, one function per unit, the environment's tiering variables cleared;
// with `tier`, tiering on and forced with a drain at exit.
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

/**
 * What one run of the program left.
 */
struct Ran {
    LazyTotals totals;
    std::map<std::string, TierState> state;   // by head, of the heads asked for
};

// Loads and runs the program under `o` to its exit (the drain included). Returns false, with a
// line on stderr, when the load fails or the result is wrong. `cache->mainStarted` follows main.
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
    if (p->programStore) {   // the program cache's tests: drain the tier jobs, then every store
        p->engine->finishForExit();
        p->programStore->settle();
    }
    p->finishForExit();
    if (p->entry() != kManyUnitsResult) {   // again, through whatever was switched
        std::fprintf(stderr, "wrong result after the exit\n");
        return false;
    }
    out.totals = p->lazyTotals();
    const LazyEngine &e = *p->engine;
    for (const std::string &h : heads)
        out.state[h] = e.tierState(e.plan().index.functions[e.plan().index.byName.lookup(h)].unit);
    return true;
}

void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

bool contains(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

// The request lines without the counting line of a counted tier-0 request (CGEN_108).
std::string withoutCounting(const std::string &lines) {
    std::string out;
    std::stringstream ss(lines);
    for (std::string line; std::getline(ss, line);)
        if (line.rfind("counting=", 0) != 0)
            out += line + "\n";
    return out;
}

// coldStoresAfterPublish: every tier-1 object is stored once, by compile thread 0, for the reason
// `tier`, after its unit's tier-1 publication; its facts name __eco_hot. bodies; no tier key is
// computed before main; and tiering changes no tier-0 unit module and no tier-0 request beyond the
// counting line.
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
            // True of every request without loop entries, which is every request made today.
            for (const std::string &b : facts.bodies)
                CHILD_CHECK(b.rfind("__eco_hot.", 0) == 0);
        }
        for (const auto &e : cache.of(RecordingCache::Key, CachedKind::HotUnit))
            CHILD_CHECK(e.afterMain && e.why == LowerReason::TierUp);
        CHILD_CHECK(cache.of(RecordingCache::Failed, CachedKind::HotUnit).empty());
        // The same program untiered: the same tier-0 modules and requests.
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

// storeFollowsPublication: at the moment the cache hears `linked` for a tier-1 object, the
// publication hook of that unit's tier-1 object has already run.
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
        // Thread 0 does both, one unit at a time: each hot `linked` directly follows a
        // `Published` among the events of thread 0 after main.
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

// abandonedNotStored: with less than kTierSlabReserve of the slab free every tier link is
// refused: nothing is stored for kind hot, and a cached tier-1 object refused for the reserve
// keeps its entry.
void testAbandonedNotStored() {
    inChild([] {
        static RecordingCache cache;
        LoadOptions small = options(&cache);
        small.engine.codeSlabBytes = eco::jit::kTierSlabReserve / 2;   // never the reserve free
        Ran r;
        CHILD_CHECK(run(small, &cache, r));
        CHILD_CHECK(r.totals.tierQueued >= 50 && r.totals.tierPublished == 0);
        CHILD_CHECK(r.totals.tierAbandoned == r.totals.tierQueued);
        CHILD_CHECK(cache.of(RecordingCache::Linked, CachedKind::HotUnit).empty());
        CHILD_CHECK(cache.of(RecordingCache::Failed, CachedKind::HotUnit).empty());
        CHILD_CHECK(!cache.of(RecordingCache::Lookup, CachedKind::HotUnit).empty());
        // Warm the cache with a slab that has room, then refuse every hit for the reserve.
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

// warmHits: a second run on the same cache tiers every unit the first did, all from the cache,
// with the same result; under another counting form too, since a tier-1 request carries none.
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
                CHILD_CHECK(!e.store && e.why == LowerReason::TierUp);   // nothing lowered, nothing stored
            CHILD_CHECK(cache.of(RecordingCache::Failed, CachedKind::HotUnit).empty());
            // The other counting form has tier-0 keys of its own (CGEN_108).
            const size_t codeHits = cache.of(RecordingCache::Hit, CachedKind::CodeUnit).size();
            if (detect == eco::jit::kDefaultTierDetect)
                CHILD_CHECK(codeHits >= 50);
            else
                CHILD_CHECK(codeHits < 50);
        }
        return 0;
    });
}

// manifestHotAfterMain (tiering 12, A4): with the program cache, a warm run finds every code unit
// and every tier-1 unit through the manifest: no key is computed (no unit module was built), the
// tier-1 lookups are made only after main by the tier jobs (JITC_001's hot rule), each hits and
// links for `tier`, and nothing is stored again.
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

// hitsWhileModuleHeld (U21, the warm-run tier stall): on a warm start the module loads in the
// background, and here it is held until the exit (it never loads). The tier jobs still find every
// tier-1 unit through the manifest and publish it while main runs: neither a hit nor the facts
// build waits for the module holding a tier thread. Before U21 the facts build waited for the
// module first, so nothing tiered before the exit.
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
        CHILD_CHECK(p->engine->moduleLoad() != nullptr);   // a warm start: loaded in the background
        cache.mainStarted = true;
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == kManyUnitsResult);
        // Before the exit (which stops the held load): every tier-up published from the cache.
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

// lookupsOnlyAfterHot: a tier key is computed only for a unit that tiers in this run, and only
// after main: with a selection of one head, for that head alone.
void testLookupsOnlyAfterHot() {
    inChild([] {
        static RecordingCache cache;
        // Warm, so that a lookup of any unit would hit.
        Ran cold;
        CHILD_CHECK(run(options(&cache), &cache, cold));
        const size_t all = cache.of(RecordingCache::Key, CachedKind::HotUnit).size();
        CHILD_CHECK(all >= 50);   // the control: without a selection, every tiered unit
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

// The second run of the cases below: `edit` changes what the lookup of a tier-1 entry returns.
// Returns the run's record through `out`.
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

// The events of `op` for kind hot and `head`.
std::vector<RecordingCache::Event> hotOf(RecordingCache &cache, RecordingCache::Op op,
                                         const std::string &head) {
    std::vector<RecordingCache::Event> out;
    for (const auto &e : cache.of(op, CachedKind::HotUnit))
        if (e.head == head)
            out.push_back(e);
    return out;
}

// preLinkPrefixRefusesTier0: a tier-0 entry offered for a tier-1 key fails the pre-link check
// (its facts name __eco_body. bodies), is deleted, and the unit is lowered afresh in the same
// job, published and stored.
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

// hitRunsHotObjectRefusal: a tier-1 entry whose object defines global data, or holds an
// initialiser, passes the body checks and is refused by the hot-object check on the hit; the
// entry is deleted and the unit lowered afresh in the same job, published and stored.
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

// linkFailureDeletesAndAbandons: a tier-1 entry that publishHot refuses (its facts name an
// external symbol nobody defines) is deleted once, its unit is abandoned with no second link,
// and nothing is stored for it.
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

// hitDiagnosticsSilent: the warnings in a tier-1 entry's facts are never printed.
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

// The `calls` of the phase `name` in a statistics CSV (`section,name,seconds,calls`); 0 when the
// row is absent.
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

// noStatsRows: a tier job's lookup adds nothing to the lowering statistics: the cache rows count
// the tier-0 lookups only.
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

// tierZeroAbiUnstableNotStored: a tier-0 object whose lowering changed a member's ABI is linked
// but never stored (JITC_003), so every tier-0 hit is ABI-stable; its unit never tiers and so
// has no tier-1 entry either.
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

#if defined(__linux__) && defined(__x86_64__)   // the tier-0 profile is Linux x86-64 only
// FeedbackKeysApart (CGEN_112, CGEN_113, plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md
// P4): a tier-1 request carries its quantised target profile as `feedback=<digest>`. Two
// different arm lists give two keys; two snapshots of different counts but the same arms give one
// key; no feedback gives a third, without the line. (Until user ruling U20 this case quantised
// branch classes, and FeedbackKeyStable checked them across two monitor-driven runs; both went
// with the branch profile.)
void testFeedbackKeysApart() {
    // One function with one site at word 0: reached, generic, four (descriptor, count) pairs, other.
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
    auto words = [](uint64_t b, uint64_t a) {
        std::vector<uint64_t> w(eco::kProfileSiteWords, 0);
        w[0] = a + b;
        w[2] = 0x1000;
        w[3] = b;
        w[4] = 0x2000;
        w[5] = a;
        return w;
    };
    auto a = eco::jit::quantiseProfile(l, words(900, 100), 64, nullptr, &names);    // dB dA
    auto a2 = eco::jit::quantiseProfile(l, words(940, 60), 64, nullptr, &names);    // the same arms
    auto b = eco::jit::quantiseProfile(l, words(100, 900), 64, nullptr, &names);    // dA dB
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
