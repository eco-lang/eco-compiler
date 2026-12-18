// The JIT's object events and object transform (plans/eco-run-jit-11-jitlink.md, step 0.6):
// JitObjectEvents/*. Each case loads a program through the lazy engine (RuntimeDyld) in a forked
// child, one engine per process (ForkedChild.hpp), and watches the `JitObjectListener` feed that
// tooling (perf maps, crash reports) relies on: one event per object, the stub block first, each
// before any slot points into its object and after its stack map section is in the stack map.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/allocator/StackMap.hpp"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/jit/EcoStubBlock.h"
#include "../../runtime/src/jit/EcoUnitCache.h"

#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int kChainLength = 300;

// main -> f0 -> f1 -> ... -> f299, each adding 1: main returns 300. Every call is certain to run,
// so with ECO_JIT_UNIT_MAX_OPS=0 each function is a unit of its own, linked on its first call.
// f299 calls @id through the pointer in @idp (an indirect call, which may collect), so no function
// of the chain is GC-free and every call is a statepoint: every unit has a stack map record. @idp
// makes the data unit define a global.
std::string chainModule() {
    std::string m = "module {\n"
                    "  llvm.func @id(%x: i64) -> i64 {\n    llvm.return %x : i64\n  }\n"
                    "  llvm.mlir.global internal constant @idp() : !llvm.ptr {\n"
                    "    %f = llvm.mlir.addressof @id : !llvm.ptr\n"
                    "    llvm.return %f : !llvm.ptr\n  }\n";
    for (int i = 0; i < kChainLength; ++i) {
        m += "  func.func @f" + std::to_string(i) + "(%x: i64) -> i64 {\n";
        m += "    %one = arith.constant 1 : i64\n";
        if (i + 1 < kChainLength) {
            m += "    %r = \"eco.call\"(%x) {callee = @f" + std::to_string(i + 1) +
                 "} : (i64) -> i64\n";
            m += "    %s = eco.int.add %r, %one : i64\n";
        } else {
            m += "    %pp = llvm.mlir.addressof @idp : !llvm.ptr\n";
            m += "    %fp = llvm.load %pp : !llvm.ptr -> !llvm.ptr\n";
            m += "    %r = llvm.call %fp(%x) : !llvm.ptr, (i64) -> i64\n";
            m += "    %s = eco.int.add %r, %one : i64\n";
        }
        m += "    eco.return %s : i64\n  }\n";
    }
    m += "  func.func @main() -> i64 {\n"
         "    %z = arith.constant 0 : i64\n"
         "    %r = \"eco.call\"(%z) {callee = @f0} : (i64) -> i64\n"
         "    return %r : i64\n  }\n}\n";
    return m;
}

// @g is reached only through @table, so no call to it is certain and main never calls it; the
// test links g's unit itself and calls g through its stub: g(x) = h(x) * 3 + 1, h(x) = x + 2,
// where h calls @id through @idp (an indirect call), so g's call of h is a statepoint.
const char *kSideUnit = R"mlir(
module {
  llvm.func @id(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  llvm.mlir.global internal constant @idp() : !llvm.ptr {
    %f = llvm.mlir.addressof @id : !llvm.ptr
    llvm.return %f : !llvm.ptr
  }
  llvm.func @h(%x: i64) -> i64 {
    %pp = llvm.mlir.addressof @idp : !llvm.ptr
    %fp = llvm.load %pp : !llvm.ptr -> !llvm.ptr
    %r = llvm.call %fp(%x) : !llvm.ptr, (i64) -> i64
    %two = llvm.mlir.constant(2 : i64) : i64
    %s = llvm.add %r, %two : i64
    llvm.return %s : i64
  }
  llvm.func @g(%x: i64) -> i64 {
    %r = llvm.call @h(%x) : (i64) -> i64
    %three = llvm.mlir.constant(3 : i64) : i64
    %one = llvm.mlir.constant(1 : i64) : i64
    %p = llvm.mul %r, %three : i64
    %s = llvm.add %p, %one : i64
    llvm.return %s : i64
  }
  llvm.mlir.global internal constant @table() : !llvm.ptr {
    %f = llvm.mlir.addressof @g : !llvm.ptr
    llvm.return %f : !llvm.ptr
  }
  llvm.mlir.global internal @sink() : !llvm.ptr {
    %n = llvm.mlir.zero : !llvm.ptr
    llvm.return %n : !llvm.ptr
  }
  llvm.func @main() -> i64 {
    %t = llvm.mlir.addressof @table : !llvm.ptr
    %f = llvm.load %t : !llvm.ptr -> !llvm.ptr
    %s = llvm.mlir.addressof @sink : !llvm.ptr
    llvm.store %f, %s : !llvm.ptr, !llvm.ptr
    %z = llvm.mlir.constant(0 : i64) : i64
    llvm.return %z : i64
  }
}
)mlir";

