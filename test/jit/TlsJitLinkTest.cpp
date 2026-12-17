// TlsJitLink (T3, plans/eco-run-jit-12-tls-fast-paths.md, CGEN_104): an EcoJIT engine on JITLink
// with the host's TLS offsets links an object that reads and writes the runtime's TLS words
// inline, and the code reaches each thread's own words; without the offsets JITLink refuses the
// object; RuntimeDyld refuses the offsets; the Linker flavour refuses jitInlineTls.

#include "JitTests.hpp"
#include "JitTestSupport.hpp"
#include "TlsTestSupport.hpp"

#include "../../runtime/src/allocator/StackMap.hpp"
#include "../../runtime/src/codegen/EcoPipeline.h"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/jit/EcoJIT.h"
#include "../../runtime/src/jit/EcoJitTls.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/Parser/Parser.h"

#include <mutex>
#include <string>
#include <thread>
#include <vector>

using JitTestSupport::compileIR;
using JitTestSupport::objectBuffer;
using TlsTestSupport::TlsWordGuard;

namespace {

#if defined(__linux__) && defined(__x86_64__) && defined(__GLIBC__)

const char *kGetSet = R"ir(
@eco_tl_bump_state = external thread_local(initialexec) global ptr, align 8
@eco_tl_root_sp = external thread_local(initialexec) global ptr, align 8
define ptr @get_bump() {
  %a = call ptr @llvm.threadlocal.address.p0(ptr @eco_tl_bump_state)
  %v = load ptr, ptr %a
  ret ptr %v
}
define void @set_root(ptr %p) {
  %a = call ptr @llvm.threadlocal.address.p0(ptr @eco_tl_root_sp)
  store ptr %p, ptr %a
  ret void
}
declare ptr @llvm.threadlocal.address.p0(ptr)
)ir";

// Links are serialised by the caller (05 Design 9).
std::mutex gLinkMutex;

std::unique_ptr<eco::EcoJIT> makeEngine(Elm::StackMap &map, eco::jit::JITLinkerKind kind,
                                        std::optional<eco::jit::HostTlsOffsets> hostTls) {
    JitTestSupport::initNativeTarget();
    eco::EcoJITOptions o;
    o.codeSlabBytes = 4ull << 20;
    o.stackMap = &map;
    o.linker = kind;
    o.hostTls = hostTls;
    auto e = eco::EcoJIT::create(o);
    if (!e) TEST_FAIL("EcoJIT::create: " + llvm::toString(e.takeError()));
    if (llvm::Error err = (*e)->registerSymbols(
            [](llvm::orc::MangleAndInterner) { return llvm::orc::SymbolMap(); }))
        TEST_FAIL("registerSymbols: " + llvm::toString(std::move(err)));
    return std::move(*e);
}

uint64_t symbolAddress(const eco::jit::JitObject &object, const std::string &name) {
    for (const eco::jit::JitSymbol &s : object.symbols)
        if (s.name == name) return s.address;
    TEST_FAIL("the linked object has no symbol " + name);
    return 0;
}

void testInlineTlsLinks() {
    auto host = eco::jit::hostTlsOffsets();
    if (!host) TEST_FAIL("hostTlsOffsets() is empty on Linux x86-64 glibc");
    Elm::StackMap map;
    auto jit = makeEngine(map, eco::jit::JITLinkerKind::JITLink, host);
    llvm::Expected<eco::jit::JitObject> linked = [&] {
        std::lock_guard<std::mutex> lock(gLinkMutex);
        return jit->linkObject(objectBuffer(compileIR(kGetSet, 2), "tls-unit"),
                               {"get_bump", "set_root"});
    }();
    if (!linked) TEST_FAIL("linkObject: " + llvm::toString(linked.takeError()));
    auto getBump = reinterpret_cast<void *(*)()>(symbolAddress(*linked, "get_bump"));
    auto setRoot = reinterpret_cast<void (*)(void *)>(symbolAddress(*linked, "set_root"));

    // Main thread: read only.
    TEST_ASSERT(getBump() == eco_tl_bump_state);

    // A fresh thread, which has no heap: the code reads and writes that thread's own words.
    std::string failure = "not run";
    std::thread t([&] {
        TlsWordGuard guard;
        int x = 0, y = 0;
        eco_tl_bump_state = &x;
        if (getBump() != &x) { failure = "get_bump() does not read this thread's word"; return; }
        setRoot(&y);
        if (reinterpret_cast<void *>(Elm::eco_tl_root_sp) != &y) {
            failure = "set_root() does not write this thread's word";
            return;
        }
        failure.clear();
    });
    t.join();
    if (!failure.empty()) TEST_FAIL(failure);
}

