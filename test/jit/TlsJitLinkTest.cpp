// JIT code may access two thread-local words of the runtime, `eco_tl_bump_state` and `eco_tl_root_sp`, without a call
// (inline TLS, which `EcoJitTls.h` describes). If an engine linked such an access wrongly, the code could read or
// write some other memory without an error. These tests link objects that use inline TLS, run the code on a new
// thread, and check that the engine refuses what it cannot link correctly.
//
// The objects are compiled in memory from the LLVM IR in this file and given to an `eco::EcoJIT` that the test makes.
// An object that uses inline TLS refers to a word in the *initial-exec* form: it loads the word's offset from the
// thread pointer out of the global offset table (GOT), with the relocation `R_X86_64_GOTTPOFF`. An engine can link
// that only if `EcoJITOptions::hostTls` gives it the offsets, which come from `hostTlsOffsets`. The two words are
// written only on a new thread that has no heap, and are restored before it ends.
//
// What the tests establish:
//
// - `inlineTlsLinks`: with the offsets and JITLink, an object that loads one word and stores to the other links. On the
//   thread that runs the test, the load gives the word's current value. On a new thread, the load gives a value just
//   written to that thread's word, and the store changes that thread's word.
// - `withoutOffsetsRefused` and `runtimeDyldRefusesInlineTlsObject`: an engine without the offsets, on JITLink and on
//   RuntimeDyld, refuses the same object with an error that names `R_X86_64_GOTTPOFF` and `eco_tl_bump_state`. On
//   JITLink, a lookup of a function of the refused object then fails.
// - `runtimeDyldRefusesOffsets`: `EcoJIT::create` refuses the offsets together with RuntimeDyld, with an exact message.
// - `addFormRuns`: code that returns the address of `eco_tl_bump_state` returns the address on the thread that runs it.
// - `highRegisterRuns`: a load of the offset into `%r9` links, and the code reads the word of the thread that runs it.
// - `dataObjectsApplyTransform`: `linkDataObjects` refuses an object that defines a thread-local variable, with an
//   error that names the variable.
// - `registerSymbolsRefusesNames`: `registerSymbols` returns an error, whose text is not checked, for a map that holds
//   `eco_tl_bump_state`, on an engine that has the offsets.
// - `linkerFlavourRefused`: `lowerUnitModule` refuses `jitInlineTls` for an object meant for a system linker, with an
//   exact message.
//
// All but `linkerFlavourRefused` are registered only on x86-64 Linux with glibc. `test/main.cpp` leaves this suite
// out on macOS.
//
// Among what is not tested: objects that `lowerUnitModule` makes with inline TLS; `eco_tl_root_sp` in the refusals, the
// address form and the `%r9` form; code that runs on a thread with a heap, beyond the one load; and `linkDataObjects`
// with an object it accepts.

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

/// LLVM IR for `get_bump`, which returns the value of `eco_tl_bump_state`, and `set_root`, which stores its argument in
/// `eco_tl_root_sp`. Both words are declared initial-exec.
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

/// Held around each link, because `EcoJIT` leaves it to the caller to run one link at a time. Each test links on one
/// thread, so nothing here contends for it.
std::mutex gLinkMutex;

/// Creates an engine that links with `kind`, has a code slab of 4 MiB, and registers an empty symbol map. An empty
/// `hostTls` makes an engine without the offsets, which refuses inline TLS. Fails the test if a step returns an error.
///
/// The engine keeps a pointer to `map`, which must outlive it.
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

/// Returns the address of the symbol `name` of `object`, and fails the test if `object` does not list it. The address
/// is valid until the engine that linked `object` is destroyed.
uint64_t symbolAddress(const eco::jit::JitObject &object, const std::string &name) {
    for (const eco::jit::JitSymbol &s : object.symbols)
        if (s.name == name) return s.address;
    TEST_FAIL("the linked object has no symbol " + name);
    return 0;
}

/// Links `kGetSet` with the host's offsets and checks both functions on a new thread, after one call of `get_bump` on
/// the thread that runs the test. That call shows little if the word is null there.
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

    // Only a read: this thread may have a heap, which uses the two words.
    TEST_ASSERT(getBump() == eco_tl_bump_state);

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

/// Checks that a JITLink engine without the offsets refuses `kGetSet`, by the text of the error, and that `get_bump`
/// cannot be looked up afterwards.
void testWithoutOffsetsRefused() {
    Elm::StackMap map;
    auto jit = makeEngine(map, eco::jit::JITLinkerKind::JITLink, std::nullopt);
    llvm::Expected<eco::jit::JitObject> linked = [&] {
        std::lock_guard<std::mutex> lock(gLinkMutex);
        return jit->linkObject(objectBuffer(compileIR(kGetSet, 2), "tls-unit"),
                               {"get_bump", "set_root"});
    }();
    if (linked) TEST_FAIL("JITLink linked an initial-exec object without the offsets");
    // The engine's own scan of the object makes this error, before JITLink, which would reject the
    // relocation too, sees the object.
    const std::string text = llvm::toString(linked.takeError());
    if (text.find("R_X86_64_GOTTPOFF") == std::string::npos ||
        text.find("eco_tl_bump_state") == std::string::npos)
        TEST_FAIL("unexpected link error: " + text);
    auto addrs = jit->lookupAll({"get_bump"});
    if (addrs) TEST_FAIL("get_bump is defined after a failed link");
    llvm::consumeError(addrs.takeError());
}

/// Checks the message with which `EcoJIT::create` refuses the offsets for a RuntimeDyld engine.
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

/// Checks that a RuntimeDyld engine refuses `kGetSet`, by the text of the error. RuntimeDyld does not refuse the
/// relocation, and could bind it to a wrong value if the word's name were defined, so the engine scans the object
/// first.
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

/// Compiles `ir`, links it on a new JITLink engine that has the host's offsets, and returns the linked object. Fails
/// the test if there are no offsets or a step returns an error. `anchors` are names that `ir` defines, which the link
/// looks up.
///
/// The engine is stored in `jit`, and `map` must outlive it. The addresses in the result are valid while the engine
/// exists.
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

/// Runs `fn` on a new thread that has no heap, after setting that thread's `eco_tl_bump_state` to a known pointer, and
/// fails the test unless `fn` returns either that pointer or the address of the thread's `eco_tl_bump_state`.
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

/// Checks that `h`, which returns the address of `eco_tl_bump_state`, links with the offsets and returns the address
/// that the word has on the new thread that calls it.
///
/// `h` needs the address itself, and not only the word's value. LLVM can then add the offset to the thread pointer with
/// `addq eco_tl_bump_state@GOTTPOFF(%rip), %reg`, where a plain load of the word uses `movq`. The test does not check
/// which instruction the object holds.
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

/// Checks that `get_r9` links with the offsets and reaches the word of the thread that calls it. Its inline assembly
/// loads the offset into `%r9`. For `%r8` to `%r15` the instruction has the REX prefix 0x4C, and 0x48 for the others.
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

/// Checks that `linkDataObjects` scans its objects for thread-local variables, as `linkObject` does: an object that
/// defines the thread-local `q` is refused, with an error that names `q`.
///
/// An engine without the offsets refuses such a definition with the same words, so this does not show which of the two
/// scans ran.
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

/// Checks that `registerSymbols`, on an engine that has the offsets, returns an error for a map that already holds
/// `eco_tl_bump_state`. The engine defines that name itself, with the offset as its value.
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

/// Checks the message with which `lowerUnitModule` refuses `jitInlineTls` together with `ObjectFlavour::Linker`, for a
/// module with one function.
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