#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

// Runs `scenario` in a forked child and fails with its stderr when it does not exit 0.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}
#endif

// The linker the current case runs on: each case runs once per linker
// (plans/eco-run-jit-11-jitlink.md, step 1 item 9).
eco::jit::JITLinkerKind gLinker = eco::jit::JITLinkerKind::RuntimeDyld;

// Runs `test` once with RuntimeDyld and, on Linux x86-64, once with JITLink.
void onEachLinker(void (*test)()) {
    gLinker = eco::jit::JITLinkerKind::RuntimeDyld;
    test();
#if defined(__linux__) && defined(__x86_64__)
    gLinker = eco::jit::JITLinkerKind::JITLink;
    test();
#endif
}

llvm::Expected<eco::jit::LinkedProgram> loadText(const std::string &mlir, eco::jit::LoadOptions o) {
    o.fatalPrefix = "JitObjectEvents: ";
    o.engine.linker = gLinker;
    return eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(mlir, "jit-object-events"), o);
}

// The address of the first stack map record of `data`, if it is a stack map section (version 3)
// whose first function lies in [codeLo, codeHi); 0 otherwise. Layout: a 16-byte header (version,
// two reserved fields, then the function, constant and record counts), the function table (24
// bytes each), the constants (8 bytes each), then the records (id u64, offset u32, ...).
uint64_t firstRecordAddress(uint64_t lo, uint64_t hi, uint64_t codeLo, uint64_t codeHi) {
    if (hi - lo < 16)
        return 0;
    const auto *p = reinterpret_cast<const uint8_t *>(lo);
    if (p[0] != 3)
        return 0;
    uint32_t nFunctions, nConstants, nRecords;
    std::memcpy(&nFunctions, p + 4, 4);
    std::memcpy(&nConstants, p + 8, 4);
    std::memcpy(&nRecords, p + 12, 4);
    const uint64_t records = 16 + 24ull * nFunctions + 8ull * nConstants;
    if (nFunctions == 0 || nRecords == 0 || records + 12 > hi - lo)
        return 0;
    uint64_t fn;
    std::memcpy(&fn, p + 16, 8);
    if (fn < codeLo || fn >= codeHi)
        return 0;
    uint32_t offset;
    std::memcpy(&offset, p + records + 8, 4);
    return fn + offset;
}

/**
 * Keeps a copy of every event, with the thread it arrived on.
 */
struct RecordingListener : eco::jit::JitObjectListener {
    std::mutex mu;
    std::vector<eco::jit::JitObject> events;
    std::vector<std::thread::id> threads;
    void objectLinked(const eco::jit::JitObject &o) override {
        std::lock_guard<std::mutex> lock(mu);
        events.push_back(o);
        threads.push_back(std::this_thread::get_id());
    }
};

bool inside(std::pair<uint64_t, uint64_t> slab, uint64_t lo, uint64_t hi) {
    return lo >= slab.first && hi <= slab.second && lo <= hi;
}

