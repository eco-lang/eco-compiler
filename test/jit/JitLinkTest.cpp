// `EcoJIT` links a program's objects into the running process, by default with LLVM's JITLink on Linux x86-64. Eco
// supplies much of what surrounds the linker: the memory, the registration of unwind data, the stack maps for the
// collector, and the order in which a new object becomes known. A fault there tends to show far from the link that
// caused it, as a crash in other code, a failed stack walk or a hang. These tests check that layer directly.
//
// The fixtures:
//
// - Most cases make an engine with a stack map of its own and link small objects compiled from LLVM IR. `smallUnit(n)`
//   is the usual one: a function `u<n>` that adds `n`, with a stack map record and unwind data.
// - Cases that load a whole program use the lazy engine. A process may have only one of those at a time, so they run in
//   a forked child, which also keeps the environment variables they set out of the other tests. The program is
//   `chainModule(n)`, a chain of `n` functions that returns `n`, or in lazyDataSlices a variant of it with more
//   globals.
// - Two cases drive the memory manager alone, with link graphs made by hand (`rawGraph`).
// - `TestPlugin` is a JITLink plugin that counts graphs and can add passes or make a link fail. `Events` is a listener
//   that keeps the description of each object.
//
// What the tests establish:
//
// - linkerSelection: the two names of linkers are read, another is refused, JITLink is the default here, and an
//   explicit choice of RuntimeDyld is taken.
// - linkPluginsNeedJITLink: a plugin factory is called once, before any link, and RuntimeDyld refuses plugins.
// - ehFrameClassify: which `.eh_frame` sections can be registered as a whole.
// - ehFrameRegisterLookup and teardownDeregisters: the public libunwind finds a linked function, and does not find it
//   once the engine is destroyed.
// - oneEhRegistrationPerObject: Eco's own functions register each object's unwind data once.
// - slabMapperUnit, slabPlacement: the code of two units is packed, a data range of the first lies in the upper half of
//   the slab, the ranges of twenty units lie in the slab, an object that is too large is refused, and allocation
//   actions run once.
// - crossObjectHiddenData: a 32-bit reference to another object's hidden global works in the slab, and not over 3 GiB.
// - oneGraphPerLink: a run starts as many graphs as it links objects, and a missing definition does not start another.
// - stubCallsRelaxed, farCallThroughStub: calls to a stub, and to a unit more than 128 MiB away, arrive.
// - stackPerLink: a link succeeds on a thread with a stack of 256 KiB.
// - stackMapFromRecord: the stack map holds the sections of a whole run until the engine is destroyed.
// - publishOrder: unwind data is registered first, then the stack map section is added, then the listeners are told.
// - failedLinkLeavesNoSection, badStackMapFailsLink, failuresReturn: failed links report an error, and the last
//   of these sets a limit of 10 seconds. The first two check that no stack map section and no event is left behind.
// - unwindCrossesJit and exceptionCrossesJit: a stack walk and a C++ exception pass through two JIT frames.
// - debugPluginNoHang: a run with LLVM's plugin for debug objects ends.
// - initSectionKeepsCodeRunning, prioritisedInitArrayRefused: objects whose initialisers would be lost are refused, and
//   code linked before such a refusal still runs.
// - twoCodeGraphsRefused, managerExhaustion: the memory manager takes one graph with code at a time, and recovers from
//   an allocation that fails partway.
// - dataSlicesCrossRefs, dataSliceFailureLeavesNothing, dataSliceRefusals, lazyDataSlices: objects of data that refer
//   to each other are linked together, fail together, or are refused, and a program runs whose data is cut up like
//   that.
//
// Among what is not tested: the choice of linker by the environment variable `ECO_JIT_LINKER`; whether
// failedLinkLeavesNoSection's failed link withdraws its unwind data; the memory manager's layout `Pages`; links on
// fresh pages; and JITLink on arm64.
//
// The cases need Linux on x86-64. In a build for another platform `registerJitLinkTests` adds cases that only print
// that they are skipped, and pass. The cases share global variables, so no two may run at the same time in one process.

#include "JitTests.hpp"
#include "JitTestSupport.hpp"

#include "../ForkedChild.hpp"

#include "../../runtime/src/allocator/StackMap.hpp"
#include "../../runtime/src/jit/EcoJIT.h"
#include "../../runtime/src/jit/EcoJITLink.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/jit/EcoStubBlock.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/ExecutionEngine/JITLink/JITLink.h"
#include "llvm/ExecutionEngine/Orc/AbsoluteSymbols.h"
#include "llvm/ExecutionEngine/Orc/Debugging/ELFDebugObjectPlugin.h"
#include "llvm/ExecutionEngine/Orc/SelfExecutorProcessControl.h"
#include "llvm/ExecutionEngine/Orc/Shared/WrapperFunctionUtils.h"
#include "llvm/Object/ObjectFile.h"

#if defined(__linux__)
#include <libunwind.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/mman.h>
#endif

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <set>
#include <tuple>
#include <vector>

using JitTestSupport::compileIR;
using JitTestSupport::objectBuffer;

/// Returns `x` + 2. JIT code calls it under the name `abs_fn` or through a stub.
extern "C" int64_t ecoJitLinkTestAbs(int64_t x) { return x + 2; }

namespace {

#if defined(__linux__) && defined(__x86_64__)

/// The bounds of the code slab in which `ecoJitLinkTestWalk` counts frames: the first address, and the one past the
/// end.
uint64_t gSlabLo = 0, gSlabHi = 0;
/// The number of JIT frames that the last call of `ecoJitLinkTestWalk` found.
int gJitFramesSeen = 0;

/// Throws a `std::runtime_error` with the text "x". JIT code calls it as `host_fn`.
extern "C" int64_t ecoJitLinkTestThrow(int64_t) { throw std::runtime_error("x"); }

/// Returns `x`, after walking up the stack, at most 64 frames, with the public libunwind. `gJitFramesSeen` receives the
/// number of frames whose pc lies in [`gSlabLo`, `gSlabHi`). JIT code calls it as `host_fn`.
extern "C" int64_t ecoJitLinkTestWalk(int64_t x) {
    unw_context_t ctx;
    unw_cursor_t cursor;
    unw_getcontext(&ctx);
    unw_init_local(&cursor, &ctx);
    int jit = 0;
    for (int i = 0; i < 64 && unw_step(&cursor) > 0; ++i) {
        unw_word_t ip = 0;
        unw_get_reg(&cursor, UNW_REG_IP, &ip);
        if (ip >= gSlabLo && ip < gSlabHi)
            ++jit;
    }
    gJitFramesSeen = jit;
    return x;
}

/// Creates an engine that links with JITLink into a slab of `slabBytes` bytes. Fails the test if it cannot be made or
/// uses another linker.
///
/// The engine keeps references to `map` and `listener`, which must outlive it. `listener` may be null for none.
std::unique_ptr<eco::EcoJIT> makeEngine(Elm::StackMap &map, uint64_t slabBytes,
                                        eco::jit::JitObjectListener *listener = nullptr,
                                        std::vector<eco::jit::LinkPluginFactory> plugins = {}) {
    JitTestSupport::initNativeTarget();
    eco::EcoJITOptions o;
    o.codeSlabBytes = slabBytes;
    o.stackMap = &map;
    o.linker = eco::jit::JITLinkerKind::JITLink;
    o.linkPlugins = std::move(plugins);
    if (listener) o.objectListeners.push_back(listener);
    auto e = eco::EcoJIT::create(o);
    if (!e) TEST_FAIL("EcoJIT::create: " + llvm::toString(e.takeError()));
    if ((*e)->linker() != eco::jit::JITLinkerKind::JITLink || !(*e)->objectLinkingLayer())
        TEST_FAIL("the engine does not link with JITLink");
    return std::move(*e);
}

/// LLVM IR for an object whose function `fa` reads the hidden global `g`, which `kDataB` defines, and returns it plus
/// `abs_fn(x)`. It has a stack map record and unwind data.
const char *kUnitA = R"ir(
@g = external hidden global i64
declare i64 @abs_fn(i64)
declare void @llvm.experimental.stackmap(i64, i32, ...)
define i64 @fa(i64 %x) uwtable {
  call void (i64, i32, ...) @llvm.experimental.stackmap(i64 1, i32 0)
  %v = load i64, ptr @g
  %r = call i64 @abs_fn(i64 %x)
  %s = add i64 %v, %r
  ret i64 %s
}
)ir";

/// LLVM IR for an object that defines the hidden global `g`, 40, and a function `fb` that returns it. It has a stack
/// map record and unwind data.
const char *kDataB = R"ir(
@g = hidden global i64 40
declare void @llvm.experimental.stackmap(i64, i32, ...)
define i64 @fb() uwtable {
  call void (i64, i32, ...) @llvm.experimental.stackmap(i64 2, i32 0)
  %v = load i64, ptr @g
  ret i64 %v
}
)ir";

/// Returns LLVM IR for a function `u<n>` that returns its argument plus `n`, with a stack map record and unwind data.
std::string smallUnit(int n) {
    const std::string s = std::to_string(n);
    return "declare void @llvm.experimental.stackmap(i64, i32, ...)\n"
           "define i64 @u" + s + "(i64 %x) uwtable {\n"
           "  call void (i64, i32, ...) @llvm.experimental.stackmap(i64 " + s + ", i32 0)\n"
           "  %r = add i64 %x, " + s + "\n  ret i64 %r\n}\n";
}

/// Returns the code address of the first record in the stack map section at [lo, hi), or 0 if the bytes do not look
/// like one: too short to reach the address offset of the first record, not version 3, without functions or records, or
/// with a first function outside [codeLo, codeHi).
///
/// The section has a header of 16 bytes with the version and three counts, then 24 bytes for each function, starting
/// with its address, then 8 bytes for each constant, then the records. A record holds the offset of its address in its
/// function at byte 8. The first record is taken to belong to the first function.
uint64_t firstRecordAddress(uint64_t lo, uint64_t hi, uint64_t codeLo, uint64_t codeHi) {
    if (hi - lo < 16) return 0;
    const auto *p = reinterpret_cast<const uint8_t *>(lo);
    if (p[0] != 3) return 0;
    uint32_t nFunctions, nConstants, nRecords;
    std::memcpy(&nFunctions, p + 4, 4);
    std::memcpy(&nConstants, p + 8, 4);
    std::memcpy(&nRecords, p + 12, 4);
    const uint64_t records = 16 + 24ull * nFunctions + 8ull * nConstants;
    if (nFunctions == 0 || nRecords == 0 || records + 12 > hi - lo) return 0;
    uint64_t fn;
    std::memcpy(&fn, p + 16, 8);
    if (fn < codeLo || fn >= codeHi) return 0;
    uint32_t offset;
    std::memcpy(&offset, p + records + 8, 4);
    return fn + offset;
}

