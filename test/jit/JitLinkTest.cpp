// EcoJIT on JITLink (plans/eco-run-jit-11-jitlink.md, step 1, CGEN_105): JitLink/*. The packed
// slab memory manager, the per-link record, eco's eh-frame registration with LLVM libunwind, the
// link order (unwind data, stack map section, events), failures that leave nothing behind, and
// the linker selection. Cases that load a program through the lazy engine run in a forked child
// (one engine per process, ForkedChild.hpp); the others build an engine themselves. Linux only:
// elsewhere each case reports itself skipped.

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

extern "C" int64_t ecoJitLinkTestAbs(int64_t x) { return x + 2; }

namespace {

#if defined(__linux__) && defined(__x86_64__)

// A host function JIT code calls: throws, or walks the stack with the public libunwind and counts
// the frames whose pc lies in the JIT code slab [gSlabLo, gSlabHi).
uint64_t gSlabLo = 0, gSlabHi = 0;
int gJitFramesSeen = 0;

extern "C" int64_t ecoJitLinkTestThrow(int64_t) { throw std::runtime_error("x"); }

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

// Builds an engine on JITLink with `map`, `listener` and `plugins`.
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

// A unit with a stack map record and unwind data: reads hidden @g, calls @abs_fn.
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

const char *kDataB = R"ir(
@g = hidden global i64 40
declare void @llvm.experimental.stackmap(i64, i32, ...)
define i64 @fb() uwtable {
  call void (i64, i32, ...) @llvm.experimental.stackmap(i64 2, i32 0)
  %v = load i64, ptr @g
  ret i64 %v
}
)ir";

// A small unit numbered `n`, with a stack map record and unwind data.
std::string smallUnit(int n) {
    const std::string s = std::to_string(n);
    return "declare void @llvm.experimental.stackmap(i64, i32, ...)\n"
           "define i64 @u" + s + "(i64 %x) uwtable {\n"
           "  call void (i64, i32, ...) @llvm.experimental.stackmap(i64 " + s + ", i32 0)\n"
           "  %r = add i64 %x, " + s + "\n  ret i64 %r\n}\n";
}

// The address of the first stack map record of the stack map section in [lo, hi) whose first
// function lies in [codeLo, codeHi), or 0 (the layout: JitObjectEventsTest.cpp).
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

// The first stack map record address of a linked object, or 0.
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

/**
 * Keeps each event.
 */
struct Events : eco::jit::JitObjectListener {
    std::vector<eco::jit::JitObject> objects;
    std::function<void(const eco::jit::JitObject &)> also;
    void objectLinked(const eco::jit::JitObject &o) override {
        objects.push_back(o);
        if (also) also(o);
    }
};

// A plugin with a hook at modifyPassConfig and an optional failing notifyEmitted.
class TestPlugin : public llvm::orc::LinkGraphLinkingLayer::Plugin {
public:
    std::function<void(llvm::jitlink::LinkGraph &, llvm::jitlink::PassConfiguration &)> configure;
    std::string failGraph;   // notifyEmitted fails for the graph of this name, if set
    std::string lastGraph;
    std::atomic<int> graphs{0};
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

eco::jit::LinkPluginFactory factoryFor(std::shared_ptr<TestPlugin> p) {
    return [p](llvm::orc::LLJIT &, llvm::orc::ObjectLinkingLayer &)
               -> llvm::Expected<std::shared_ptr<llvm::orc::LinkGraphLinkingLayer::Plugin>> {
        return p;
    };
}

// An allocation action and its deallocation, counted; the action also snapshots `gOrderProbe`.
std::atomic<int> gFinalizeActions{0}, gDeallocActions{0};
std::function<void()> gOrderProbe;

llvm::orc::shared::CWrapperFunctionBuffer testFinalizeAction(const char *data, size_t size) {
    using namespace llvm::orc::shared;
    return WrapperFunction<SPSError()>::handle(data, size, []() -> llvm::Error {
               ++gFinalizeActions;
               if (gOrderProbe) gOrderProbe();
               return llvm::Error::success();
           })
        .release();
}

llvm::orc::shared::CWrapperFunctionBuffer testDeallocAction(const char *data, size_t size) {
    using namespace llvm::orc::shared;
    return WrapperFunction<SPSError()>::handle(data, size, []() -> llvm::Error {
               ++gDeallocActions;
               return llvm::Error::success();
           })
        .release();
}

// Adds the counted action pair to every graph, after eco's own actions.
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

// Runs `body` on a new thread, failing after `seconds` if it has not finished (a hang).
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

void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

// The chain program of JitObjectEvents (main -> f0 -> ... -> f59 -> @id through @idp), shorter.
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

llvm::Expected<eco::jit::LinkedProgram> loadChain(int n, eco::jit::LoadOptions o) {
    o.fatalPrefix = "JitLink: ";
    o.engine.linker = eco::jit::JITLinkerKind::JITLink;
    return eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(chainModule(n), "jit-link"), o);
}