// eventsPerObject: one event for the stub block (first), one for the data unit, one per linked
// unit, each object name once; main's body address in the events is lookupAll's; every range and
// symbol lies in the slab; with the call census on, a unit with an initialiser has an initArray.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testEventsPerObject() {
    inChild([] {
        setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
        setenv("ECO_CALL_CENSUS", "1", 1);
        static RecordingListener listener;
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.speculate = eco::jit::SpeculatePolicy::Off;
        o.engine.objectListeners.push_back(&listener);
        auto p = loadText(chainModule(), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        CHILD_CHECK(p->lazy);
        CHILD_CHECK(p->stackMapsComplete());
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == kChainLength);
        std::lock_guard<std::mutex> lock(listener.mu);
        const auto &ev = listener.events;
        CHILD_CHECK(!ev.empty());
        CHILD_CHECK(ev[0].name == eco::jit::kStubObjectName);
        std::set<std::string> names;
        int data = 0, units = 0, withInit = 0;
        for (const auto &e : ev) {
            CHILD_CHECK(names.insert(e.name).second);
            // The data unit: "eco-data", or "eco-data.<k>" for its slices under JITLink.
            if (e.name == "eco-data" || e.name.rfind("eco-data.", 0) == 0)
                ++data;
            else if (e.name.rfind("eco-unit-", 0) == 0)
                ++units;
            if (e.initArray.second > e.initArray.first)
                ++withInit;
        }
        CHILD_CHECK(data == 1);
        CHILD_CHECK((uint64_t)units == p->lazyTotals().unitsLowered);
        CHILD_CHECK(units == kChainLength + 2);   // f0..f299, main, id
        CHILD_CHECK(ev.size() == (size_t)units + 2);
        CHILD_CHECK(withInit >= 1);
        auto mainBody = p->engine->jit().lookupAll({"__eco_body.eco_main"});
        CHILD_CHECK(bool(mainBody));
        uint64_t seen = 0;
        const auto slab = p->engine->jit().codeSlabRange();
        for (const auto &e : ev) {
            for (auto [lo, hi] : e.code)
                CHILD_CHECK(inside(slab, lo, hi));
            for (auto [lo, hi] : e.data)
                CHILD_CHECK(inside(slab, lo, hi));
            for (const auto &s : e.symbols) {
                CHILD_CHECK(inside(slab, s.address, s.address + s.size));
                if (s.name == "__eco_body.eco_main")
                    seen = s.address;
            }
        }
        CHILD_CHECK(seen != 0 && seen == (*mainBody)[0]);
        return 0;
    });
}
#endif

/**
 * At each unit's event: whether any member's slot already holds the member's body (it must not:
 * events precede the slot stores, M33f), and whether the unit's first stack map record is found
 * in the stack map (it must be: the section is added before the event).
 */
struct OrderListener : eco::jit::JitObjectListener {
    Elm::StackMap *map = nullptr;
    std::map<std::string, uint64_t> slots;   // __eco_slot.n -> slot address
    int slotsEarly = 0, unitsWithRecords = 0, recordsMissing = 0;
    std::mutex mu;
    void objectLinked(const eco::jit::JitObject &o) override {
        std::lock_guard<std::mutex> lock(mu);
        if (o.name == eco::jit::kStubObjectName) {
            for (const auto &s : o.symbols)
                if (s.name.rfind("__eco_slot.", 0) == 0)
                    slots[s.name] = s.address;
            return;
        }
        if (o.name.rfind("eco-unit-", 0) != 0)
            return;
        for (const auto &s : o.symbols) {
            if (s.name.rfind("__eco_body.", 0) != 0)
                continue;
            auto it = slots.find("__eco_slot." + s.name.substr(11));
            if (it == slots.end())
                continue;
            auto *slot = reinterpret_cast<std::atomic<uint64_t> *>(it->second);
            if (slot->load(std::memory_order_acquire) == s.address)
                ++slotsEarly;
        }
        uint64_t codeLo = ~0ull, codeHi = 0;
        for (auto [lo, hi] : o.code) {
            codeLo = std::min(codeLo, lo);
            codeHi = std::max(codeHi, hi);
        }
        for (auto [lo, hi] : o.data) {
            const uint64_t ra = firstRecordAddress(lo, hi, codeLo, codeHi);
            if (ra == 0)
                continue;
            ++unitsWithRecords;
            if (!map->findRecord(ra))
                ++recordsMissing;
        }
    }
};