/// Returns the code address of the first stack map record of `o`, or 0 if `firstRecordAddress` finds none in its
/// data ranges.
uint64_t objectRecordAddress(const eco::jit::JitObject &o) {
    uint64_t codeLo = ~0ull, codeHi = 0;
    for (auto [lo, hi] : o.code) {
        codeLo = std::min(codeLo, lo);
        codeHi = std::max(codeHi, hi);
    }
    for (auto [lo, hi] : o.data)
        if (uint64_t ra = firstRecordAddress(lo, hi, codeLo, codeHi)) return ra;
    return 0;
}

/// A listener that keeps a copy of the description of each object, in the order they are announced.
///
/// It has no lock, so `objects` must not be read while a link can run on another thread.
struct Events : eco::jit::JitObjectListener {
    std::vector<eco::jit::JitObject> objects;
    std::function<void(const eco::jit::JitObject &)> also;   ///< Called with each object too, unless it is empty.
    void objectLinked(const eco::jit::JitObject &o) override {
        objects.push_back(o);
        if (also) also(o);
    }
};

/// A JITLink plugin that counts the graphs it sees, and on request adds passes to them or makes a link fail.
///
/// `configure` and `failGraph` must be set while no link runs.
class TestPlugin : public llvm::orc::LinkGraphLinkingLayer::Plugin {
public:
    /// Called for each graph with the passes it will go through, which it may add to. May be empty.
    std::function<void(llvm::jitlink::LinkGraph &, llvm::jitlink::PassConfiguration &)> configure;
    std::string failGraph;       ///< The name of a graph whose link fails when it is emitted; empty for none.
    std::string lastGraph;       ///< The name of the graph seen last.
    std::atomic<int> graphs{0};  ///< The number of graphs seen, those that later failed included.
    void modifyPassConfig(llvm::orc::MaterializationResponsibility &, llvm::jitlink::LinkGraph &G,
                          llvm::jitlink::PassConfiguration &config) override {
        ++graphs;
        lastGraph = G.getName();
        if (configure) configure(G, config);
    }
    llvm::Error notifyEmitted(llvm::orc::MaterializationResponsibility &) override {
        if (!failGraph.empty() && lastGraph == failGraph)
            return llvm::createStringError(llvm::inconvertibleErrorCode(), "injected emit failure");
        return llvm::Error::success();
    }
    llvm::Error notifyFailed(llvm::orc::MaterializationResponsibility &) override {
        return llvm::Error::success();
    }
    llvm::Error notifyRemovingResources(llvm::orc::JITDylib &, llvm::orc::ResourceKey) override {
        return llvm::Error::success();
    }
    void notifyTransferringResources(llvm::orc::JITDylib &, llvm::orc::ResourceKey,
                                     llvm::orc::ResourceKey) override {}
};

/// Returns a plugin factory that gives every engine the same plugin, `p`.
eco::jit::LinkPluginFactory factoryFor(std::shared_ptr<TestPlugin> p) {
    return [p](llvm::orc::LLJIT &, llvm::orc::ObjectLinkingLayer &)
               -> llvm::Expected<std::shared_ptr<llvm::orc::LinkGraphLinkingLayer::Plugin>> {
        return p;
    };
}

/// How often `testFinalizeAction` and `testDeallocAction` have run in this process.
std::atomic<int> gFinalizeActions{0}, gDeallocActions{0};
/// Called by `testFinalizeAction` each time it runs, unless it is empty.
std::function<void()> gOrderProbe;

/// Counts a finalisation in `gFinalizeActions` and calls `gOrderProbe`. JITLink's memory manager runs it as an
/// allocation action, so it has the form ORC asks for. `data` and `size` are its serialised arguments, of which it
/// has none.
llvm::orc::shared::CWrapperFunctionBuffer testFinalizeAction(const char *data, size_t size) {
    using namespace llvm::orc::shared;
    return WrapperFunction<SPSError()>::handle(data, size, []() -> llvm::Error {
               ++gFinalizeActions;
               if (gOrderProbe) gOrderProbe();
               return llvm::Error::success();
           })
        .release();
}

/// Counts a deallocation in `gDeallocActions`. It is the counterpart of `testFinalizeAction` and has the same form.
llvm::orc::shared::CWrapperFunctionBuffer testDeallocAction(const char *data, size_t size) {
    using namespace llvm::orc::shared;
    return WrapperFunction<SPSError()>::handle(data, size, []() -> llvm::Error {
               ++gDeallocActions;
               return llvm::Error::success();
           })
        .release();
}

/// Makes the graph run `testFinalizeAction` when its memory is finalised and `testDeallocAction` when it is
/// deallocated. It is meant for `TestPlugin::configure`. The engine's own plugins come first, so their finalisation
/// actions run before this one.
void addCountedActions(llvm::jitlink::LinkGraph &, llvm::jitlink::PassConfiguration &config) {
    config.PostFixupPasses.push_back([](llvm::jitlink::LinkGraph &G) -> llvm::Error {
        using namespace llvm::orc;
        using namespace llvm::orc::shared;
        G.allocActions().push_back(
            {cantFail(WrapperFunctionCall::Create<SPSArgList<>>(
                 ExecutorAddr::fromPtr(&testFinalizeAction))),
             cantFail(WrapperFunctionCall::Create<SPSArgList<>>(
                 ExecutorAddr::fromPtr(&testDeallocAction)))});
        return llvm::Error::success();
    });
}

/// Runs `body` on a new thread and returns when it has finished. If that takes more than `seconds`, prints a message
/// that names `what` and ends the whole process with status 99, in the parent as well as in a forked child.
///
/// `body` must not throw, because nothing catches an exception on that thread.
void withWatchdog(int seconds, const std::function<void()> &body, const std::string &what) {
    std::mutex mu;
    std::condition_variable cv;
    bool done = false;
    std::thread t([&] {
        body();
        std::lock_guard<std::mutex> lock(mu);
        done = true;
        cv.notify_all();
    });
    std::unique_lock<std::mutex> lock(mu);
    if (!cv.wait_for(lock, std::chrono::seconds(seconds), [&] { return done; })) {
        std::fprintf(stderr, "JitLink: %s did not return within %d s\n", what.c_str(), seconds);
        std::fflush(stderr);
        std::_Exit(99);   // a hang: no clean way to stop the thread
    }
    lock.unlock();
    t.join();
}

/// Runs `scenario` in a forked child, and fails the test with the child's stderr unless it returns 0.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

/// Checks `cond` in a scenario for `inChild`. If it is false, prints it with its line and returns 1 from the enclosing
/// function, which must return `int`.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

/// Returns an MLIR program whose `main` returns `n`, which must be at least 1: main -> f0 -> f1 -> ... -> f<n-1> ->
/// `@id`.
///
/// `main` passes 0 down the chain, and each `f` adds 1 to what comes back. The last one calls `@id`, which returns
/// its argument, through the pointer in the global `@idp`. So the data unit has a global to define, and the chain
/// contains an indirect call. With `ECO_JIT_UNIT_MAX_OPS` set to 0 each function is a unit of its own.
std::string chainModule(int n) {
    std::string m = "module {\n"
                    "  llvm.func @id(%x: i64) -> i64 {\n    llvm.return %x : i64\n  }\n"
                    "  llvm.mlir.global internal constant @idp() : !llvm.ptr {\n"
                    "    %f = llvm.mlir.addressof @id : !llvm.ptr\n"
                    "    llvm.return %f : !llvm.ptr\n  }\n";
    for (int i = 0; i < n; ++i) {
        m += "  func.func @f" + std::to_string(i) + "(%x: i64) -> i64 {\n";
        m += "    %one = arith.constant 1 : i64\n";
        if (i + 1 < n) {
            m += "    %r = \"eco.call\"(%x) {callee = @f" + std::to_string(i + 1) + "} : (i64) -> i64\n";
        } else {
            m += "    %pp = llvm.mlir.addressof @idp : !llvm.ptr\n";
            m += "    %fp = llvm.load %pp : !llvm.ptr -> !llvm.ptr\n";
            m += "    %r = llvm.call %fp(%x) : !llvm.ptr, (i64) -> i64\n";
        }
        m += "    %s = eco.int.add %r, %one : i64\n    eco.return %s : i64\n  }\n";
    }
    m += "  func.func @main() -> i64 {\n    %z = arith.constant 0 : i64\n"
         "    %r = \"eco.call\"(%z) {callee = @f0} : (i64) -> i64\n    return %r : i64\n  }\n}\n";
    return m;
}

/// Loads `chainModule(n)` with the settings `o`, except that the linker is JITLink and messages start with "JitLink: ".
llvm::Expected<eco::jit::LinkedProgram> loadChain(int n, eco::jit::LoadOptions o) {
    o.fatalPrefix = "JitLink: ";
    o.engine.linker = eco::jit::JITLinkerKind::JITLink;
    return eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(chainModule(n), "jit-link"), o);
}

//===----------------------------------------------------------------------===//

/// linkerSelection: `parseJITLinker` reads "rtdyld" and "jitlink", and refuses "x" with an exact text that names
/// `ECO_JIT_LINKER`. The default is JITLink, and `selectJITLinker` returns RuntimeDyld when it is asked for it. The
/// variable itself is not set here.
void testLinkerSelection() {
    auto r = eco::jit::parseJITLinker("rtdyld");
    TEST_ASSERT(r && *r == eco::jit::JITLinkerKind::RuntimeDyld);
    auto j = eco::jit::parseJITLinker("jitlink");
    TEST_ASSERT(j && *j == eco::jit::JITLinkerKind::JITLink);
    auto bad = eco::jit::parseJITLinker("x");
    TEST_ASSERT(!bad);
    const std::string text = llvm::toString(bad.takeError());
    if (text != "ECO_JIT_LINKER is 'x'; expected 'rtdyld' or 'jitlink'")
        TEST_FAIL("wrong text: " + text);
    TEST_ASSERT(eco::jit::defaultJITLinker() == eco::jit::JITLinkerKind::JITLink);
    auto chosen = eco::jit::selectJITLinker(eco::jit::JITLinkerKind::RuntimeDyld);
    TEST_ASSERT(chosen && *chosen == eco::jit::JITLinkerKind::RuntimeDyld);
}