void testWithoutOffsetsRefused() {
    Elm::StackMap map;
    auto jit = makeEngine(map, eco::jit::JITLinkerKind::JITLink, std::nullopt);
    llvm::Expected<eco::jit::JitObject> linked = [&] {
        std::lock_guard<std::mutex> lock(gLinkMutex);
        return jit->linkObject(objectBuffer(compileIR(kGetSet, 2), "tls-unit"),
                               {"get_bump", "set_root"});
    }();
    if (linked) TEST_FAIL("JITLink linked an initial-exec object without the offsets");
    // Since the 12 review (T2) the engine's own refuse-only scan names it before JITLink's graph
    // builder would ("Unsupported x86-64 relocation type R_X86_64_GOTTPOFF").
    const std::string text = llvm::toString(linked.takeError());
    if (text.find("R_X86_64_GOTTPOFF") == std::string::npos ||
        text.find("eco_tl_bump_state") == std::string::npos)
        TEST_FAIL("unexpected link error: " + text);
    // The failed link's tracker is gone: the object's symbols are not defined.
    auto addrs = jit->lookupAll({"get_bump"});
    if (addrs) TEST_FAIL("get_bump is defined after a failed link");
    llvm::consumeError(addrs.takeError());
}

void testRuntimeDyldRefusesOffsets() {
    JitTestSupport::initNativeTarget();
    Elm::StackMap map;
    eco::EcoJITOptions o;
    o.codeSlabBytes = 4ull << 20;
    o.stackMap = &map;
    o.linker = eco::jit::JITLinkerKind::RuntimeDyld;
    o.hostTls = eco::jit::hostTlsOffsets();
    auto e = eco::EcoJIT::create(o);
    if (e) TEST_FAIL("create accepted hostTls with RuntimeDyld");
    const std::string text = llvm::toString(e.takeError());
    TEST_ASSERT(text == "EcoJITOptions::hostTls needs the JITLink linker; this engine uses RuntimeDyld");
}

// The 12 review's T2: RuntimeDyld (no host TLS offsets) refuses an inline-TLS object instead of
// linking it silently wrong.
void testRuntimeDyldRefusesInlineTlsObject() {
    Elm::StackMap map;
    auto jit = makeEngine(map, eco::jit::JITLinkerKind::RuntimeDyld, std::nullopt);
    llvm::Expected<eco::jit::JitObject> linked = [&] {
        std::lock_guard<std::mutex> lock(gLinkMutex);
        return jit->linkObject(objectBuffer(compileIR(kGetSet, 2), "tls-unit"),
                               {"get_bump", "set_root"});
    }();
    if (linked) TEST_FAIL("RuntimeDyld linked an initial-exec object");
    const std::string text = llvm::toString(linked.takeError());
    if (text.find("R_X86_64_GOTTPOFF") == std::string::npos ||
        text.find("eco_tl_bump_state") == std::string::npos)
        TEST_FAIL("unexpected link error: " + text);
}