// beforeLinkReturns: two compile threads, lazy: in every unit's event no slot of it holds its
// body yet, and its stack map record is already found.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testBeforeLinkReturns() {
    inChild([] {
        setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
        static Elm::StackMap map;
        static OrderListener listener;
        listener.map = &map;
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = eco::jit::SpeculatePolicy::Off;
        o.engine.stackMap = &map;
        o.engine.objectListeners.push_back(&listener);
        auto p = loadText(chainModule(), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        CHILD_CHECK(p->compileThreads == 2);
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == kChainLength);
        std::lock_guard<std::mutex> lock(listener.mu);
        CHILD_CHECK(listener.slots.size() == (size_t)kChainLength + 2);
        CHILD_CHECK(listener.slotsEarly == 0);
        CHILD_CHECK(listener.unitsWithRecords >= kChainLength);
        CHILD_CHECK(listener.recordsMissing == 0);
        return 0;
    });
}
#endif

// linkOnOtherThread: g's unit is lowered on one thread and linked by linkAndPublish on another,
// as a speculatively lowered unit is (06); the event arrives on the linking thread, the unit's
// stack map record is found, and g, called through its stub, returns the right value.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testLinkOnOtherThread() {
    inChild([] {
        setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
        static RecordingListener listener;
        static Elm::StackMap map;
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.speculate = eco::jit::SpeculatePolicy::Off;
        o.engine.stackMap = &map;
        o.engine.objectListeners.push_back(&listener);
        auto p = loadText(kSideUnit, o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        eco::jit::LazyEngine &e = *p->engine;
        const uint32_t g = e.plan().index.byName.lookup("g");
        const uint32_t u = e.plan().index.functions[g].unit;
        CHILD_CHECK(e.stubs()->slotValue(g) == e.stubs()->lazyEntryAddress(g));
        std::optional<eco::LoweredUnit> lowered;
        std::thread lowering([&] {
            auto m = e.buildUnitModule(u);
            if (!m) {
                llvm::consumeError(m.takeError());
                return;
            }
            auto l = eco::lowerUnitModule(**m, e.request(u));
            m->release()->erase();
            if (l)
                lowered = std::move(*l);
            else
                llvm::consumeError(l.takeError());
        });
        lowering.join();
        CHILD_CHECK(lowered.has_value());
        std::thread::id linker;
        bool linked = false;
        std::thread linking([&] {
            linker = std::this_thread::get_id();
            // The test's thread, the mutator here, waits for this one and runs no JIT code.
            eco::jit::LazyEngine::MutatorParked parked(e);
            llvm::Error err = e.linkAndPublish(u, std::move(*lowered));
            linked = !err;
            if (err)
                std::fprintf(stderr, "linkAndPublish: %s\n", llvm::toString(std::move(err)).c_str());
        });
        linking.join();
        CHILD_CHECK(linked);
        CHILD_CHECK(e.stubs()->slotValue(g) != e.stubs()->lazyEntryAddress(g));
        {
            std::lock_guard<std::mutex> lock(listener.mu);
            const std::string name = "eco-unit-g";
            bool found = false;
            for (size_t k = 0; k < listener.events.size(); ++k) {
                const auto &ev = listener.events[k];
                if (ev.name != name)
                    continue;
                found = true;
                CHILD_CHECK(listener.threads[k] == linker);
                uint64_t codeLo = ~0ull, codeHi = 0, ra = 0;
                for (auto [lo, hi] : ev.code) {
                    codeLo = std::min(codeLo, lo);
                    codeHi = std::max(codeHi, hi);
                }
                for (auto [lo, hi] : ev.data)
                    if (!ra)
                        ra = firstRecordAddress(lo, hi, codeLo, codeHi);
                CHILD_CHECK(ra != 0);
                CHILD_CHECK(bool(map.findRecord(ra)));
            }
            CHILD_CHECK(found);
        }
        CHILD_CHECK(p->stackMapsComplete());
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == 0);
        auto gStub = reinterpret_cast<int64_t (*)(int64_t)>(e.address("g"));
        CHILD_CHECK(gStub(5) == (5 + 2) * 3 + 1);
        return 0;
    });
}
#endif