//===----------------------------------------------------------------------===//

// linkerSelection: the two spellings, a bad value naming ECO_JIT_LINKER, the Linux default.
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

// linkPluginsNeedJITLink: a factory runs once, before the first link, with the layer; under
// RuntimeDyld `create` refuses plugins.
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

// Builds `.eh_frame` bytes: one CIE and `fdes` FDEs (each `len` bytes long after its length
// word) referring to it, then a terminator if `terminate`.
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

// ehFrameClassify: one CIE with its FDEs and a terminator is one section; two interleaved CIE
// groups, a missing terminator or a record past the end go one FDE at a time.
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

// The public unwinder's procedure info for `pc`: its start, or 0 when it has none.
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

// ehFrameRegisterLookup, teardownDeregisters: after a link, the public libunwind finds the unit's
// function from its FDE; after the engine is gone it does not.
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

// oneEhRegistrationPerObject: each object with an `.eh_frame` is registered exactly once (no
// second EH-frame plugin, Julia 273b0d0534), as one section.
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

// slabMapperUnit (the packed memory manager): two small units' code is packed (the second
// starts within 64 bytes after the first ends), data comes from the slab's top, an object larger
// than the slab fails naming ECO_RUN_CODE_SLAB_MB ("JIT code slab full"), and an allocation
// action runs once at finalisation and its deallocation once at teardown.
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

// slabPlacement: every symbol and range of every object lies inside the slab.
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

// Returns whether `object` has a relocation of `type` against `symbol`.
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

/**
 * A memory manager placing each graph `gap` bytes above the previous one in a reservation of
 * its own: references between graphs are then out of a 32-bit reach.
 */
class FarMemoryManager final : public llvm::jitlink::JITLinkMemoryManager {
public:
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
        struct Alloc : InFlightAlloc {
            llvm::jitlink::LinkGraph &g;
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
    uint8_t *base_ = nullptr;
    unsigned next_ = 0;
};

// crossObjectHiddenData: a unit reads a hidden global of another object by PC32 and runs; the
// same two objects, placed 3 GiB apart by a bare session, fail with Delta32 out of range.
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
    // The negative control: a bare JITLink session whose memory manager spreads graphs 3 GiB apart.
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

// oneGraphPerLink: in lazy and eager runs every link materialises exactly one graph (the
// counting plugin sees as many graphs as there are linked objects); a unit linked before the
// object defining its data fails with the lookup's error, not a second graph.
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

// stubCallsRelaxed: a unit calling an absolute symbol (a stub of the stub block) links and runs;
// the call either goes straight to the symbol (relaxed) or to a stub of the unit's own graph.
void testStubCallsRelaxed() {
    Elm::StackMap map;
    auto e = makeEngine(map, 16u << 20);
    const uint64_t target = reinterpret_cast<uint64_t>(&ecoJitLinkTestAbs);
    // A trampoline in the slab, as the stub block is: jmp *(target).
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
    // Find the call: e8 rel32 whose target is the trampoline (relaxed) or a jump in the unit.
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

// stackPerLink: a link on a thread with a 256 KiB stack succeeds.
void testStackPerLink() {
    Elm::StackMap map;
    auto e = makeEngine(map, 16u << 20);
    const std::string obj = compileIR(smallUnit(3));
    std::string error;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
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

// stackMapFromRecord: after a lazy run the private map holds the engine's sections, each unit's
// first record is found, `.init_array` survives pruning (the call census's initialiser), and
// after the engine is gone the map is empty.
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

// publishOrder: in a finalize action that runs after eco's, the unit's eh-frame is registered and
// its stack map section not yet added; in objectLinked both are (unwind, stack map, events).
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

// failedLinkLeavesNoSection: a plugin failing notifyEmitted for one unit fails its link with the
// injected text; no section and no event for it; the same object links once the plugin is quiet.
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

// An object whose `.llvm_stackmaps` starts with version 2: the stack map refuses it.
const char *kBadStackMap = R"ir(
@bad = constant [16 x i8] c"\02\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00", section ".llvm_stackmaps", align 8
@llvm.used = appending global [1 x ptr] [ptr @bad], section "llvm.metadata"
define i64 @ubad(i64 %x) uwtable {
  ret i64 %x
}
)ir";

// badStackMapFailsLink: the link fails naming the refused stack map section; no section, no
// event; the tracker's removal undid the unwind registration.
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

// failuresReturn: a missing symbol, a full slab and a bad stack map each return an error within
// 10 s; the texts name the missing symbol and ECO_RUN_CODE_SLAB_MB.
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

// unwindCrossesJit, exceptionCrossesJit: JIT outer -> inner -> a host function; the public
// libunwind walks from the host function through both JIT frames; a C++ exception thrown by the
// host function crosses both JIT frames to the test.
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

// debugPluginNoHang: with LLVM's ELFDebugObjectPlugin (which waits for its own allocation), a
// lazy run finishes within 30 s: the slab's memory manager finalises synchronously.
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
        CHILD_CHECK(result == 20);   // the load and the run succeeded (11 review L11)
        return 0;
    });
}

