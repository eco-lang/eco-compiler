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

/// Initialises LLVM's native target and its assembly printer, which emitting an object needs. Only the first call in
/// the process does the work.
void initNativeTarget() {
    static std::once_flag nativeTarget;
    std::call_once(nativeTarget, [] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
    });
}

/// Compiles `text`, an MLIR module in the LLVM dialect, to an object file and returns its bytes. Fails the test if a
/// step fails.
///
/// The target machine is the one `eco::createEcoTargetMachine` makes for code generation level `level`. LLVM's
/// separate IR optimisation pipeline is not run, so `level` affects only the passes that emit the object.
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

/// Returns what `eco::externalDeclarationNames` gives for `text`, an MLIR module in the LLVM dialect. Fails the test if
/// `text` does not parse.
std::vector<std::string> probeDeclarations(const char *text) {
    mlir::MLIRContext ctx;
    ctx.loadDialect<mlir::LLVM::LLVMDialect>();
    mlir::OwningOpRef<mlir::ModuleOp> module = mlir::parseSourceString<mlir::ModuleOp>(text, &ctx);
    if (!module) TEST_FAIL("the probe module does not parse");
    return eco::externalDeclarationNames(module->getOperation());
}

/// Builds an `EcoJIT` with a code slab of 64 MiB in which the names of the JIT symbol table are defined. Fails the test
/// if it cannot.
///
/// The engine adds its stack maps to `map` instead of the process-wide one. `map` must outlive the engine.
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

/// Compiles `text` as `compileProbe` does at `level`, links the object into `e`, and returns the result of the link.
/// `anchor` must name a symbol that `text` defines.
///
/// A failure to compile fails the test, but a failure to link is returned.
llvm::Expected<eco::jit::JitObject> linkProbe(eco::EcoJIT &e, const char *text, const char *anchor,
                                              unsigned level = 0) {
    return e.linkObject(llvm::MemoryBuffer::getMemBufferCopy(compileProbe(text, level), "probe"),
                        {anchor});
}

/// Checks the names in the JIT symbol table: that none occurs twice, that there are more than 900, that each name of a
/// fixed sample is there, and that none starts with `eco_tl_`, a prefix of thread-local variables of the runtime.
///
/// The sample has functions and two variables from the runtime and kernel archives, the lazy engine's two functions,
/// and some of the libcalls. It has no archive symbol with the prefix `elm_` or `Eco_Runtime_`, although the table
/// takes in both.
void testTableCoversEveryJitPrefixGroup() {
    std::set<std::string> names;
    const std::vector<std::string> all = eco::runtimeSymbolNames();
    for (const std::string &n : all) names.insert(n);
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

/// A module whose three functions use LLVM intrinsics for sine and cosine, for power, logarithm, floor and ceiling, and
/// for copying, moving and setting memory.
///
/// LLVM chooses how to carry out each intrinsic: by calling a library function, or with instructions of the target.
/// The length in `eco_jit_probe_mem` is an argument, so its value is not known when the module is compiled.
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

/// Checks that the object of `kLibcallProbe` links in an engine that was given no names but those of the JIT
/// symbol table, and that its functions give the expected results, at code generation levels 0 and 3.
///
/// It does not check which library functions the object calls. For x86-64, LLVM uses instructions for floor and
/// ceiling, so this test does not use the table's entries `floor` and `ceil`. The memory function ends by setting all
/// of `dst` to zero, so the check of `dst` does not show that the copy and the move before it worked.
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

/// A module whose function `eco_jit_probe_caller` calls `eco_jit_probe_missing`, which neither the module nor the JIT
/// symbol table defines.
const char *kMissingProbe = R"mlir(
module {
  llvm.func @eco_jit_probe_missing(i64) -> i64
  llvm.func @eco_jit_probe_caller(%x: i64) -> i64 {
    %r = llvm.call @eco_jit_probe_missing(%x) : (i64) -> i64
    llvm.return %r : i64
  }
}
)mlir";

/// Checks that `EcoJIT::expectExternalNames`, given the external names of `kMissingProbe`, returns an error that
/// contains the missing function's name. Nothing is linked.
void testUnresolvedNameNamedByExpect() {
    Elm::StackMap map;
    std::unique_ptr<eco::EcoJIT> e = makeEngine(map);
    llvm::Error err = e->expectExternalNames(probeDeclarations(kMissingProbe));
    if (!err) TEST_FAIL("expectExternalNames accepted a module calling a missing name");
    std::string text = llvm::toString(std::move(err));
    if (text.find("eco_jit_probe_missing") == std::string::npos)
        TEST_FAIL("the check does not name the missing symbol: " + text);
}

/// Checks that linking `kMissingProbe`, with no check of its names beforehand, fails with an error that contains the
/// missing function's name, and that looking up the object's own function fails afterwards.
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

/// Checks that `EcoJIT::checkUnitSymbols`, given one name that is in the table and one that is not, returns an error
/// that contains the second and not the first.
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

/// Checks that after `EcoJIT::echoSessionErrors` a failed link writes to the given stream. The text must start with the
/// given prefix and `JIT session error: `, and contain the missing function's name.
void testSessionErrorEcho() {
    std::string echoed;
    llvm::raw_string_ostream os(echoed);   // Declared before the engine, which must not outlive it.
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

/// A module for testing some of the kinds of symbol that `eco::externalDeclarationNames` leaves out. It declares an
/// ordinary function and variable, an unused function, an `extern_weak` function, a marker (a function whose calls the
/// back end replaces with code) and a thread-local variable, and defines one function, which uses all of these but the
/// unused one.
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

/// Checks that `eco::externalDeclarationNames` returns exactly the ordinary variable and the ordinary used function of
/// `kDeclarationsProbe`, in name order, and that `EcoJIT::expectExternalNames`, given those two, returns an error
/// that contains both.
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

/// Checks that the JIT symbol table has the name of each function that `EcoRuntime::materializeAllRuntimeDecls`
/// declares. If more than 100 names were checked and some are missing, the failure lists all of those.
///
/// Two kinds of name are skipped, because no address is needed for them. Those that start with `__eco_` are markers,
/// which the back end replaces with code, and those that start with `llvm.` are intrinsics.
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
    TEST_ASSERT(declared > 100);   // With too few declarations, the loop above would check little.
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