// objectTransform: a counting pass-through transform sees every linked object once (never the
// stub block, which is not linked); a transform that fails makes the load fail with its text.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testObjectTransform() {
    inChild([] {
        setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
        static RecordingListener listener;
        static std::mutex mu;
        static std::multiset<std::string> seen;
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.speculate = eco::jit::SpeculatePolicy::Off;
        o.engine.objectListeners.push_back(&listener);
        o.engine.objectTransform = [](std::unique_ptr<llvm::MemoryBuffer> b)
            -> llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>> {
            std::lock_guard<std::mutex> lock(mu);
            seen.insert(b->getBufferIdentifier().str());
            return std::move(b);
        };
        auto p = loadText(chainModule(), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == kChainLength);
        std::lock_guard<std::mutex> lock(mu);
        std::lock_guard<std::mutex> lock2(listener.mu);
        CHILD_CHECK(seen.count(eco::jit::kStubObjectName) == 0);
        CHILD_CHECK(seen.size() == listener.events.size() - 1);
        for (const auto &e : listener.events)
            if (e.name != eco::jit::kStubObjectName)
                CHILD_CHECK(seen.count(e.name) == 1);
        return 0;
    });
    inChild([] {
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.engine.objectTransform = [](std::unique_ptr<llvm::MemoryBuffer>)
            -> llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>> {
            return llvm::createStringError(llvm::inconvertibleErrorCode(), "injected transform error");
        };
        auto p = loadText(chainModule(), o);
        CHILD_CHECK(!p);
        const std::string text = llvm::toString(p.takeError());
        if (text.find("injected transform error") == std::string::npos) {
            std::fprintf(stderr, "the load error does not carry the transform's: %s\n", text.c_str());
            return 1;
        }
        return 0;
    });
}
#endif

/**
 * A unit cache for the cached variant: one file pair per key under `dir` (the object and its
 * facts), written as soon as the engine reports a linked miss, so the second process sees every
 * entry. The real cache (EcoRunCache) is exercised end to end by run-eco-run-tests.sh.
 */
struct FileUnitCache : eco::jit::UnitObjectCache {
    std::string dir;
    std::atomic<int> hits{0}, misses{0}, stored{0}, failed{0};

    eco::jit::UnitCacheKey key(eco::jit::CachedKind kind, llvm::StringRef head,
                               eco::jit::LowerReason why, const eco::jit::Digest &content,
                               llvm::StringRef requestLines) override {
        eco::jit::UnitCacheKey k;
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
        return k;
    }
    std::string path(const eco::jit::UnitCacheKey &k, const char *ext) const {
        std::string hex;
        char b[3];
        for (uint8_t v : k.digest) {
            std::snprintf(b, sizeof b, "%02x", v);
            hex += b;
        }
        return dir + "/" + hex + ext;
    }
    std::optional<eco::jit::CachedUnit> lookup(const eco::jit::UnitCacheKey &k) override {
        auto object = llvm::MemoryBuffer::getFile(path(k, ".o"));
        auto facts = llvm::MemoryBuffer::getFile(path(k, ".facts"));
        if (!object || !facts) {
            ++misses;
            return std::nullopt;
        }
        ++hits;
        eco::jit::CachedUnit u;
        u.object = llvm::MemoryBuffer::getMemBufferCopy((*object)->getBuffer(), k.objectName);
        u.facts = (*facts)->getBuffer().str();
        return u;
    }
    void linked(const eco::jit::UnitCacheKey &k, eco::jit::LowerReason,
                std::optional<eco::jit::CachedUnit> toStore) override {
        if (!toStore)
            return;
        std::ofstream(path(k, ".o"), std::ios::binary) << toStore->object->getBuffer().str();
        std::ofstream(path(k, ".facts"), std::ios::binary) << toStore->facts;
        ++stored;
    }
    void loadFailed(const eco::jit::UnitCacheKey &k, llvm::StringRef reason) override {
        std::fprintf(stderr, "cache entry of %s failed: %s\n", k.head.c_str(), reason.str().c_str());
        std::remove(path(k, ".o").c_str());
        std::remove(path(k, ".facts").c_str());
        ++failed;
    }
    std::vector<std::string> lastRunHeads(eco::jit::CachedKind) override { return {}; }
};