// Links `ir` on a JITLink engine with the host's offsets; returns the object.
eco::jit::JitObject linkInline(Elm::StackMap &map, std::unique_ptr<eco::EcoJIT> &jit,
                               const std::string &ir, std::vector<std::string> anchors) {
    auto host = eco::jit::hostTlsOffsets();
    if (!host) TEST_FAIL("hostTlsOffsets() is empty on Linux x86-64 glibc");
    jit = makeEngine(map, eco::jit::JITLinkerKind::JITLink, host);
    std::lock_guard<std::mutex> lock(gLinkMutex);
    auto linked = jit->linkObject(objectBuffer(compileIR(ir, 2), "tls-unit"), anchors);
    if (!linked) TEST_FAIL("linkObject: " + llvm::toString(linked.takeError()));
    return std::move(*linked);
}

// Runs `fn` on a fresh thread (no heap) and checks it returns that thread's &eco_tl_bump_state.
void expectOwnBumpWord(void *(*fn)()) {
    std::string failure = "not run";
    std::thread t([&] {
        TlsWordGuard guard;
        int x = 0;
        eco_tl_bump_state = &x;
        void *got = fn();
        if (got == reinterpret_cast<void *>(&eco_tl_bump_state) || got == &x)
            failure.clear();
        else
            failure = "the JIT code reached another thread's word";
    });
    t.join();
    if (!failure.empty()) TEST_FAIL(failure);
}

// The 12 review's T1: the add form (`addq eco_tl_bump_state@GOTTPOFF(%rip), %reg`) links and
// gives this thread's address of the word.
void testAddFormRuns() {
    Elm::StackMap map;
    std::unique_ptr<eco::EcoJIT> jit;
    eco::jit::JitObject o = linkInline(map, jit, R"ir(
@eco_tl_bump_state = external thread_local(initialexec) global ptr, align 8
define void @g(ptr %p) noinline {
  ret void
}
define ptr @h() {
  %a = call ptr @llvm.threadlocal.address.p0(ptr @eco_tl_bump_state)
  call void @g(ptr %a)
  ret ptr %a
}
declare ptr @llvm.threadlocal.address.p0(ptr)
)ir", {"h", "g"});
    auto h = reinterpret_cast<void *(*)()>(symbolAddress(o, "h"));
    std::string failure = "not run";
    std::thread t([&] {
        failure = h() == reinterpret_cast<void *>(&eco_tl_bump_state) ? "" : "h() is not this thread's &eco_tl_bump_state";
    });
    t.join();
    if (!failure.empty()) TEST_FAIL(failure);
}

// The 12 review's T6: a load whose destination is r8-r15 (REX 0x4C) runs under JITLink.
void testHighRegisterRuns() {
    Elm::StackMap map;
    std::unique_ptr<eco::EcoJIT> jit;
    eco::jit::JitObject o = linkInline(map, jit, R"ir(
@eco_tl_bump_state = external thread_local(initialexec) global ptr, align 8
define ptr @get_r9() {
  %v = call ptr asm sideeffect "movq eco_tl_bump_state@GOTTPOFF(%rip), %r9\0Amovq %fs:(%r9), $0", "=r,~{r9}"()
  ret ptr %v
}
)ir", {"get_r9"});
    expectOwnBumpWord(reinterpret_cast<void *(*)()>(symbolAddress(o, "get_r9")));
}

// The 12 review's T6: linkDataObjects applies the TLS rewrite too (a thread-local definition in a
// data slice is refused).
void testDataObjectsApplyTransform() {
    auto host = eco::jit::hostTlsOffsets();
    Elm::StackMap map;
    auto jit = makeEngine(map, eco::jit::JITLinkerKind::JITLink, host);
    std::vector<std::unique_ptr<llvm::MemoryBuffer>> objects;
    objects.push_back(objectBuffer(compileIR("@q = thread_local global i64 0, align 8\n@r = global i64 1, align 8\n", 2),
                                   "eco-data.0"));
    std::lock_guard<std::mutex> lock(gLinkMutex);
    auto linked = jit->linkDataObjects(std::move(objects));
    if (linked) TEST_FAIL("linkDataObjects linked a thread-local definition");
    const std::string text = llvm::toString(linked.takeError());
    if (text.find("against 'q'") == std::string::npos) TEST_FAIL("unexpected error: " + text);
}

