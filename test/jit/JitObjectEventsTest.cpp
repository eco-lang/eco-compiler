// Tests of the two places where a host can watch or change the objects that the JIT links: the object events and the
// object transform. Tools that name code addresses are built on the events. If an object went unreported, or was
// reported too early, the result of the program would not show it.
//
// The engine compiles a program in units, which in most cases here are made to hold one function each. A unit is
// lowered to an object, normally when one of its functions is first called, and the object is linked into the code
// slab, the engine's range of memory. The program's global definitions form a further unit, the data unit. Each
// function has a stub, a fixed address that jumps through a word called its slot. The slot leads to the engine until
// the unit is published, which stores the address of the function's body there. The stubs and slots are in the stub
// block, which the engine writes itself. A `JitObjectListener` is told of the stub block and of each linked object. An
// object transform is given each object before it is linked and may replace it.
//
// The programs are `chainModule`, a chain of calls through 300 functions, `kSideUnit`, which has a function that its
// `main` does not call, and the file `many_units_2000.mlir`, 2,000 functions of which `main` calls 50. Each load runs
// in a forked child, because a process can have only one started engine at a time. `onEachLinker` runs a case with
// RuntimeDyld and, on Linux x86-64, again with JITLink. `noListeners` runs with RuntimeDyld only.
//
// What the cases check:
//
// - `eventsPerObject`: the stub block comes first, no object name comes twice, and there is one event for the data unit
//   and one for each of the 302 code units. The reported ranges and symbols are inside the slab, the symbol of `main`'s
//   body has the address that the engine finds for it, and at least one object has an initialiser array.
// - `eventsPerObjectCached`: a second run that takes its objects from a cache reports the same names and symbols.
// - `eventsPerObjectSpeculative`: when units are lowered ahead of their first call, a unit has an event if it was
//   published, and none if it was not.
// - `beforeLinkReturns`: at a unit's event no slot of the unit holds the body yet, and the stack map records that the
//   listener looks up are found.
// - `linkOnOtherThread`: the event of a unit that one thread lowered and another linked comes on the linking thread.
// - `objectTransform`: the transform is given each linked object once and the stub block never, and its error fails the
//   load.
// - `noListeners`: a program runs without listeners and without a transform.
//
// Among what is not tested: a transform that changes an object, the events of tier-1 code, a data unit of several
// objects, the addresses in the cached run, and the product's own cache, for which `FileUnitCache` stands in.
//
// No case is registered on Windows, and `test/main.cpp` leaves the suite out on macOS. `eventsPerObject`,
// `eventsPerObjectSpeculative` and `linkOnOtherThread` need an engine that lowers units on their first call, which is
// so only on Linux x86-64.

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

/// The number of functions in the chain of `chainModule`, which is also the value that its `main` returns.
constexpr int kChainLength = 300;

/// Returns the text of a program in which `main` calls `f0` with 0, and each `f<i>` calls the next and adds 1 to what
/// it returns, up to `f299`. So `main` returns `kChainLength`, and a run calls every function.
///
/// `f299` calls `id`, which returns its argument, through the pointer in the global `idp`. A call through a pointer
/// counts as one that may collect garbage, so neither `f299` nor any function that leads to it is free of collection,
/// and their calls have stack map records. `id` makes no call. `idp` also gives the data unit something to define.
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

/// A program with a function `g` that a run does not call, so that a test can link `g`'s unit itself.
///
/// `g(x)` is `h(x) * 3 + 1`, and `h(x)` is `x + 2`. `main` only copies the address of `g` from `table` to `sink`, and
/// returns 0. `h` calls `id` through a pointer, which counts as a call that may collect garbage, so the call of `h` in
/// `g` has a stack map record.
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

/// Checks `cond` in a forked child. If it is false, prints its text and the line on stderr and returns 1 from the
/// enclosing function, which must return `int`. It is a macro for the sake of that `return` and of `__LINE__`.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Runs `scenario` in a forked child, and fails the test with the child's wait status and stderr unless `scenario`
/// returns 0. Changes that `scenario` makes to variables or to the environment do not reach the test process, but files
/// that it writes do.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}
#endif

/// The linker that `loadText` asks for. It is set in the test process before a case forks, and the child inherits it.
eco::jit::JITLinkerKind gLinker = eco::jit::JITLinkerKind::RuntimeDyld;