/// linkPluginsNeedJITLink: a plugin factory is called once, with the engine's layer and before any graph, and its
/// plugin then sees the one graph of a link. With RuntimeDyld `EcoJIT::create` refuses plugins.
void testLinkPluginsNeedJITLink() {
    Elm::StackMap map;
    int calls = 0;
    llvm::orc::ObjectLinkingLayer *seen = nullptr;
    auto plugin = std::make_shared<TestPlugin>();
    eco::jit::LinkPluginFactory f = [&](llvm::orc::LLJIT &, llvm::orc::ObjectLinkingLayer &layer)
        -> llvm::Expected<std::shared_ptr<llvm::orc::LinkGraphLinkingLayer::Plugin>> {
        ++calls;
        seen = &layer;
        return plugin;
    };
    auto e = makeEngine(map, 16u << 20, nullptr, {f});
    TEST_ASSERT(calls == 1 && seen == e->objectLinkingLayer() && plugin->graphs == 0);
    auto o = e->linkObject(objectBuffer(compileIR(smallUnit(1)), "unit-1"), {"u1"});
    if (!o) TEST_FAIL(llvm::toString(o.takeError()));
    TEST_ASSERT(calls == 1 && plugin->graphs == 1);
    eco::EcoJITOptions ro;
    ro.stackMap = &map;
    ro.codeSlabBytes = 16u << 20;
    ro.linker = eco::jit::JITLinkerKind::RuntimeDyld;
    ro.linkPlugins.push_back(f);
    auto r = eco::EcoJIT::create(ro);
    TEST_ASSERT(!r);
    const std::string text = llvm::toString(r.takeError());
    if (text.find("linkPlugins needs the JITLink linker") == std::string::npos)
        TEST_FAIL("wrong refusal: " + text);
}

/// Returns the bytes of an `.eh_frame` section: `groups` CIEs of 16 bytes, then `fdes` FDEs of 24 bytes that refer to
/// the CIEs in turn, then a terminator if `terminate`. The records hold only zeros after their first two words.
std::vector<uint8_t> ehFrame(int groups, int fdes, bool terminate) {
    std::vector<uint8_t> b;
    auto word = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i) b.push_back((uint8_t)(v >> (8 * i)));
    };
    std::vector<size_t> cies;
    for (int g = 0; g < groups; ++g) {
        cies.push_back(b.size());
        word(12);               // CIE length
        word(0);                // CIE id
        for (int i = 0; i < 8; ++i) b.push_back(0);
    }
    for (int k = 0; k < fdes; ++k) {
        const size_t cie = cies[k % groups];
        const size_t at = b.size();
        word(20);
        word((uint32_t)(at + 4 - cie));
        for (int i = 0; i < 16; ++i) b.push_back(0);
    }
    if (terminate) word(0);
    return b;
}

/// ehFrameClassify: one CIE with three FDEs and a terminator can be registered as one section, and the FDEs are
/// counted. FDEs that alternate between two CIEs, a missing terminator, and a last FDE that runs past the end call
/// for one registration per FDE.
void testEhFrameClassify() {
    size_t n = 0;
    auto one = ehFrame(1, 3, true);
    TEST_ASSERT(eco::jit::classifyEHFrameSection(one.data(), one.size(), &n) ==
                eco::jit::EHFrameMode::Section);
    TEST_ASSERT(n == 3);
    auto two = ehFrame(2, 4, true);
    TEST_ASSERT(eco::jit::classifyEHFrameSection(two.data(), two.size(), &n) ==
                eco::jit::EHFrameMode::PerFDE);
    auto open = ehFrame(1, 3, false);
    TEST_ASSERT(eco::jit::classifyEHFrameSection(open.data(), open.size(), &n) ==
                eco::jit::EHFrameMode::PerFDE);
    auto cut = ehFrame(1, 3, true);
    TEST_ASSERT(eco::jit::classifyEHFrameSection(cut.data(), cut.size() - 10, &n) ==
                eco::jit::EHFrameMode::PerFDE);
}

/// Returns the start of the function that the public libunwind finds for `pc`, or 0 if it finds none.
uint64_t procStart(uint64_t pc) {
    unw_context_t ctx;
    unw_cursor_t cursor;
    unw_getcontext(&ctx);
    unw_init_local(&cursor, &ctx);
    unw_set_reg(&cursor, UNW_REG_IP, pc);
    unw_proc_info_t info;
    if (unw_get_proc_info(&cursor, &info) != 0) return 0;
    return info.start_ip;
}

/// ehFrameRegisterLookup and teardownDeregisters: after a link the public libunwind finds the unit's function by an
/// address inside it, and once the engine is destroyed it does not.
void testEhFrameRegisterLookup() {
    uint64_t fa = 0;
    {
        Elm::StackMap map;
        auto e = makeEngine(map, 16u << 20);
        auto o = e->linkObject(objectBuffer(compileIR(smallUnit(7)), "unit-7"), {"u7"});
        if (!o) TEST_FAIL(llvm::toString(o.takeError()));
        auto a = e->lookupAll({"u7"});
        if (!a) TEST_FAIL(llvm::toString(a.takeError()));
        fa = (*a)[0];
        if (procStart(fa + 1) != fa) TEST_FAIL("the public unwinder does not find the JIT FDE");
    }
    if (procStart(fa + 1) == fa) TEST_FAIL("the FDE is still registered after the engine is gone");
}

/// oneEhRegistrationPerObject: linking five objects with unwind data adds five to the counts of registered sections,
/// each registered as a whole.
///
/// This guards against registering an object twice. The counts cover only `registerEHFrameSection`, so a second plugin
/// that calls the unwinder in another way would not show.
void testOneEhRegistrationPerObject() {
    Elm::StackMap map;
    auto e = makeEngine(map, 16u << 20);
    const auto before = eco::jit::ehFrameRegistrationCounts();
    for (int i = 0; i < 5; ++i) {
        auto o = e->linkObject(objectBuffer(compileIR(smallUnit(10 + i)), "unit-" + std::to_string(10 + i)),
                               {"u" + std::to_string(10 + i)});
        if (!o) TEST_FAIL(llvm::toString(o.takeError()));
    }
    const auto after = eco::jit::ehFrameRegistrationCounts();
    TEST_ASSERT(after.section + after.perFDE - before.section - before.perFDE == 5);
    TEST_ASSERT(after.section - before.section == 5);
}

/// slabMapperUnit: the second of two small units has its code at most 64 bytes after the code of the first, and the
/// first data range listed for the first unit starts in the upper half of the slab. A counted allocation action runs
/// once for each unit when it is linked, and its deallocation once when the engine is destroyed.
///
/// An object with 8 MiB of data is refused by a slab of 4 MiB, with a text that names `ECO_RUN_CODE_SLAB_MB`, and code
/// linked before still runs. That refusal comes from the engine's check before the link; managerExhaustion covers the
/// memory manager's own.
void testSlabMapperUnit() {
    Elm::StackMap map;
    auto plugin = std::make_shared<TestPlugin>();
    plugin->configure = addCountedActions;
    const int f0 = gFinalizeActions, d0 = gDeallocActions;
    {
        auto e = makeEngine(map, 4u << 20, nullptr, {factoryFor(plugin)});
        auto a = e->linkObject(objectBuffer(compileIR(smallUnit(1)), "unit-1"), {"u1"});
        auto b = e->linkObject(objectBuffer(compileIR(smallUnit(2)), "unit-2"), {"u2"});
        if (!a || !b) TEST_FAIL("small units did not link");
        TEST_ASSERT(!a->code.empty() && !b->code.empty());
        const uint64_t aEnd = a->code.back().second, bStart = b->code.front().first;
        if (bStart < aEnd || bStart - aEnd > 64)
            TEST_FAIL("code is not packed: " + std::to_string(aEnd) + " then " + std::to_string(bStart));
        const auto [lo, hi] = e->codeSlabRange();
        TEST_ASSERT(!a->data.empty() && a->data.front().first > lo + (hi - lo) / 2);
        TEST_ASSERT(gFinalizeActions - f0 == 2 && gDeallocActions == d0);
        std::string big = "@big = global [1048576 x i64] zeroinitializer\n"
                          "define i64 @ubig(i64 %x) {\n"
                          "  %p = getelementptr [1048576 x i64], ptr @big, i64 0, i64 %x\n"
                          "  %v = load i64, ptr %p\n  ret i64 %v\n}\n";
        auto c = e->linkObject(objectBuffer(compileIR(big), "unit-big"), {"ubig"});
        TEST_ASSERT(!c);
        const std::string text = llvm::toString(c.takeError());
        if (text.find("JIT code slab full") == std::string::npos ||
            text.find("ECO_RUN_CODE_SLAB_MB") == std::string::npos)
            TEST_FAIL("wrong refusal: " + text);
        auto again = e->lookupAll({"u1"});
        if (!again) TEST_FAIL(llvm::toString(again.takeError()));
        TEST_ASSERT(reinterpret_cast<int64_t (*)(int64_t)>((*again)[0])(1) == 2);
    }
    TEST_ASSERT(gDeallocActions - d0 == 2);
}

/// slabPlacement: the ranges and symbols of twenty units, and the address of each one's first stack map record, lie
/// in the slab. The stack map and the engine both count twenty sections, and the listener is told of twenty objects.
void testSlabPlacement() {
    Elm::StackMap map;
    Events ev;
    auto e = makeEngine(map, 16u << 20, &ev);
    for (int i = 0; i < 20; ++i) {
        auto o = e->linkObject(objectBuffer(compileIR(smallUnit(i)), "unit-" + std::to_string(i)),
                               {"u" + std::to_string(i)});
        if (!o) TEST_FAIL(llvm::toString(o.takeError()));
    }
    const auto [lo, hi] = e->codeSlabRange();
    TEST_ASSERT(ev.objects.size() == 20);
    for (const auto &o : ev.objects) {
        for (auto [a, b] : o.code) TEST_ASSERT(a >= lo && b <= hi && a < b);
        for (auto [a, b] : o.data) TEST_ASSERT(a >= lo && b <= hi && a <= b);
        for (const auto &s : o.symbols) TEST_ASSERT(s.address >= lo && s.address + s.size <= hi);
        const uint64_t ra = objectRecordAddress(o);
        TEST_ASSERT(ra >= lo && ra < hi);
    }
    TEST_ASSERT(map.numSections() == 20 && e->stackMapSectionCount() == 20);
}

