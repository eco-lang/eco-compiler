// See RuntimeSymbolMapTest.hpp.

#include "RuntimeSymbolMapTest.hpp"

#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/allocator/StackMap.hpp"
#include "../../runtime/src/codegen/EcoBackend.h"
#include "../../runtime/src/codegen/EcoPipeline.h"
#include "../../runtime/src/codegen/Passes/EcoToLLVMInternal.h"
#include "../../runtime/src/codegen/RuntimeSymbols.h"
#include "../../runtime/src/jit/EcoJIT.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Export.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"

#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>

namespace {

// Compiles `text` (an MLIR module in the LLVM dialect) to an object for eco's pinned target at
// codegen level `level`, as the lazy JIT's units are compiled, and returns its bytes. Fails the
// test if a step fails.
// Initialises LLVM's native target once.
void initNativeTarget() {
    static std::once_flag nativeTarget;
    std::call_once(nativeTarget, [] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
    });
}

std::string compileProbe(const char *text, unsigned level = 0) {
    initNativeTarget();
    mlir::MLIRContext ctx;
    ctx.loadDialect<mlir::LLVM::LLVMDialect>();
    mlir::registerBuiltinDialectTranslation(ctx);
    mlir::registerLLVMDialectTranslation(ctx);
    mlir::OwningOpRef<mlir::ModuleOp> module = mlir::parseSourceString<mlir::ModuleOp>(text, &ctx);
    if (!module) TEST_FAIL("the probe module does not parse");
    llvm::LLVMContext lctx;
    std::unique_ptr<llvm::Module> lm = mlir::translateModuleToLLVMIR(*module, lctx, "probe");
    if (!lm) TEST_FAIL("the probe module does not translate");
    std::unique_ptr<llvm::TargetMachine> tm = eco::createEcoTargetMachine(*lm, level);
    if (!tm) TEST_FAIL("no target machine");
    llvm::SmallVector<char, 0> buffer;
    llvm::raw_svector_ostream os(buffer);
    llvm::legacy::PassManager pm;
    if (tm->addPassesToEmitFile(pm, os, nullptr, llvm::CodeGenFileType::ObjectFile))
        TEST_FAIL("the target cannot emit objects");
    pm.run(*lm);
    return std::string(buffer.begin(), buffer.end());
}

// Returns the names the probe module `text` declares and uses (externalDeclarationNames).
std::vector<std::string> probeDeclarations(const char *text) {
    mlir::MLIRContext ctx;
    ctx.loadDialect<mlir::LLVM::LLVMDialect>();
    mlir::OwningOpRef<mlir::ModuleOp> module = mlir::parseSourceString<mlir::ModuleOp>(text, &ctx);
    if (!module) TEST_FAIL("the probe module does not parse");
    return eco::externalDeclarationNames(module->getOperation());
}

// Builds an EcoJIT with a private stack map and the JIT symbol table registered.
std::unique_ptr<eco::EcoJIT> makeEngine(Elm::StackMap &map) {
    initNativeTarget();
    eco::EcoJITOptions options;
    options.codeSlabBytes = 64u << 20;
    options.stackMap = &map;
    auto engine = eco::EcoJIT::create(options);
    if (!engine) TEST_FAIL("EcoJIT::create failed: " + llvm::toString(engine.takeError()));
    if (llvm::Error err = eco::registerRuntimeSymbols(**engine))
        TEST_FAIL("registerRuntimeSymbols failed: " + llvm::toString(std::move(err)));
    return std::move(*engine);
}

// Links the object of probe `text` into `e`, anchored at `anchor`.
llvm::Expected<eco::jit::JitObject> linkProbe(eco::EcoJIT &e, const char *text, const char *anchor,
                                              unsigned level = 0) {
    return e.linkObject(llvm::MemoryBuffer::getMemBufferCopy(compileProbe(text, level), "probe"),
                        {anchor});
}