/// Runs `test` once with RuntimeDyld and, on Linux x86-64, once with JITLink.
void onEachLinker(void (*test)()) {
    gLinker = eco::jit::JITLinkerKind::RuntimeDyld;
    test();
#if defined(__linux__) && defined(__x86_64__)
    gLinker = eco::jit::JITLinkerKind::JITLink;
    test();
#endif
}

/// Loads the program in the MLIR text `mlir` with the settings `o`, except that the linker is `gLinker` and the
/// engine's messages start with the name of this suite.
llvm::Expected<eco::jit::LinkedProgram> loadText(const std::string &mlir, eco::jit::LoadOptions o) {
    o.fatalPrefix = "JitObjectEvents: ";
    o.engine.linker = gLinker;
    return eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(mlir, "jit-object-events"), o);
}

/// Returns the return address of the first stack map record in the bytes [`lo`, `hi`), or 0 if they do not look like a
/// stack map section for the code in [`codeLo`, `codeHi`).
///
/// They do if they start with version 3, count at least one function and one record, are long enough to hold the first
/// record's address, and name a first function inside the code. The bytes must be readable. The first record is taken
/// to belong to the first function.
///
/// The section starts with a header of 16 bytes: the version, 3 reserved bytes, and the numbers of functions, of
/// constants and of records. Then come the functions (24 bytes each, the address first), the constants (8 bytes each)
/// and the records, each of which starts with an 8-byte id and the 4-byte offset of the return address in its function.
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

/// A listener that keeps a copy of each object it is told of, and the thread on which it was told.
struct RecordingListener : eco::jit::JitObjectListener {
    std::mutex mu;   ///< Guards `events` and `threads`.
    std::vector<eco::jit::JitObject> events;
    std::vector<std::thread::id> threads;   ///< `threads[k]` is the thread of `events[k]`.
    void objectLinked(const eco::jit::JitObject &o) override {
        std::lock_guard<std::mutex> lock(mu);
        events.push_back(o);
        threads.push_back(std::this_thread::get_id());
    }
};