// The 12 review's T6: with host TLS, a symbol table that holds one of the two names is refused.
void testRegisterSymbolsRefusesNames() {
    JitTestSupport::initNativeTarget();
    Elm::StackMap map;
    eco::EcoJITOptions o;
    o.codeSlabBytes = 4ull << 20;
    o.stackMap = &map;
    o.linker = eco::jit::JITLinkerKind::JITLink;
    o.hostTls = eco::jit::hostTlsOffsets();
    auto e = eco::EcoJIT::create(o);
    if (!e) TEST_FAIL("EcoJIT::create: " + llvm::toString(e.takeError()));
    llvm::Error err = (*e)->registerSymbols([](llvm::orc::MangleAndInterner mangle) {
        llvm::orc::SymbolMap m;
        m[mangle("eco_tl_bump_state")] = {llvm::orc::ExecutorAddr(0x1000), llvm::JITSymbolFlags::Exported};
        return m;
    });
    if (!err) TEST_FAIL("registerSymbols accepted eco_tl_bump_state in the table");
    llvm::consumeError(std::move(err));
}

#endif

// lowerUnitModule refuses jitInlineTls with the Linker flavour.
void testLinkerFlavourRefused() {
    mlir::DialectRegistry registry;
    eco::registerRequiredDialects(registry);
    mlir::MLIRContext ctx(registry);
    eco::loadRequiredDialects(ctx);
    auto module = mlir::parseSourceString<mlir::ModuleOp>(R"mlir(
module {
  llvm.func @f(%x: i64) -> i64 {
    llvm.return %x : i64
  }
}
)mlir", &ctx);
    if (!module) TEST_FAIL("the test module does not parse");
    eco::UnitRequest request;
    request.moduleName = "eco-unit-f";
    request.owned = {"f"};
    request.lowering.optLevel = 0;
    request.lowering.flavour = eco::ObjectFlavour::Linker;
    request.lowering.jitInlineTls = true;
    auto lowered = eco::lowerUnitModule(*module, request);
    if (lowered) TEST_FAIL("lowerUnitModule accepted jitInlineTls with the Linker flavour");
    const std::string text = llvm::toString(lowered.takeError());
    TEST_ASSERT(text == "jitInlineTls applies to the Jit flavour only");
}

}  // namespace

void registerTlsJitLinkTests(Testing::TestSuite& suite) {
#if defined(__linux__) && defined(__x86_64__) && defined(__GLIBC__)
    suite.add(Testing::TestCase("TlsJitLink/inlineTlsLinks", testInlineTlsLinks));
    suite.add(Testing::TestCase("TlsJitLink/withoutOffsetsRefused", testWithoutOffsetsRefused));
    suite.add(Testing::TestCase("TlsJitLink/runtimeDyldRefusesOffsets", testRuntimeDyldRefusesOffsets));
    suite.add(Testing::TestCase("TlsJitLink/runtimeDyldRefusesInlineTlsObject", testRuntimeDyldRefusesInlineTlsObject));
    suite.add(Testing::TestCase("TlsJitLink/addFormRuns", testAddFormRuns));
    suite.add(Testing::TestCase("TlsJitLink/highRegisterRuns", testHighRegisterRuns));
    suite.add(Testing::TestCase("TlsJitLink/dataObjectsApplyTransform", testDataObjectsApplyTransform));
    suite.add(Testing::TestCase("TlsJitLink/registerSymbolsRefusesNames", testRegisterSymbolsRefusesNames));
#endif
    suite.add(Testing::TestCase("TlsJitLink/linkerFlavourRefused", testLinkerFlavourRefused));
}