// The generated table holds the archive symbols the hand table never had, the lowering's by-name
// helpers, the data symbols JIT code reads, the libcalls, and no thread-local variable.
void testTableCoversEveryJitPrefixGroup() {
    std::set<std::string> names;
    const std::vector<std::string> all = eco::runtimeSymbolNames();
    for (const std::string &n : all) names.insert(n);
    // No name is in two groups (archive, libcall, engine), or twice in one.
    TEST_ASSERT(names.size() == all.size());
    TEST_ASSERT(names.size() > 900);
    for (const char *n : {
             "Eco_Kernel_HttpServer_createServer", "Eco_Kernel_FileSystem_appendFile",
             "Eco_System_registerManager_System", "Elm_Kernel_List_reverse",
             "eco_list_pos_view", "eco_list_scratch_state", "eco_scratch_mark",
             "eco_scratch_push_boxed", "eco_scratch_push_scalar", "eco_scratch_finish",
             "eco_scratch_finish_fwd", "eco_call_census_register",
             "eco_g_utf8_strings_enabled", "eco_g_ascii_unit_strings",
             "eco_register_all_effect_managers", "Eco_Kernel_register_all_gc_roots",
             "eco_jit_resolve", "__eco_jit_resolver",
             "Eco_Kernel_Order_register_gc_roots",
             "memcpy", "memmove", "memset", "sin", "cos", "pow", "log", "floor", "ceil", "exp2",
             "acos", "asin", "atan", "atan2"}) {
        if (!names.count(n)) TEST_FAIL(std::string("missing from the JIT symbol table: ") + n);
    }
    for (const std::string &n : names)
        if (n.rfind("eco_tl_", 0) == 0) TEST_FAIL("thread-local variable in the JIT symbol table: " + n);
}

// LLVM's own libcalls (plans/eco-run-jit-03-symbol-table.md, "Libcalls") resolve with no process
// search, at codegen O0 and O3, on the host CPU.
const char *kLibcallProbe = R"mlir(
module {
  llvm.func @eco_jit_probe_trig(%x: f64) -> f64 {
    %s = llvm.intr.sin(%x) : (f64) -> f64
    %c = llvm.intr.cos(%x) : (f64) -> f64
    %t = llvm.fdiv %s, %c : f64
    llvm.return %t : f64
  }
  llvm.func @eco_jit_probe_math(%x: f64, %y: f64) -> f64 {
    %p = llvm.intr.pow(%x, %y) : (f64, f64) -> f64
    %l = llvm.intr.log(%p) : (f64) -> f64
    %f = llvm.intr.floor(%l) : (f64) -> f64
    %c = llvm.intr.ceil(%x) : (f64) -> f64
    %r = llvm.fadd %f, %c : f64
    llvm.return %r : f64
  }
  llvm.func @eco_jit_probe_mem(%d: !llvm.ptr, %s: !llvm.ptr, %n: i64) {
    "llvm.intr.memcpy"(%d, %s, %n) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i64) -> ()
    "llvm.intr.memmove"(%d, %s, %n) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i64) -> ()
    %z = llvm.mlir.constant(0 : i8) : i8
    "llvm.intr.memset"(%d, %z, %n) <{isVolatile = false}> : (!llvm.ptr, i8, i64) -> ()
    llvm.return
  }
}
)mlir";

void testLibcallsResolveFromTable() {
    for (unsigned level : {0u, 3u}) {
        Elm::StackMap map;
        std::unique_ptr<eco::EcoJIT> e = makeEngine(map);
        auto linked = linkProbe(*e, kLibcallProbe, "eco_jit_probe_trig", level);
        if (!linked) TEST_FAIL("linking the probe failed: " + llvm::toString(linked.takeError()));
        auto addrs = e->lookupAll({"eco_jit_probe_trig", "eco_jit_probe_math", "eco_jit_probe_mem"});
        if (!addrs) TEST_FAIL("lookup failed: " + llvm::toString(addrs.takeError()));
        auto trig = reinterpret_cast<double (*)(double)>((*addrs)[0]);
        auto math = reinterpret_cast<double (*)(double, double)>((*addrs)[1]);
        auto mem = reinterpret_cast<void (*)(void *, void *, int64_t)>((*addrs)[2]);
        TEST_ASSERT(std::fabs(trig(0.5) - std::tan(0.5)) < 1e-12);
        TEST_ASSERT(math(2.0, 10.0) == std::floor(std::log(1024.0)) + std::ceil(2.0));
        unsigned char dst[16], src[16];
        for (int i = 0; i < 16; ++i) {
            dst[i] = 0xAA;
            src[i] = static_cast<unsigned char>(i + 1);
        }
        mem(dst, src, 16);
        for (unsigned char b : dst) TEST_ASSERT(b == 0);
    }
}