// One run of the cached variant: the chain on the cache in `dir`; writes each event's name and
// its symbol names (sorted, without addresses) to `summary`, and returns the cache's counts.
int cachedRun(const std::string &dir, const std::string &summary, int &hits, int &misses) {
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    static RecordingListener listener;
    static FileUnitCache cache;
    cache.dir = dir;
    eco::jit::LoadOptions o;
    o.optLevel = 0;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.unitCache = &cache;
    o.engine.objectListeners.push_back(&listener);
    auto p = loadText(chainModule(), o);
    if (!p) {
        std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
        return 1;
    }
    p->engine->markMainStarted();
    CHILD_CHECK(p->entry() == kChainLength);
    std::lock_guard<std::mutex> lock(listener.mu);
    std::set<std::string> names;
    std::vector<std::string> lines;
    for (const auto &e : listener.events) {
        CHILD_CHECK(names.insert(e.name).second);   // one event per object
        std::vector<std::string> syms;
        for (const auto &s : e.symbols)
            syms.push_back(s.name + (s.code ? " code" : " data"));
        std::sort(syms.begin(), syms.end());
        std::string line = e.name + ":";
        for (const auto &s : syms)
            line += " " + s;
        lines.push_back(line);
    }
    std::sort(lines.begin(), lines.end());
    std::ofstream out(summary);
    for (const auto &l : lines)
        out << l << "\n";
    out.close();
    CHILD_CHECK(cache.failed == 0);
    hits = cache.hits;
    misses = cache.misses;
    return 0;
}

// eventsPerObjectCached: the same program run twice on one cache directory. The second run loads
// every unit from the cache, and its listener sees the same objects (one event each) with the
// same symbols as the first run's, which lowered every unit.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testEventsPerObjectCached() {
    const std::string base = std::string(BUILD_DIR) + "/test/jit-object-events-cache/" +
                             (gLinker == eco::jit::JITLinkerKind::JITLink ? "jitlink" : "rtdyld");
    std::filesystem::remove_all(base);
    std::filesystem::create_directories(base + "/cache");
    const std::string counts = base + "/counts";
    for (int run = 1; run <= 2; ++run) {
        inChild([&] {
            int hits = 0, misses = 0;
            if (int rc = cachedRun(base + "/cache", base + "/run" + std::to_string(run), hits, misses))
                return rc;
            std::ofstream(counts + std::to_string(run)) << hits << " " << misses << "\n";
            return 0;
        });
    }
    auto read = [](const std::string &p) {
        std::ifstream in(p);
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    };
    int h1 = -1, m1 = -1, h2 = -1, m2 = -1;
    std::istringstream(read(counts + "1")) >> h1 >> m1;
    std::istringstream(read(counts + "2")) >> h2 >> m2;
    if (h1 != 0 || m1 < kChainLength)
        TEST_FAIL("first run: " + std::to_string(h1) + " hits, " + std::to_string(m1) + " misses");
    if (m2 != 0 || h2 != m1)
        TEST_FAIL("second run: " + std::to_string(h2) + " hits, " + std::to_string(m2) +
                  " misses (first run looked up " + std::to_string(m1) + ")");
    const std::string a = read(base + "/run1"), b = read(base + "/run2");
    if (a.empty() || a != b)
        TEST_FAIL("the cached run's events differ from the fresh run's");
    std::filesystem::remove_all(base);
}
#endif