/// Returns whether the object file with the bytes `object` has a relocation of `type` against `symbol`. Fails the
/// test if it is not an object file.
bool hasRelocation(const std::string &object, const std::string &symbol, uint64_t type) {
    auto obj = llvm::object::ObjectFile::createObjectFile(llvm::MemoryBufferRef(object, "probe"));
    if (!obj) TEST_FAIL("not an object: " + llvm::toString(obj.takeError()));
    for (const llvm::object::SectionRef &sec : (*obj)->sections())
        for (const llvm::object::RelocationRef &r : sec.relocations()) {
            auto sym = r.getSymbol();
            if (sym == (*obj)->symbol_end()) continue;
            auto name = sym->getName();
            if (name && *name == symbol && r.getType() == type) return true;
            if (!name) llvm::consumeError(name.takeError());
        }
    return false;
}

/// A memory manager that places each graph `gap` bytes above the one before, so that with a `gap` well over 2 GiB a
/// 32-bit pc-relative reference cannot reach from one small graph to another.
///
/// It reserves room for four graphs when it is made and gives it back when it is destroyed; a layer that uses it must
/// be gone by then. It checks neither the reservation nor the number of graphs, and it does not run the deallocation
/// actions of a graph that was finalised.
class FarMemoryManager final : public llvm::jitlink::JITLinkMemoryManager {
public:
    /// Reserves 4 * `gap` bytes of address space. `gap` must be a multiple of the page size.
    explicit FarMemoryManager(uint64_t gap) : gap_(gap) {
        base_ = static_cast<uint8_t *>(mmap(nullptr, 4 * gap, PROT_NONE,
                                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
    }
    ~FarMemoryManager() override { munmap(base_, 4 * gap_); }
    void allocate(const llvm::jitlink::JITLinkDylib *, llvm::jitlink::LinkGraph &G,
                  OnAllocatedFunction done) override {
        llvm::jitlink::BasicLayout layout(G);
        uint8_t *p = base_ + next_++ * gap_;
        uint8_t *at = p;
        for (auto &kv : layout.segments()) {
            const uint64_t n = (kv.second.ContentSize + kv.second.ZeroFillSize + 4095) & ~4095ull;
            mprotect(at, n ? n : 4096, PROT_READ | PROT_WRITE | PROT_EXEC);
            kv.second.Addr = llvm::orc::ExecutorAddr::fromPtr(at);
            kv.second.WorkingMem = reinterpret_cast<char *>(at);
            at += n ? n : 4096;
        }
        if (auto err = layout.apply()) return done(std::move(err));
        /// A graph's memory between allocation and finalisation. The graph must outlive it. Finalising runs the
        /// graph's actions and, if they succeed, drops their deallocation counterparts. The handle it gives means
        /// nothing.
        struct Alloc : InFlightAlloc {
            llvm::jitlink::LinkGraph &g;
            /// Creates the allocation of `G`, to which it keeps a reference.
            explicit Alloc(llvm::jitlink::LinkGraph &G) : g(G) {}
            void finalize(OnFinalizedFunction f) override {
                auto d = llvm::orc::shared::runFinalizeActions(g.allocActions());
                if (!d) return f(d.takeError());
                f(FinalizedAlloc(llvm::orc::ExecutorAddr(1)));
            }
            void abandon(OnAbandonedFunction f) override { f(llvm::Error::success()); }
        };
        done(std::make_unique<Alloc>(G));
    }
    void deallocate(std::vector<FinalizedAlloc> allocs, OnDeallocatedFunction done) override {
        for (auto &a : allocs) a.release();
        done(llvm::Error::success());
    }

private:
    uint64_t gap_;
    uint8_t *base_ = nullptr;   ///< The start of the reservation, which this object owns.
    unsigned next_ = 0;         ///< The number of graphs placed so far.
};

/// crossObjectHiddenData: a unit whose object holds a 32-bit pc-relative reference to a hidden global of another object
/// links after it, runs, and reads the global. When the two objects are placed 3 GiB apart instead, the second fails to
/// link, with an error that contains "Delta32" or "out of range". So the slab's limited size is what makes the first
/// part work.
void testCrossObjectHiddenData() {
    Elm::StackMap map;
    const std::string a = compileIR(kUnitA), b = compileIR(kDataB);
    if (!hasRelocation(a, "g", llvm::ELF::R_X86_64_PC32))
        TEST_FAIL("module does not exercise cross-object PC32");
    {
        auto e = makeEngine(map, 16u << 20);
        if (auto err = e->defineAbsolute({{"abs_fn", reinterpret_cast<uint64_t>(&ecoJitLinkTestAbs)}}))
            TEST_FAIL(llvm::toString(std::move(err)));
        auto ob = e->linkObject(objectBuffer(b, "object-b"), {"fb"});
        auto oa = e->linkObject(objectBuffer(a, "object-a"), {"fa"});
        if (!ob || !oa) TEST_FAIL("the objects did not link");
        auto addrs = e->lookupAll({"fa"});
        if (!addrs) TEST_FAIL(llvm::toString(addrs.takeError()));
        TEST_ASSERT(reinterpret_cast<int64_t (*)(int64_t)>((*addrs)[0])(0) == 42);
    }
    // The negative control uses a bare JITLink session, because a code slab cannot be longer than 2 GiB.
    using namespace llvm::orc;
    auto es = std::make_unique<ExecutionSession>(cantFail(SelfExecutorProcessControl::Create()));
    std::string errors;
    es->setErrorReporter([&](llvm::Error err) { errors += llvm::toString(std::move(err)); });
    FarMemoryManager mm(3ull << 30);
    ObjectLinkingLayer layer(*es, mm);
    auto &jd = es->createBareJITDylib("far");
    cantFail(jd.define(absoluteSymbols(
        {{es->intern("abs_fn"),
          ExecutorSymbolDef(ExecutorAddr::fromPtr(&ecoJitLinkTestAbs), llvm::JITSymbolFlags::Exported)}})));
    cantFail(layer.add(jd, objectBuffer(b, "far-b")));
    cantFail(layer.add(jd, objectBuffer(a, "far-a")));
    auto r = es->lookup({&jd}, es->intern("fb"));
    if (!r) TEST_FAIL("far B did not link: " + llvm::toString(r.takeError()));
    auto ra = es->lookup(makeJITDylibSearchOrder(&jd, JITDylibLookupFlags::MatchAllSymbols),
                         es->intern("fa"));
    TEST_ASSERT(!ra);
    errors += llvm::toString(ra.takeError());
    if (errors.find("Delta32") == std::string::npos && errors.find("out of range") == std::string::npos)
        TEST_FAIL("the far link failed for another reason: " + errors);
    cantFail(es->endSession());
}

/// oneGraphPerLink: when a chain of 60 functions runs, in lazy and in eager mode, the plugin sees one graph fewer than
/// there are object events. The odd one is the stub block, which the engine writes itself. The totals are compared, not
/// the graphs of each link.
///
/// A unit linked without the object that defines its data fails with "Symbols not found" after one graph.
void testOneGraphPerLink() {
    for (bool eager : {false, true}) {
        inChild([eager] {
            setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
            static auto plugin = std::make_shared<TestPlugin>();
            static Events ev;
            eco::jit::LoadOptions o;
            o.optLevel = 0;
            o.eager = eager;
            o.speculate = eco::jit::SpeculatePolicy::Off;
            o.engine.linkPlugins.push_back(factoryFor(plugin));
            o.engine.objectListeners.push_back(&ev);
            auto p = loadChain(60, o);
            if (!p) {
                std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
                return 1;
            }
            p->engine->markMainStarted();
            CHILD_CHECK(p->entry() == 60);
            CHILD_CHECK(ev.objects.size() >= 62);
            CHILD_CHECK((size_t)plugin->graphs == ev.objects.size() - 1);   // all but the stub block
            return 0;
        });
    }
    Elm::StackMap map;
    auto plugin = std::make_shared<TestPlugin>();
    auto e = makeEngine(map, 16u << 20, nullptr, {factoryFor(plugin)});
    if (auto err = e->defineAbsolute({{"abs_fn", reinterpret_cast<uint64_t>(&ecoJitLinkTestAbs)}}))
        TEST_FAIL(llvm::toString(std::move(err)));
    auto oa = e->linkObject(objectBuffer(compileIR(kUnitA), "object-a"), {"fa"});
    TEST_ASSERT(!oa);
    const std::string text = llvm::toString(oa.takeError());
    if (text.find("Symbols not found") == std::string::npos) TEST_FAIL("wrong error: " + text);
    TEST_ASSERT(plugin->graphs == 1);
}

/// stubCallsRelaxed: a unit that calls an absolute symbol, a stub in the slab like those of the stub block, links and
/// runs. A scan of its bytes must find what looks like a call, either straight to that stub or to a byte 0xff in the
/// unit's own code, as a jump there would begin. Which of the two it is, the test prints and does not judge.
void testStubCallsRelaxed() {
    Elm::StackMap map;
    auto e = makeEngine(map, 16u << 20);
    const uint64_t target = reinterpret_cast<uint64_t>(&ecoJitLinkTestAbs);
    // The stub is `jmp *0(%rip)`, which jumps to the address stored right after it.
    eco::jit::CodeSlab &slab = e->codeSlab();
    uint8_t *tramp = slab.allocateCode(16, 16);
    TEST_ASSERT(tramp != nullptr);
    tramp[0] = 0xff; tramp[1] = 0x25;
    const int32_t zero = 0;
    std::memcpy(tramp + 2, &zero, 4);
    std::memcpy(tramp + 6, &target, 8);
    TEST_ASSERT(slab.sealCode(tramp, 16));
    if (auto err = e->defineAbsolute({{"stub_n", reinterpret_cast<uint64_t>(tramp)}}))
        TEST_FAIL(llvm::toString(std::move(err)));
    auto o = e->linkObject(objectBuffer(compileIR(R"ir(
declare i64 @stub_n(i64)
define i64 @caller(i64 %x) {
  %r = call i64 @stub_n(i64 %x)
  %s = add i64 %r, 1
  ret i64 %s
}
)ir"), "unit-caller"), {"caller"});
    if (!o) TEST_FAIL(llvm::toString(o.takeError()));
    auto c = e->lookupAll({"caller"});
    if (!c) TEST_FAIL(llvm::toString(c.takeError()));
    TEST_ASSERT(reinterpret_cast<int64_t (*)(int64_t)>((*c)[0])(1) == 4);
    // Looks at every byte 0xe8 as if it began a `call rel32`.
    bool relaxed = false, throughStub = false;
    for (auto [lo, hi] : o->code)
        for (uint64_t p = lo; p + 5 <= hi; ++p) {
            if (*reinterpret_cast<const uint8_t *>(p) != 0xe8) continue;
            int32_t rel;
            std::memcpy(&rel, reinterpret_cast<const void *>(p + 1), 4);
            const uint64_t to = p + 5 + (int64_t)rel;
            if (to == reinterpret_cast<uint64_t>(tramp)) relaxed = true;
            for (auto [a, b] : o->code)
                if (to >= a && to + 2 <= b && *reinterpret_cast<const uint8_t *>(to) == 0xff)
                    throughStub = true;
        }
    if (!relaxed && !throughStub) TEST_FAIL("the call reaches neither the stub nor a JITLink stub");
    std::fprintf(stderr, "JitLink/stubCallsRelaxed: %s\n", relaxed ? "relaxed" : "through a JITLink stub");
}

/// stackPerLink: a link on a thread with a stack of 256 KiB succeeds.
void testStackPerLink() {
    Elm::StackMap map;
    auto e = makeEngine(map, 16u << 20);
    const std::string obj = compileIR(smallUnit(3));
    std::string error;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    /// What the thread is given. The pointers refer to locals that outlive it, and none is null.
    struct Arg {
        eco::EcoJIT *e;
        const std::string *obj;
        std::string *error;
    } arg{e.get(), &obj, &error};
    pthread_t t;
    auto body = [](void *p) -> void * {
        auto *a = static_cast<Arg *>(p);
        auto o = a->e->linkObject(objectBuffer(*a->obj, "unit-3"), {"u3"});
        if (!o) *a->error = llvm::toString(o.takeError());
        return nullptr;
    };
    TEST_ASSERT(pthread_create(&t, &attr, body, &arg) == 0);
    pthread_join(t, nullptr);
    pthread_attr_destroy(&attr);
    if (!error.empty()) TEST_FAIL("the link failed: " + error);
}

/// stackMapFromRecord: after a lazy run of a chain of 40 functions, the engine's stack map holds as many sections as
/// the engine says it added, at least 40, and finds the first record of each object that has one. Once the engine is
/// destroyed the map is empty.
///
/// The call census is on, because it gives objects an initialiser. At least one object must report an `.init_array`,
/// which shows that JITLink did not drop the section although nothing refers to it.
void testStackMapFromRecord() {
    inChild([] {
        setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
        setenv("ECO_CALL_CENSUS", "1", 1);
        static Elm::StackMap map;
        static Events ev;
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.speculate = eco::jit::SpeculatePolicy::Off;
        o.engine.stackMap = &map;
        o.engine.objectListeners.push_back(&ev);
        auto p = loadChain(40, o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == 40);
        CHILD_CHECK(map.numSections() == p->engine->jit().stackMapSectionCount());
        CHILD_CHECK(map.numSections() >= 40);
        int found = 0, inits = 0;
        for (const auto &obj : ev.objects) {
            if (uint64_t ra = objectRecordAddress(obj)) {
                CHILD_CHECK(bool(map.findRecord(ra)));
                ++found;
            }
            inits += obj.initArray.second > obj.initArray.first;
        }
        CHILD_CHECK(found >= 40);
        CHILD_CHECK(inits >= 1);
        p->engine.reset();
        CHILD_CHECK(map.numSections() == 0);
        return 0;
    });
}

/// publishOrder: when a finalisation action that follows the engine's own runs, the unit's unwind data is registered
/// and its stack map section is not yet added. When the listener is told, both are done.
void testPublishOrder() {
    Elm::StackMap map;
    auto plugin = std::make_shared<TestPlugin>();
    plugin->configure = addCountedActions;
    Events ev;
    size_t sectionsInAction = 99, sectionsInEvent = 99;
    uint64_t ehInAction = 0, ehInEvent = 0;
    gOrderProbe = [&] {
        sectionsInAction = map.numSections();
        const auto c = eco::jit::ehFrameRegistrationCounts();
        ehInAction = c.section + c.perFDE;
    };
    ev.also = [&](const eco::jit::JitObject &) {
        sectionsInEvent = map.numSections();
        const auto c = eco::jit::ehFrameRegistrationCounts();
        ehInEvent = c.section + c.perFDE;
    };
    auto e = makeEngine(map, 16u << 20, &ev, {factoryFor(plugin)});
    const auto before = eco::jit::ehFrameRegistrationCounts();
    auto o = e->linkObject(objectBuffer(compileIR(smallUnit(5)), "unit-5"), {"u5"});
    gOrderProbe = nullptr;
    if (!o) TEST_FAIL(llvm::toString(o.takeError()));
    TEST_ASSERT(ehInAction == before.section + before.perFDE + 1);
    TEST_ASSERT(sectionsInAction == 0);
    TEST_ASSERT(sectionsInEvent == 1 && ehInEvent == ehInAction);
}

/// failedLinkLeavesNoSection: a plugin's error when a unit is emitted fails the link and appears in its text. The unit
/// leaves no stack map section and no event, and the same object links once the plugin no longer fails. Whether the
/// failed unit's unwind data is withdrawn is not checked.
void testFailedLinkLeavesNoSection() {
    Elm::StackMap map;
    Events ev;
    auto plugin = std::make_shared<TestPlugin>();
    auto e = makeEngine(map, 16u << 20, &ev, {factoryFor(plugin)});
    auto ok = e->linkObject(objectBuffer(compileIR(smallUnit(1)), "unit-1"), {"u1"});
    if (!ok) TEST_FAIL(llvm::toString(ok.takeError()));
    plugin->failGraph = "unit-2";
    const std::string obj = compileIR(smallUnit(2));
    auto bad = e->linkObject(objectBuffer(obj, "unit-2"), {"u2"});
    TEST_ASSERT(!bad);
    const std::string text = llvm::toString(bad.takeError());
    if (text.find("injected emit failure") == std::string::npos) TEST_FAIL("wrong error: " + text);
    TEST_ASSERT(ev.objects.size() == 1);
    TEST_ASSERT(map.numSections() == 1 && e->stackMapSectionCount() == 1);
    plugin->failGraph.clear();
    auto again = e->linkObject(objectBuffer(obj, "unit-2"), {"u2"});
    if (!again) TEST_FAIL("relinking failed: " + llvm::toString(again.takeError()));
    TEST_ASSERT(ev.objects.size() == 2 && map.numSections() == 2);
}

/// LLVM IR for an object with a `.llvm_stackmaps` section of version 2, which the stack map refuses. Its function
/// `ubad` has unwind data.
const char *kBadStackMap = R"ir(
@bad = constant [16 x i8] c"\02\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00", section ".llvm_stackmaps", align 8
@llvm.used = appending global [1 x ptr] [ptr @bad], section "llvm.metadata"
define i64 @ubad(i64 %x) uwtable {
  ret i64 %x
}
)ir";

/// badStackMapFailsLink: an object whose stack map section is refused fails to link, with a text that says so. It
/// leaves no section and no event, and its unwind data is deregistered.
void testBadStackMapFailsLink() {
    Elm::StackMap map;
    Events ev;
    auto e = makeEngine(map, 16u << 20, &ev);
    const auto before = eco::jit::ehFrameRegistrationCounts();
    auto o = e->linkObject(objectBuffer(compileIR(kBadStackMap), "unit-bad"), {"ubad"});
    TEST_ASSERT(!o);
    const std::string text = llvm::toString(o.takeError());
    if (text.find("stack map section was refused") == std::string::npos)
        TEST_FAIL("wrong error: " + text);
    TEST_ASSERT(ev.objects.empty() && map.numSections() == 0);
    const auto after = eco::jit::ehFrameRegistrationCounts();
    TEST_ASSERT(after.deregistered == before.deregistered + 1);
}

/// failuresReturn: a link with a missing symbol, one that finds the slab full, and one with a bad stack map each give
/// an error, and each part ends within 10 seconds. The first error must contain "Symbols not found" and the second
/// `ECO_RUN_CODE_SLAB_MB`; of the third only its presence is checked.
///
/// A part that takes longer ends the whole test process, not only this case.
void testFailuresReturn() {
    Elm::StackMap map;
    auto e = makeEngine(map, 1u << 20);
    std::string missing, full, bad;
    withWatchdog(10, [&] {
        auto o = e->linkObject(objectBuffer(compileIR(R"ir(
declare i64 @eco_jit_link_missing(i64)
define i64 @um(i64 %x) {
  %r = call i64 @eco_jit_link_missing(i64 %x)
  ret i64 %r
}
)ir"), "unit-missing"), {"um"});
        if (!o) missing = llvm::toString(o.takeError());
    }, "a missing symbol");
    withWatchdog(10, [&] {
        for (int i = 0; i < 200 && full.empty(); ++i) {
            const std::string n = std::to_string(i);
            auto o = e->linkObject(objectBuffer(compileIR("@d" + n + " = global [8192 x i64] zeroinitializer\n"
                                                          "define ptr @c" + n + "() {\n  ret ptr @d" + n + "\n}\n"),
                                                "unit-c" + n), {"c" + n});
            if (!o) full = llvm::toString(o.takeError());
        }
    }, "a full slab");
    Elm::StackMap map2;
    auto e2 = makeEngine(map2, 16u << 20);
    withWatchdog(10, [&] {
        auto o = e2->linkObject(objectBuffer(compileIR(kBadStackMap), "unit-bad"), {"ubad"});
        if (!o) bad = llvm::toString(o.takeError());
    }, "a bad stack map");
    if (missing.find("Symbols not found") == std::string::npos) TEST_FAIL("missing: " + missing);
    if (full.find("ECO_RUN_CODE_SLAB_MB") == std::string::npos) TEST_FAIL("full: " + full);
    if (bad.empty()) TEST_FAIL("the bad stack map linked");
}

/// LLVM IR for `outer`, which calls `inner`, which calls `host_fn`. Each of the two adds 1 to the result. Both have
/// unwind data and keep a frame pointer.
const char *kOuterInner = R"ir(
declare i64 @host_fn(i64)
define i64 @inner(i64 %x) uwtable "frame-pointer"="all" {
  %r = call i64 @host_fn(i64 %x)
  %s = add i64 %r, 1
  ret i64 %s
}
define i64 @outer(i64 %x) uwtable "frame-pointer"="all" {
  %r = call i64 @inner(i64 %x)
  %s = add i64 %r, 1
  ret i64 %s
}
)ir";

/// unwindCrossesJit and exceptionCrossesJit: a host function called from JIT code through `outer` and `inner` walks
/// the stack with the public libunwind and finds exactly two frames in the slab. In a second engine the host function
/// throws, and the exception reaches this test through both frames.
void testUnwindAndExceptionCrossJit() {
    for (bool exception : {false, true}) {
        Elm::StackMap map;
        auto e = makeEngine(map, 16u << 20);
        auto host = exception ? &ecoJitLinkTestThrow : &ecoJitLinkTestWalk;
        if (auto err = e->defineAbsolute({{"host_fn", reinterpret_cast<uint64_t>(host)}}))
            TEST_FAIL(llvm::toString(std::move(err)));
        auto o = e->linkObject(objectBuffer(compileIR(kOuterInner), "unit-oi"), {"outer", "inner"});
        if (!o) TEST_FAIL(llvm::toString(o.takeError()));
        auto a = e->lookupAll({"outer"});
        if (!a) TEST_FAIL(llvm::toString(a.takeError()));
        auto outer = reinterpret_cast<int64_t (*)(int64_t)>((*a)[0]);
        std::tie(gSlabLo, gSlabHi) = e->codeSlabRange();
        if (!exception) {
            gJitFramesSeen = 0;
            TEST_ASSERT(outer(5) == 7);
            if (gJitFramesSeen != 2)
                TEST_FAIL("the walk saw " + std::to_string(gJitFramesSeen) + " JIT frames, not 2");
        } else {
            bool caught = false;
            try {
                (void)outer(5);
            } catch (const std::runtime_error &err) {
                caught = std::string(err.what()) == "x";
            }
            if (!caught) TEST_FAIL("the exception did not cross the JIT frames");
        }
    }
}

/// debugPluginNoHang: with LLVM's `ELFDebugObjectPlugin`, a lazy run of a chain of 20 functions ends within 30
/// seconds and returns 20.
///
/// For each graph that plugin makes a debug object with an allocation of its own. The test guards against a link that
/// waits for ever for such an allocation. The slab's memory manager completes each step before it returns.
void testDebugPluginNoHang() {
    inChild([] {
        setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.speculate = eco::jit::SpeculatePolicy::Off;
        o.engine.linkPlugins.push_back(
            [](llvm::orc::LLJIT &j, llvm::orc::ObjectLinkingLayer &)
                -> llvm::Expected<std::shared_ptr<llvm::orc::LinkGraphLinkingLayer::Plugin>> {
                llvm::Error err = llvm::Error::success();
                auto p = std::make_shared<llvm::orc::ELFDebugObjectPlugin>(j.getExecutionSession(),
                                                                          false, err);
                if (err) return std::move(err);
                return p;
            });
        int result = -1;
        withWatchdog(30, [&] {
            auto p = loadChain(20, o);
            if (!p) {
                std::fprintf(stderr, "load (no hang): %s\n", llvm::toString(p.takeError()).c_str());
                result = -2;
                return;
            }
            p->engine->markMainStarted();
            result = (int)p->entry();
        }, "a run with the debug object plugin");
        std::fprintf(stderr, "JitLink/debugPluginNoHang: result %d\n", result);
        CHILD_CHECK(result == 20);   // -2 if the load failed
        return 0;
    });
}

/// farCallThroughStub: a unit calls another that lies more than 128 MiB below it in the slab, and gets its result.
///
/// 128 MiB is the reach of a direct call on arm64, where such a call needs a stub. On x86-64, the only processor this
/// is built for, a call reaches any place in the slab, and the test does not look for a stub.
void testFarCallThroughStub() {
    Elm::StackMap map;
    auto e = makeEngine(map, 512u << 20);
    auto callee = e->linkObject(objectBuffer(compileIR(R"ir(
define i64 @far_callee(i64 %x) {
  %r = add i64 %x, 10
  ret i64 %r
}
)ir"), "unit-callee"), {"far_callee"});
    if (!callee) TEST_FAIL(llvm::toString(callee.takeError()));
    // 130 MiB of code space, never written, to keep the two units apart. It must be sealed at once: its first page also
    // holds the end of the callee, which cannot run while that page is writable.
    uint8_t *filler = e->codeSlab().allocateCode(130u << 20, 16);
    TEST_ASSERT(filler != nullptr && e->codeSlab().sealCode(filler, 130u << 20));
    auto caller = e->linkObject(objectBuffer(compileIR(R"ir(
declare i64 @far_callee(i64)
define i64 @far_caller(i64 %x) {
  %r = call i64 @far_callee(i64 %x)
  ret i64 %r
}
)ir"), "unit-caller"), {"far_caller"});
    if (!caller) TEST_FAIL(llvm::toString(caller.takeError()));
    auto a = e->lookupAll({"far_caller", "far_callee"});
    if (!a) TEST_FAIL(llvm::toString(a.takeError()));
    TEST_ASSERT((*a)[0] - (*a)[1] > (128u << 20));
    TEST_ASSERT(reinterpret_cast<int64_t (*)(int64_t)>((*a)[0])(1) == 11);
}

//===----------------------------------------------------------------------===//
// Refused initialisers, the memory manager alone, and data slices
//===----------------------------------------------------------------------===//

/// initSectionKeepsCodeRunning: an object with a `.ctors` or `.preinit_array` section is refused with a text that
/// names the section, and a unit linked before it still runs. That unit's code ends inside a page, which the refused
/// link would have shared: a refusal that left the page writable would make the unit crash. Hence the forked child.
void testInitSectionKeepsCodeRunning() {
    inChild([] {
        Elm::StackMap map;
        auto e = makeEngine(map, 4u << 20);
        auto a = e->linkObject(objectBuffer(compileIR(smallUnit(3)), "unit-a"), {"u3"});
        CHILD_CHECK(bool(a));
        const uint64_t page = 4096;
        CHILD_CHECK(a->code.back().second % page != 0);
        for (const char *section : {".ctors", ".preinit_array"}) {
            const std::string ir = std::string("@c = global i64 1, section \"") + section + "\"\n" +
                                   "define i64 @withinit(i64 %x) {\n  ret i64 %x\n}\n";
            auto b = e->linkObject(objectBuffer(compileIR(ir), "unit-init"), {"withinit"});
            CHILD_CHECK(!b);
            const std::string text = llvm::toString(b.takeError());
            CHILD_CHECK(text.find(std::string("does not run initialisers in ") + section) !=
                        std::string::npos);
            auto f = e->lookupAll({"u3"});
            CHILD_CHECK(bool(f));
            CHILD_CHECK(reinterpret_cast<int64_t (*)(int64_t)>((*f)[0])(1) == 4);
        }
        return 0;
    });
}

/// prioritisedInitArrayRefused: an object with a section `.init_array.100`, the form that holds initialisers with a
/// priority, is refused with a text that names the kind of section. The engine would not report such a section, so its
/// initialisers would never run and nobody would be told.
void testPrioritisedInitArrayRefused() {
    Elm::StackMap map;
    auto e = makeEngine(map, 4u << 20);
    auto b = e->linkObject(objectBuffer(compileIR(R"ir(
@ran = global i64 0
define void @ctor() {
  store i64 1, ptr @ran
  ret void
}
@ctorp = global ptr @ctor, section ".init_array.100"
define i64 @ranp() {
  %v = load i64, ptr @ran
  ret i64 %v
}
)ir"), "unit-prio"), {"ranp"});
    if (b) TEST_FAIL("an object with a prioritised constructor linked");
    const std::string text = llvm::toString(b.takeError());
    if (text.find("does not run initialisers in .init_array.") == std::string::npos)
        TEST_FAIL("wrong refusal: " + text);
}

/// Builds a link graph by hand, with a block of `code` bytes in `.text`: a function that returns its argument plus 2,
/// and after it bytes 0xcc. `code` must be at least 5.
///
/// If `data` is not 0, the graph also has a block of `data` zero bytes that is writable. Its lifetime is `Finalize`,
/// which makes `BasicLayout` place it after the code. `bytes` receives the contents of `.text`. The graph refers to
/// them, so `bytes` must stay unchanged as long as the graph is used.
std::unique_ptr<llvm::jitlink::LinkGraph> rawGraph(const std::string &name, size_t code,
                                                   uint64_t data, std::vector<char> &bytes) {
    using namespace llvm;   // MemProt's bitwise operators
    using namespace llvm::jitlink;
    auto g = std::make_unique<LinkGraph>(name, std::make_shared<llvm::orc::SymbolStringPool>(),
                                         llvm::Triple("x86_64-unknown-linux-gnu"), 8,
                                         llvm::SubtargetFeatures(), getGenericEdgeKindName);
    bytes.assign(code, static_cast<char>(0xcc));
    const unsigned char fn[] = {0x48, 0x8d, 0x47, 0x02, 0xc3};   // lea 2(%rdi), %rax; ret
    std::memcpy(bytes.data(), fn, sizeof fn);
    Section &text = g->createSection(".text", llvm::orc::MemProt::Read | llvm::orc::MemProt::Exec);
    g->createContentBlock(text, llvm::ArrayRef<char>(bytes.data(), bytes.size()),
                          llvm::orc::ExecutorAddr(), 16, 0);
    if (data > 0) {
        Section &d = g->createSection(".bigdata", llvm::orc::MemProt::Read | llvm::orc::MemProt::Write);
        d.setMemLifetime(llvm::orc::MemLifetime::Finalize);
        g->createZeroFillBlock(d, data, llvm::orc::ExecutorAddr(), 16, 0);
    }
    return g;
}

/// Returns the address of the first block of `g`'s `.text`, which is final once `g` has been allocated. Fails the
/// test if there is none.
uint64_t textAddress(llvm::jitlink::LinkGraph &g) {
    for (llvm::jitlink::Section &sec : g.sections())
        if (sec.getName() == ".text")
            for (llvm::jitlink::Block *b : sec.blocks()) return b->getAddress().getValue();
    TEST_FAIL("no .text block");
    return 0;
}

/// twoCodeGraphsRefused: the memory manager refuses a graph with code while another is allocated and not finalised. It
/// accepts one again after the first is finalised, and after another is abandoned. The first graph's code then runs.
void testTwoCodeGraphsRefused() {
    auto slab = eco::jit::CodeSlab::create(4u << 20);
    if (!slab) TEST_FAIL(llvm::toString(slab.takeError()));
    auto mm = eco::jit::makeSlabJITLinkMemoryManager(**slab, eco::jit::SlabLayout::Packed, nullptr);
    std::vector<char> b1, b2, b3;
    auto g1 = rawGraph("g1", 64, 0, b1), g2 = rawGraph("g2", 64, 0, b2), g3 = rawGraph("g3", 64, 0, b3);
    auto a1 = mm->allocate(nullptr, *g1);
    if (!a1) TEST_FAIL("first allocation: " + llvm::toString(a1.takeError()));
    auto a2 = mm->allocate(nullptr, *g2);
    if (a2) TEST_FAIL("a second graph with code was allocated while one is in flight");
    const std::string text = llvm::toString(a2.takeError());
    if (text.find("two graphs with code in flight") == std::string::npos)
        TEST_FAIL("wrong refusal: " + text);
    auto f1 = (*a1)->finalize();
    if (!f1) TEST_FAIL("finalize: " + llvm::toString(f1.takeError()));
    // Finalised: the next graph is accepted; abandoned, the one after it too.
    auto a3 = mm->allocate(nullptr, *g2);
    if (!a3) TEST_FAIL("after finalize: " + llvm::toString(a3.takeError()));
    bool abandoned = false;
    (*a3)->abandon([&](llvm::Error err) { abandoned = !err; llvm::consumeError(std::move(err)); });
    TEST_ASSERT(abandoned);
    auto a4 = mm->allocate(nullptr, *g3);
    if (!a4) TEST_FAIL("after abandon: " + llvm::toString(a4.takeError()));
    auto f4 = (*a4)->finalize();
    if (!f4) TEST_FAIL("finalize: " + llvm::toString(f4.takeError()));
    const uint64_t fn = textAddress(*g1);
    TEST_ASSERT(reinterpret_cast<int64_t (*)(int64_t)>(fn)(5) == 7);
    if (llvm::Error err = mm->deallocate(std::move(*f1))) TEST_FAIL(llvm::toString(std::move(err)));
    if (llvm::Error err = mm->deallocate(std::move(*f4))) TEST_FAIL(llvm::toString(std::move(err)));
}

/// managerExhaustion: the memory manager fails a graph whose code fits in the slab and whose data does not, with a text
/// that names `ECO_RUN_CODE_SLAB_MB`. The code it had already placed is filled with bytes 0xcc and is readable. Code
/// finalised before still runs, and the next graph with code is accepted and runs.
///
/// `EcoJIT` checks the room before a link, so this path is reached here by calling the memory manager directly.
void testManagerExhaustion() {
    auto slab = eco::jit::CodeSlab::create(1u << 20);
    if (!slab) TEST_FAIL(llvm::toString(slab.takeError()));
    auto mm = eco::jit::makeSlabJITLinkMemoryManager(**slab, eco::jit::SlabLayout::Packed, nullptr);
    std::vector<char> b1, b2, b3;
    auto g1 = rawGraph("first", 64, 0, b1);
    auto a1 = mm->allocate(nullptr, *g1);
    if (!a1) TEST_FAIL(llvm::toString(a1.takeError()));
    auto f1 = (*a1)->finalize();
    if (!f1) TEST_FAIL(llvm::toString(f1.takeError()));
    const uint64_t first = textAddress(*g1);
    const uint64_t usedBefore = (*slab)->usedBytes();
    auto g2 = rawGraph("too-big", 256, 2u << 20, b2);
    auto a2 = mm->allocate(nullptr, *g2);
    if (a2) TEST_FAIL("a graph larger than the slab was allocated");
    const std::string text = llvm::toString(a2.takeError());
    if (text.find("JIT code slab full") == std::string::npos ||
        text.find("ECO_RUN_CODE_SLAB_MB") == std::string::npos)
        TEST_FAIL("wrong error: " + text);
    // The failed graph's code was placed right after the 64 bytes of the first graph's.
    TEST_ASSERT((*slab)->usedBytes() > usedBefore);
    const auto *placed = reinterpret_cast<const uint8_t *>(first + 64);
    for (int i = 0; i < 256; ++i)
        if (placed[i] != 0xcc) TEST_FAIL("the failed graph's code is not filled with traps");
    TEST_ASSERT(reinterpret_cast<int64_t (*)(int64_t)>(first)(1) == 3);
    auto g3 = rawGraph("after", 64, 0, b3);
    auto a3 = mm->allocate(nullptr, *g3);
    if (!a3) TEST_FAIL("after a failed allocation: " + llvm::toString(a3.takeError()));
    auto f3 = (*a3)->finalize();
    if (!f3) TEST_FAIL(llvm::toString(f3.takeError()));
    TEST_ASSERT(reinterpret_cast<int64_t (*)(int64_t)>(textAddress(*g3))(1) == 3);
    if (llvm::Error err = mm->deallocate(std::move(*f1))) TEST_FAIL(llvm::toString(std::move(err)));
    if (llvm::Error err = mm->deallocate(std::move(*f3))) TEST_FAIL(llvm::toString(std::move(err)));
}

/// LLVM IR for two objects of data that refer to each other. `kSliceA` defines `a`, which holds the address of `b`.
/// `kSliceB` defines `b`, which is 7, and `c`, which holds the address of `a`.
const char *kSliceA = "@b = external global i64\n@a = global ptr @b\n";
const char *kSliceB = "@a = external global ptr\n@b = global i64 7\n@c = global ptr @a\n";

/// Returns the address of the symbol `name` in `o`, or 0 if it has none.
uint64_t symbolOf(const eco::jit::JitObject &o, const std::string &name) {
    for (const auto &s : o.symbols)
        if (s.name == name) return s.address;
    return 0;
}

/// dataSlicesCrossRefs: `linkDataObjects` links two objects that refer to each other, given in either order. It
/// returns them and tells the listener of them in the order given, the globals hold the right addresses and values,
/// and no stack map section is added.
void testDataSlicesCrossRefs() {
    Elm::StackMap map;
    Events ev;
    auto e = makeEngine(map, 4u << 20, &ev);
    for (bool reversed : {false, true}) {
        const std::string sa = std::string(kSliceA), sb = std::string(kSliceB);
        const std::string na = reversed ? "slice-a2" : "slice-a", nb = reversed ? "slice-b2" : "slice-b";
        std::vector<std::unique_ptr<llvm::MemoryBuffer>> objs;
        // Renamed globals in the second round, so both rounds can be linked into one engine.
        auto rn = [&](std::string t) {
            if (!reversed) return t;
            for (const char *n : {"@a", "@b", "@c"}) {
                size_t p = 0;
                while ((p = t.find(n, p)) != std::string::npos) { t.insert(p + 2, "2"); p += 3; }
            }
            return t;
        };
        if (!reversed) {
            objs.push_back(objectBuffer(compileIR(rn(sa)), na));
            objs.push_back(objectBuffer(compileIR(rn(sb)), nb));
        } else {
            objs.push_back(objectBuffer(compileIR(rn(sb)), nb));
            objs.push_back(objectBuffer(compileIR(rn(sa)), na));
        }
        const size_t before = ev.objects.size();
        auto out = e->linkDataObjects(std::move(objs));
        if (!out) TEST_FAIL(llvm::toString(out.takeError()));
        TEST_ASSERT(out->size() == 2);
        const std::string first = reversed ? nb : na, second = reversed ? na : nb;
        TEST_ASSERT((*out)[0].name == first && (*out)[1].name == second);
        TEST_ASSERT(ev.objects.size() == before + 2);
        TEST_ASSERT(ev.objects[before].name == first && ev.objects[before + 1].name == second);
        const eco::jit::JitObject &oa = (*out)[reversed ? 1 : 0], &ob = (*out)[reversed ? 0 : 1];
        const std::string sfx = reversed ? "2" : "";
        const uint64_t a = symbolOf(oa, "a" + sfx), b = symbolOf(ob, "b" + sfx), c = symbolOf(ob, "c" + sfx);
        TEST_ASSERT(a && b && c);
        TEST_ASSERT(*reinterpret_cast<uint64_t *>(a) == b);
        TEST_ASSERT(*reinterpret_cast<uint64_t *>(c) == a);
        TEST_ASSERT(*reinterpret_cast<int64_t *>(b) == 7);
    }
    TEST_ASSERT(map.numSections() == 0);
}

/// dataSliceFailureLeavesNothing: if one of two objects refers to a missing global, the link fails, there is no
/// event, and the global of the other object is not defined. That object then links together with the one it needs.
void testDataSliceFailureLeavesNothing() {
    Elm::StackMap map;
    Events ev;
    auto e = makeEngine(map, 4u << 20, &ev);
    std::vector<std::unique_ptr<llvm::MemoryBuffer>> bad;
    bad.push_back(objectBuffer(compileIR(kSliceA), "slice-a"));
    bad.push_back(objectBuffer(compileIR("@missing = external global i64\n@x = global ptr @missing\n"),
                               "slice-x"));
    auto r = e->linkDataObjects(std::move(bad));
    if (r) TEST_FAIL("slices with a missing global linked");
    llvm::consumeError(r.takeError());
    TEST_ASSERT(ev.objects.empty());
    auto gone = e->lookupAll({"a"});
    if (gone) TEST_FAIL("a slice of the failed link is still defined");
    llvm::consumeError(gone.takeError());
    std::vector<std::unique_ptr<llvm::MemoryBuffer>> good;
    good.push_back(objectBuffer(compileIR(kSliceA), "slice-a"));
    good.push_back(objectBuffer(compileIR(kSliceB), "slice-b"));
    auto ok = e->linkDataObjects(std::move(good));
    if (!ok) TEST_FAIL("the good slices did not link after a failure: " + llvm::toString(ok.takeError()));
    TEST_ASSERT(ev.objects.size() == 2);
}

/// dataSliceRefusals: `linkDataObjects` refuses an object with code and one with a stack map section, with a text
/// that names the object, and leaves no event and no section. An object that defines no global is left out of the
/// result, and the others are linked.
void testDataSliceRefusals() {
    Elm::StackMap map;
    Events ev;
    auto e = makeEngine(map, 4u << 20, &ev);
    {
        std::vector<std::unique_ptr<llvm::MemoryBuffer>> objs;
        objs.push_back(objectBuffer(compileIR(kSliceA), "slice-a"));
        objs.push_back(objectBuffer(compileIR("define i64 @f(i64 %x) {\n  ret i64 %x\n}\n"), "slice-code"));
        auto r = e->linkDataObjects(std::move(objs));
        if (r) TEST_FAIL("a slice with code linked");
        const std::string text = llvm::toString(r.takeError());
        if (text.find("slice-code: a data object holds code") == std::string::npos)
            TEST_FAIL("wrong refusal: " + text);
    }
    {
        std::vector<std::unique_ptr<llvm::MemoryBuffer>> objs;
        objs.push_back(objectBuffer(compileIR(kSliceB), "slice-b"));
        objs.push_back(objectBuffer(compileIR("@a = global ptr null\n"
                                              "@sm = global [16 x i8] zeroinitializer, section \".llvm_stackmaps\"\n"),
                                    "slice-sm"));
        auto r = e->linkDataObjects(std::move(objs));
        if (r) TEST_FAIL("a slice with a stack map section linked");
        const std::string text = llvm::toString(r.takeError());
        if (text.find("slice-sm: a data object holds a stack map section") == std::string::npos)
            TEST_FAIL("wrong refusal: " + text);
    }
    TEST_ASSERT(ev.objects.empty() && map.numSections() == 0);
    {
        std::vector<std::unique_ptr<llvm::MemoryBuffer>> objs;
        objs.push_back(objectBuffer(compileIR(kSliceA), "slice-a"));
        objs.push_back(objectBuffer(compileIR("@ext = external global i64\n"), "slice-empty"));
        objs.push_back(objectBuffer(compileIR(kSliceB), "slice-b"));
        auto r = e->linkDataObjects(std::move(objs));
        if (!r) TEST_FAIL("an empty slice failed the link: " + llvm::toString(r.takeError()));
        TEST_ASSERT(r->size() == 2 && (*r)[0].name == "slice-a" && (*r)[1].name == "slice-b");
        TEST_ASSERT(ev.objects.size() == 2);
    }
}

/// Returns the names of three globals, `idp` first, that fall into three different data slices when three globals are
/// cut up with at most one to a slice on average.
///
/// That gives four slices, and a hash of its name decides which one a global goes to. So the other two names, of the
/// form `idp<k>`, are found by trying numbers from 2 up.
std::vector<std::string> slicedChainGlobals() {
    const unsigned slices = eco::dataSliceCount(3, 1);
    std::vector<std::string> names{"idp"};
    std::set<unsigned> used{eco::dataSliceOf("idp", slices)};
    for (int k = 2; names.size() < 3; ++k) {
        const std::string n = "idp" + std::to_string(k);
        if (used.insert(eco::dataSliceOf(n, slices)).second)
            names.push_back(n);
    }
    return names;
}

/// Returns `chainModule(n)` changed so that its last function reaches `@id` through three globals, each in a data
/// slice of its own. With the names g of `slicedChainGlobals`, g[2] holds the address of g[1], which holds that of
/// g[0], `@idp`, which holds that of `@id`.
std::string slicedChainModule(int n) {
    std::string m = chainModule(n);
    const std::vector<std::string> g = slicedChainGlobals();
    const std::string decl = "  llvm.mlir.global internal constant @idp() : !llvm.ptr {\n"
                             "    %f = llvm.mlir.addressof @id : !llvm.ptr\n"
                             "    llvm.return %f : !llvm.ptr\n  }\n";
    std::string more = decl;
    for (int k = 1; k <= 2; ++k)
        more += "  llvm.mlir.global internal constant @" + g[k] + "() : !llvm.ptr {\n"
                "    %f = llvm.mlir.addressof @" + g[k - 1] + " : !llvm.ptr\n    llvm.return %f : !llvm.ptr\n  }\n";
    m.replace(m.find(decl), decl.size(), more);
    const std::string load = "    %pp = llvm.mlir.addressof @idp : !llvm.ptr\n";
    m.replace(m.find(load), load.size(),
              "    %p3 = llvm.mlir.addressof @" + g[2] + " : !llvm.ptr\n"
              "    %p2 = llvm.load %p3 : !llvm.ptr -> !llvm.ptr\n"
              "    %pp = llvm.load %p2 : !llvm.ptr -> !llvm.ptr\n");
    return m;
}

/// lazyDataSlices: with `LoadOptions::dataSliceGlobals` set to 1, a lazy run of `slicedChainModule(30)` returns 30,
/// so its last function reached `@id` across the slices. At least three objects of the data unit are announced. The
/// unit log's `.objects.csv` has one row for each of them, with a hash of 16 characters that no other of the rows
/// has.
///
/// With RuntimeDyld, `objectLoweringOptionsFor` refuses the option with an exact text. No load is tried.
void testLazyDataSlices() {
    inChild([] {
        setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
        const std::string prefix = "/tmp/eco-jitlink-slices-" + std::to_string(getpid());
        setenv("ECO_RUN_UNIT_LOG", prefix.c_str(), 1);
        static Events ev;
        eco::jit::LoadOptions o;
        o.optLevel = 0;
        o.speculate = eco::jit::SpeculatePolicy::Off;
        o.dataSliceGlobals = 1;
        o.fatalPrefix = "JitLink: ";
        o.engine.linker = eco::jit::JITLinkerKind::JITLink;
        o.engine.objectListeners.push_back(&ev);
        auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(slicedChainModule(30), "sliced"), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == 30);
        int slices = 0;
        for (const auto &x : ev.objects)
            slices += x.name.rfind("eco-data.", 0) == 0;
        std::fprintf(stderr, "lazyDataSlices: %d slices\n", slices);
        CHILD_CHECK(slices >= 3);   // @idp and the two others, each in a slice of its own
        p->finishForExit();
        std::FILE *f = std::fopen((prefix + ".objects.csv").c_str(), "r");
        CHILD_CHECK(f != nullptr);
        char line[1024];
        std::set<std::string> hashes;
        int rows = 0;
        while (std::fgets(line, sizeof line, f)) {
            std::string l(line);
            if (l.rfind("data,", 0) != 0) continue;
            ++rows;
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
            const std::string sha = l.substr(l.rfind(',') + 1);
            CHILD_CHECK(sha.size() == 16);   // objectHash: 16 hex digits
            hashes.insert(sha);
        }
        std::fclose(f);
        CHILD_CHECK(rows == slices && (int)hashes.size() == slices);
        for (const char *ext : {".functions.csv", ".plan.csv", ".events.csv", ".code.csv", ".objects.csv"})
            std::remove((prefix + ext).c_str());
        return 0;
    });
    eco::jit::LoadOptions r;
    r.dataSliceGlobals = 1;
    r.engine.linker = eco::jit::JITLinkerKind::RuntimeDyld;
    auto bad = eco::jit::objectLoweringOptionsFor(r);
    if (bad) TEST_FAIL("dataSliceGlobals was accepted under RuntimeDyld");
    const std::string text = llvm::toString(bad.takeError());
    if (text != "LoadOptions::dataSliceGlobals needs the JITLink linker") TEST_FAIL("wrong error: " + text);
}

/// Adds the case `fn` to `suite` under the name `name`, a string literal, which is put after "JitLink/".
#define JITLINK_CASE(name, fn) suite.add(Testing::TestCase("JitLink/" name, fn))

#else

/// Stands in for every case where the tests cannot run: prints that it is skipped, and passes.
void skipped() { std::fprintf(stderr, "JitLink: skipped (not Linux x86-64)\n"); }
/// Adds `skipped` to `suite` under the name of the case. `fn` is not used, because its function does not exist here.
#define JITLINK_CASE(name, fn) suite.add(Testing::TestCase("JitLink/" name, skipped))

#endif

}  // namespace

void registerJitLinkTests(Testing::TestSuite& suite) {
    JITLINK_CASE("linkerSelection", testLinkerSelection);
    JITLINK_CASE("linkPluginsNeedJITLink", testLinkPluginsNeedJITLink);
    JITLINK_CASE("ehFrameClassify", testEhFrameClassify);
    JITLINK_CASE("ehFrameRegisterLookup and teardownDeregisters", testEhFrameRegisterLookup);
    JITLINK_CASE("oneEhRegistrationPerObject", testOneEhRegistrationPerObject);
    JITLINK_CASE("slabMapperUnit", testSlabMapperUnit);
    JITLINK_CASE("slabPlacement", testSlabPlacement);
    JITLINK_CASE("crossObjectHiddenData", testCrossObjectHiddenData);
    JITLINK_CASE("oneGraphPerLink", testOneGraphPerLink);
    JITLINK_CASE("stubCallsRelaxed", testStubCallsRelaxed);
    JITLINK_CASE("stackPerLink", testStackPerLink);
    JITLINK_CASE("stackMapFromRecord", testStackMapFromRecord);
    JITLINK_CASE("publishOrder", testPublishOrder);
    JITLINK_CASE("failedLinkLeavesNoSection", testFailedLinkLeavesNoSection);
    JITLINK_CASE("badStackMapFailsLink", testBadStackMapFailsLink);
    JITLINK_CASE("failuresReturn", testFailuresReturn);
    JITLINK_CASE("unwindCrossesJit and exceptionCrossesJit", testUnwindAndExceptionCrossJit);
    JITLINK_CASE("debugPluginNoHang", testDebugPluginNoHang);
    JITLINK_CASE("farCallThroughStub", testFarCallThroughStub);
    JITLINK_CASE("initSectionKeepsCodeRunning", testInitSectionKeepsCodeRunning);
    JITLINK_CASE("prioritisedInitArrayRefused", testPrioritisedInitArrayRefused);
    JITLINK_CASE("twoCodeGraphsRefused", testTwoCodeGraphsRefused);
    JITLINK_CASE("managerExhaustion", testManagerExhaustion);
    JITLINK_CASE("dataSlicesCrossRefs", testDataSlicesCrossRefs);
    JITLINK_CASE("dataSliceFailureLeavesNothing", testDataSliceFailureLeavesNothing);
    JITLINK_CASE("dataSliceRefusals", testDataSliceRefusals);
    JITLINK_CASE("lazyDataSlices", testLazyDataSlices);
}