// A module that calls a function no one defines.
const char *kMissingProbe = R"mlir(
module {
  llvm.func @eco_jit_probe_missing(i64) -> i64
  llvm.func @eco_jit_probe_caller(%x: i64) -> i64 {
    %r = llvm.call @eco_jit_probe_missing(%x) : (i64) -> i64
    llvm.return %r : i64
  }
}
)mlir";

// The up-front check names the missing function before anything is linked.
void testUnresolvedNameNamedByExpect() {
    Elm::StackMap map;
    std::unique_ptr<eco::EcoJIT> e = makeEngine(map);
    llvm::Error err = e->expectExternalNames(probeDeclarations(kMissingProbe));
    if (!err) TEST_FAIL("expectExternalNames accepted a module calling a missing name");
    std::string text = llvm::toString(std::move(err));
    if (text.find("eco_jit_probe_missing") == std::string::npos)
        TEST_FAIL("the check does not name the missing symbol: " + text);
}

// Without the check, the link of the object names the missing function and leaves nothing of it
// defined.
void testUnresolvedNameNamedByLink() {
    Elm::StackMap map;
    std::unique_ptr<eco::EcoJIT> e = makeEngine(map);
    auto linked = linkProbe(*e, kMissingProbe, "eco_jit_probe_caller");
    if (linked) TEST_FAIL("the link of an object calling a missing name succeeded");
    std::string text = llvm::toString(linked.takeError());
    if (text.find("eco_jit_probe_missing") == std::string::npos)
        TEST_FAIL("the link error does not name the missing symbol: " + text);
    auto after = e->lookupAll({"eco_jit_probe_caller"});
    if (after) TEST_FAIL("the failed object's symbol is still defined");
    llvm::consumeError(after.takeError());
}

// The per-unit check names a unit's missing name, and only that one.
void testUnresolvedNameNamedByUnitCheck() {
    Elm::StackMap map;
    std::unique_ptr<eco::EcoJIT> e = makeEngine(map);
    llvm::Error err = e->checkUnitSymbols({"eco_alloc_inline_slow", "eco_jit_probe_missing_in_unit"});
    if (!err) TEST_FAIL("checkUnitSymbols accepted a missing name");
    std::string text = llvm::toString(std::move(err));
    if (text.find("eco_jit_probe_missing_in_unit") == std::string::npos ||
        text.find("eco_alloc_inline_slow") != std::string::npos)
        TEST_FAIL("the unit check names the wrong symbols: " + text);
}

// echoSessionErrors writes each session error as it happens, with the prefix.
void testSessionErrorEcho() {
    std::string echoed;
    llvm::raw_string_ostream os(echoed);   // declared before the engine, so it outlives it
    Elm::StackMap map;
    std::unique_ptr<eco::EcoJIT> e = makeEngine(map);
    e->echoSessionErrors("probe: ", os);
    auto linked = linkProbe(*e, kMissingProbe, "eco_jit_probe_caller");
    if (linked) TEST_FAIL("the link of an object calling a missing name succeeded");
    llvm::consumeError(linked.takeError());
    if (echoed.rfind("probe: JIT session error: ", 0) != 0)
        TEST_FAIL("the echo does not start with the prefix: " + echoed);
    if (echoed.find("eco_jit_probe_missing") == std::string::npos)
        TEST_FAIL("the echo does not name the missing symbol: " + echoed);
}

// externalDeclarationNames: used declarations only, without extern_weak ones, markers,
// thread-locals and definitions; and expectExternalNames names those the table lacks.
const char *kDeclarationsProbe = R"mlir(
module {
  llvm.func @eco_jit_probe_used(i64) -> i64
  llvm.func @eco_jit_probe_unused(i64) -> i64
  llvm.func extern_weak @eco_jit_probe_weak(i64) -> i64
  llvm.func @__eco_alloc_inline(i64) -> !llvm.ptr
  llvm.mlir.global external @eco_jit_probe_data() : i64
  llvm.mlir.global external thread_local @eco_jit_probe_tls() : i64
  llvm.func @eco_jit_probe_defined(%x: i64) -> i64 {
    %a = llvm.call @eco_jit_probe_used(%x) : (i64) -> i64
    %b = llvm.call @eco_jit_probe_weak(%a) : (i64) -> i64
    %p = llvm.call @__eco_alloc_inline(%b) : (i64) -> !llvm.ptr
    %d = llvm.mlir.addressof @eco_jit_probe_data : !llvm.ptr
    %t = llvm.mlir.addressof @eco_jit_probe_tls : !llvm.ptr
    %v = llvm.load %d : !llvm.ptr -> i64
    llvm.return %v : i64
  }
}
)mlir";