// eventsPerObjectSpeculative: with speculation Plan, units lowered ahead of their first call are
// held until it; each unit whose functions were published (its slot holds the body) has exactly
// one event, and no event belongs to a unit that was lowered ahead and never published.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testEventsPerObjectSpeculative() {
    inChild([] {
        static RecordingListener listener;
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.jitThreads = 2;
        o.speculate = eco::jit::SpeculatePolicy::Plan;
        o.engine.objectListeners.push_back(&listener);
        std::ifstream in(std::string(REPO_ROOT) + "/test/jit/many_units_2000.mlir");
        std::stringstream ss;
        ss << in.rdbuf();
        auto p = loadText(ss.str(), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        CHILD_CHECK(p->lazy);
        eco::jit::LazyEngine &e = *p->engine;
        e.markMainStarted();
        for (int i = 0; i < 20000 && p->lazyTotals().specLowered < 200; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHILD_CHECK(p->entry() == 1667225);
        p->finishForExit();
        const eco::jit::LazyTotals t = p->lazyTotals();
        CHILD_CHECK(t.specLowered > t.specUsed);   // some unit was lowered ahead and never used
        std::lock_guard<std::mutex> lock(listener.mu);
        std::map<std::string, int> events;
        for (const auto &ev : listener.events)
            ++events[ev.name];
        for (const auto &[name, n] : events)
            CHILD_CHECK(n == 1);
        const eco::UnitPlan &plan = e.plan();
        int published = 0, unpublished = 0;
        for (uint32_t u = 0; u < plan.units.size(); ++u) {
            if (plan.units[u].members.empty())
                continue;
            const uint32_t head = plan.units[u].members[0];
            const bool isPublished = e.stubs()->slotValue(head) != e.stubs()->lazyEntryAddress(head);
            const bool hasEvent = events.count(e.request(u).moduleName) == 1;
            if (isPublished != hasEvent) {
                std::fprintf(stderr, "unit %u (%s): published %d, event %d\n", u,
                             e.request(u).moduleName.c_str(), isPublished, hasEvent);
                return 1;
            }
            ++(isPublished ? published : unpublished);
        }
        CHILD_CHECK(published >= 50);
        CHILD_CHECK(unpublished > 0);
        return 0;
    });
}
#endif

// noListeners: an engine without listeners and without a transform links and runs the program.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void testNoListeners() {
    inChild([] {
        setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        auto p = loadText(chainModule(), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == kChainLength);
        return 0;
    });
}
#endif

}  // namespace

void registerJitObjectEventsTests(Testing::TestSuite& suite) {
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("JitObjectEvents/eventsPerObject",
                                [] { onEachLinker(testEventsPerObject); }));
    suite.add(Testing::TestCase("JitObjectEvents/eventsPerObjectCached",
                                [] { onEachLinker(testEventsPerObjectCached); }));
    suite.add(Testing::TestCase("JitObjectEvents/eventsPerObjectSpeculative",
                                [] { onEachLinker(testEventsPerObjectSpeculative); }));
    suite.add(Testing::TestCase("JitObjectEvents/beforeLinkReturns",
                                [] { onEachLinker(testBeforeLinkReturns); }));
    suite.add(Testing::TestCase("JitObjectEvents/linkOnOtherThread",
                                [] { onEachLinker(testLinkOnOtherThread); }));
    suite.add(Testing::TestCase("JitObjectEvents/objectTransform",
                                [] { onEachLinker(testObjectTransform); }));
    suite.add(Testing::TestCase("JitObjectEvents/noListeners", [] {
        gLinker = eco::jit::JITLinkerKind::RuntimeDyld;   // 05's path, unchanged
        testNoListeners();
    }));
#endif
}