// farCallThroughStub: two units placed more than 128 MiB apart in the slab, one calling the
// other, link and run (the arm64 Branch26 reach; on x86-64 any distance in the slab reaches).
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
    // A filler of 130 MiB of code space between the two units (test-only, never touched).
    // Sealed at once: the filler shares its first page with the callee's code.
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
// 11 review fixes (/tmp/ecorun/11-review/REVIEW.md, L1-L4, L7-L10)
//===----------------------------------------------------------------------===//

// initSectionKeepsCodeRunning (L1): an object refused for a `.ctors` or `.preinit_array` section,
// linked after a unit whose code ends inside a page, leaves that unit's code executable.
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

// prioritisedInitArrayRefused (L4): a constructor in `.init_array.<n>` (where a priority puts
// it under useInitArray), which the engine does not run: the object is refused, naming it.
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

// A link graph with one executable block of `code` bytes (a function returning its argument
// plus 2 at its start, int3 after) and, if `data` > 0, a zero-filled read-write block of `data`
// bytes in a section of finalize lifetime (placed after the code by BasicLayout).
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

// The address of the first block of `g`'s `.text` after allocation.
uint64_t textAddress(llvm::jitlink::LinkGraph &g) {
    for (llvm::jitlink::Section &sec : g.sections())
        if (sec.getName() == ".text")
            for (llvm::jitlink::Block *b : sec.blocks()) return b->getAddress().getValue();
    TEST_FAIL("no .text block");
    return 0;
}

// twoCodeGraphsRefused (L2): the slab memory manager refuses a second allocation with code while
// one is in flight, and accepts it once the first is finalised (or abandoned).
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

// managerExhaustion (L10): the memory manager's own full-slab path (not EcoJIT's up-front check):
// a graph whose code fits and whose data does not fails naming ECO_RUN_CODE_SLAB_MB, its placed
// code is filled with traps and readable, earlier code still runs, and the next graph with code
// is accepted (nothing left in flight).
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
    // The failed graph's code was placed right after the first graph's, then trapped.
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

// Two data objects that refer to each other's globals: A defines @a (the address of B's @b), B
// defines @b = 7 and @c (the address of A's @a).
const char *kSliceA = "@b = external global i64\n@a = global ptr @b\n";
const char *kSliceB = "@a = external global ptr\n@b = global i64 7\n@c = global ptr @a\n";

uint64_t symbolOf(const eco::jit::JitObject &o, const std::string &name) {
    for (const auto &s : o.symbols)
        if (s.name == name) return s.address;
    return 0;
}

// dataSlicesCrossRefs (L3, L7): linkDataObjects links slices that refer to each other, returns
// them in input order, one event per slice in that order, and the references resolve.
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

// dataSliceFailureLeavesNothing (L3): one slice refers to a missing global: the link fails, no
// event is sent, the other slice's globals are not defined, and the good slices link afterwards.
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

// dataSliceRefusals (L3, L8, L9): a slice holding code, or a stack map section, is refused before
// anything is published; a slice that defines no global is left out, not counted as unlinked.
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

// The chain program with three more data globals, each pointing at the next (@idp3 -> @idp2 ->
// @idp -> @id): with one global per data slice, the last function reaches @id across slices.
// Data slices are hash buckets of the global's name (dataSliceOf, B8a), not one global per slice:
// the two globals added here are named so that, with @idp, the three land in three different
// slices of the dataSliceCount(3, 1) = 4 there are.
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

// chainModule(n) with f(n-1) reaching @id through three data globals, each in a slice of its own:
// @g2 holds &@g1, @g1 holds &@idp, @idp holds &@id.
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

// lazyDataSlices (L3, L7): LoadOptions::dataSliceGlobals = 1 slices the data unit of a lazy run
// into dataSliceCount(definitions, 1) hash slices, an object for each that defines something
// (three here, one per global, by the fixture's names); the program reaches its function across
// the slices; one event and one objects.csv row (with its own hash) per object. Under RuntimeDyld the option fails the load.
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

#define JITLINK_CASE(name, fn) suite.add(Testing::TestCase("JitLink/" name, fn))

#else

void skipped() { std::fprintf(stderr, "JitLink: skipped (not Linux x86-64)\n"); }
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