/// Returns whether [`lo`, `hi`) is a range, possibly empty, that lies in `slab`, a [start, end) pair.
bool inside(std::pair<uint64_t, uint64_t> slab, uint64_t lo, uint64_t hi) {
    return lo >= slab.first && hi <= slab.second && lo <= hi;
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Runs the chain with a listener and checks its events.
///
/// The first is the stub block's, no name comes twice, one is the data unit's, one is each code unit's, and there are
/// no others. The number of code units is also compared with the engine's count of lowered units. The code and data
/// ranges and the symbols of all the objects, the stub block included, lie in the slab. An event gives the symbol of
/// `main`'s body with the address that `lookupAll` returns.
///
/// The call census is switched on because it adds an initialiser to the objects whose calls it counts. The check is
/// only that some object reports an initialiser array, not which ones do.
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
            // JITLink gets the data unit in numbered slices, here only one. RuntimeDyld gets it whole.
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

/// A listener that looks, at the event of each code unit, at whether the engine has done things in the right order.
///
/// It counts the functions whose slot already holds the reported body, which must not happen before the event, and the
/// stack map records that are not in the stack map yet, which must be there by then. It looks up only the first record
/// of a section. It learns the slots' addresses from the stub block's event, and skips a function whose slot it does
/// not know.
struct OrderListener : eco::jit::JitObjectListener {
    /// The stack map of the engine. It is not owned, must be set before the load, and must outlive the last event.
    Elm::StackMap *map = nullptr;
    std::map<std::string, uint64_t> slots;   ///< The slots' addresses, by symbol name (`__eco_slot.<function>`).
    /// Counts: bodies already in their slot, stack map sections in which a first record was recognised, and those of
    /// these records that the stack map did not have.
    int slotsEarly = 0, unitsWithRecords = 0, recordsMissing = 0;
    std::mutex mu;   ///< Guards the counts and `slots`.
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Runs the chain on two compile threads with an `OrderListener`, and checks that it knew the slot of each function,
/// found no body in its slot early, and missed no stack map record.
///
/// It must have recognised a record in at least `kChainLength` sections. The unit of `id` has none to recognise.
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Lowers the unit of `g` on one thread and links it on another, before `main` runs, as happens to a unit that is
/// lowered ahead of its first call.
///
/// Checks that `g`'s slot leads to the engine before and not after, that the event comes on the linking thread, and
/// that the first stack map record of the object is in the stack map. Then runs `main`, and calls `g` through its stub
/// to check its result.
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
            // The claim holds because the thread that will run the program is waiting in `join`.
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Runs the chain with a transform that records the name of each object and returns the object unchanged. Checks that
/// it was given each object that the listener was told of once, except the stub block, and nothing else.
///
/// Then loads the chain with a transform that returns an error, and checks that the load fails with the error's text.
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

/// An object cache that keeps each entry in two files, one for the object and one for its facts.
///
/// `linked` writes the files before it returns, so that a later process finds the entries of an earlier one without
/// anything having to wait for a writer. The key covers only what the engine passes to `key`, and not the build or the
/// processor, so a directory must not be used again after the program under test has been rebuilt.
struct FileUnitCache : eco::jit::UnitObjectCache {
    std::string dir;   ///< The directory of the files. It must exist, and be set before the load.
    /// Counts of what `lookup` found and did not find, of entries written, and of calls of `loadFailed`.
    std::atomic<int> hits{0}, misses{0}, stored{0}, failed{0};

    /// Mixes a hash of `kind`, `head` and `requestLines` into the first 8 bytes of `content` to make the digest.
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
    /// Returns the name of a file of the entry of `k`: the digest in hexadecimal, in `dir`, followed by `ext`.
    std::string path(const eco::jit::UnitCacheKey &k, const char *ext) const {
        std::string hex;
        char b[3];
        for (uint8_t v : k.digest) {
            std::snprintf(b, sizeof b, "%02x", v);
            hex += b;
        }
        return dir + "/" + hex + ext;
    }
    /// Does not check that the files are undamaged. An entry of which only one file can be read is a miss.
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
    /// Prints the failure on stderr and deletes the entry's files.
    void loadFailed(const eco::jit::UnitCacheKey &k, llvm::StringRef reason) override {
        std::fprintf(stderr, "cache entry of %s failed: %s\n", k.head.c_str(), reason.str().c_str());
        std::remove(path(k, ".o").c_str());
        std::remove(path(k, ".facts").c_str());
        ++failed;
    }
    std::vector<std::string> lastRunHeads(eco::jit::CachedKind) override { return {}; }
};

/// Runs the chain with a `FileUnitCache` in the directory `dir`, and returns 0, or 1 after printing what went wrong. It
/// is for a forked child, and must be called only once in a process, because the listener and the cache are static.
///
/// Checks the program's result, that no object name comes twice in the events, and that no cache entry was reported as
/// bad. Writes one line for each event to the file `summary`: the object's name and its symbols, each marked as code or
/// data, without addresses. The lines and the symbols are sorted, so the order of the events is not recorded. `hits`
/// and `misses` receive the cache's counts, and are left alone if the result is 1.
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
        CHILD_CHECK(names.insert(e.name).second);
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Runs the chain twice, in two processes, on one cache directory, and compares the events.
///
/// The first run must find nothing in the cache and miss at least `kChainLength` times. The second must hit as often as
/// the first missed, and miss nothing. Both must write the same summary (`cachedRun`).
///
/// The files are in the build directory, in a folder for each linker, which is emptied first. It is removed at the end,
/// but stays if the test fails.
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Runs the program of `many_units_2000.mlir` with speculation, in which a spare compile thread lowers units ahead of
/// their first call and the engine holds each result until that call.
///
/// Checks the program's result, that no object name comes twice in the events, and that a code unit has an event if and
/// only if it was published. A unit counts as published if the slot of its first function no longer leads to the
/// engine; its other functions are not looked at. At least 50 units must have been published, some unit must not have
/// been, and some unit must have been lowered ahead and not used.
///
/// Before it runs `main` it waits, for some 20 seconds at least if need be, until 200 units have been lowered ahead. It
/// goes on even if they have not.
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
        CHILD_CHECK(t.specLowered > t.specUsed);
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

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Runs the chain without listeners and without a transform, and checks its result.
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

// Each case but `noListeners` runs once for each linker.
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
        gLinker = eco::jit::JITLinkerKind::RuntimeDyld;   // An earlier case may have left JITLink here.
        testNoListeners();
    }));
#endif
}