void testExternalDeclarationNames() {
    const std::vector<std::string> names = probeDeclarations(kDeclarationsProbe);
    std::string got;
    for (const std::string &n : names) got += " " + n;
    if (names != std::vector<std::string>{"eco_jit_probe_data", "eco_jit_probe_used"})
        TEST_FAIL("externalDeclarationNames returned" + got);
    Elm::StackMap map;
    std::unique_ptr<eco::EcoJIT> e = makeEngine(map);
    llvm::Error err = e->expectExternalNames(names);
    if (!err) TEST_FAIL("expectExternalNames accepted a module using missing names");
    std::string text = llvm::toString(std::move(err));
    if (text.find("eco_jit_probe_data") == std::string::npos ||
        text.find("eco_jit_probe_used") == std::string::npos)
        TEST_FAIL("the check does not name both missing symbols: " + text);
}

// Every function EcoRuntime declares, other than the `__eco_*` markers the backend expands before code
// runs and the `llvm.*` intrinsics, must be in the JIT's symbol map. The markers include
// `__eco_alloc_inline`, which RuntimeSymbols.h leaves unmapped on purpose.
void testEveryRuntimeDeclIsMapped() {
    mlir::MLIRContext ctx;
    eco::loadRequiredDialects(ctx);
    ctx.loadDialect<mlir::LLVM::LLVMDialect>();
    mlir::OpBuilder builder(&ctx);
    mlir::ModuleOp module = mlir::ModuleOp::create(builder.getUnknownLoc());
    {
        eco::detail::EcoRuntime runtime(module);
        runtime.materializeAllRuntimeDecls(builder);
    }

    std::set<std::string> mapped;
    for (const std::string& n : eco::runtimeSymbolNames()) mapped.insert(n);

    size_t declared = 0;
    std::string missing;
    for (mlir::LLVM::LLVMFuncOp f : module.getOps<mlir::LLVM::LLVMFuncOp>()) {
        std::string name = f.getName().str();
        if (name.rfind("__eco_", 0) == 0 || name.rfind("llvm.", 0) == 0) continue;
        ++declared;
        if (!mapped.count(name)) missing += (missing.empty() ? "" : ", ") + name;
    }
    module.erase();
    TEST_ASSERT(declared > 100);   // the declarations were really materialized
    if (!missing.empty()) TEST_FAIL("runtime declarations missing from the JIT symbol map: " + missing);
}

}  // namespace

void registerRuntimeSymbolMapTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("RuntimeSymbolMap: every runtime declaration is in the JIT symbol map",
                                testEveryRuntimeDeclIsMapped));
    suite.add(Testing::TestCase("RuntimeSymbolMap: the table covers every JIT prefix group",
                                testTableCoversEveryJitPrefixGroup));
    suite.add(Testing::TestCase("RuntimeSymbolMap: libcalls resolve from the table",
                                testLibcallsResolveFromTable));
    suite.add(Testing::TestCase("RuntimeSymbolMap: expectExternalNames names a missing symbol",
                                testUnresolvedNameNamedByExpect));
    suite.add(Testing::TestCase("RuntimeSymbolMap: a failed link names the missing symbol",
                                testUnresolvedNameNamedByLink));
    suite.add(Testing::TestCase("RuntimeSymbolMap: the per-unit check names the missing symbol",
                                testUnresolvedNameNamedByUnitCheck));
    suite.add(Testing::TestCase("RuntimeSymbolMap: session errors are echoed with the prefix",
                                testSessionErrorEcho));
    suite.add(Testing::TestCase("RuntimeSymbolMap: external declaration names and the pre-check",
                                testExternalDeclarationNames));
}
