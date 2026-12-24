// Code compiled by Eco's JIT finds library functions by name in a hand-written list, `kLibcSymbols`. LLVM can call
// functions that no module names, such as `memcpy` for a copy, and a gap in the list might show only when a program
// that needs the missing name is run. This program looks for such gaps during the build.
//
// It rests on LLVM intrinsics, operations built into LLVM such as `llvm.sin` and `llvm.memcpy`. LLVM turns most
// intrinsics into machine instructions or into a library call, a libcall, and the choice can depend on the platform,
// the processor and the optimisation level. The program therefore compiles one sample module, which uses intrinsics
// that Eco's lowering, the translation of Eco's own operations to LLVM's, creates, in several configurations.
// Whatever name an object file leaves undefined must be in the list.
//
// The sample stands for real programs only in part. Eco's own LLVM passes are not run on it, and it does not call the
// library functions that the lowering calls by name, such as `atan2`. It also lacks some intrinsics that the lowering
// creates only indirectly, such as `llvm.smin`, which MLIR's own conversions make from another operation.
//
// The build runs the program whenever the program or the list has been rebuilt, before it links `EcoJitSymbols`, the
// library that holds the list. A separate check, `test/scripts/check-jit-libcall-probe.sh`, reads this file and
// verifies that the sample covers each intrinsic operation of MLIR's LLVM dialect that the C++ files under
// `runtime/src/codegen` name.
#include "JitSymbolTable.h"

#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"

#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

/// The sample module, as LLVM assembly text.
///
/// `check-jit-libcall-probe.sh` reads the `probe-op` lines at its top. Each gives the name of an MLIR operation class
/// and the intrinsic it stands for, which a function below must call, or `-` if it produces no machine code. When the
/// C++ files under `runtime/src/codegen` name another such operation class, it needs a line here, and a call unless
/// the line has `-`.
///
/// Some functions are variants, in case LLVM makes a different call for them: `pow` with a constant argument, a sine
/// and a cosine of the same number, copies and fills of a large constant size, and a loop that copies memory.
const char *kProbeIR = R"ir(
; probe-op: SinOp llvm.sin
; probe-op: CosOp llvm.cos
; probe-op: PowOp llvm.pow
; probe-op: LogOp llvm.log
; probe-op: FFloorOp llvm.floor
; probe-op: FCeilOp llvm.ceil
; probe-op: SqrtOp llvm.sqrt
; probe-op: FAbsOp llvm.fabs
; probe-op: CtPopOp llvm.ctpop
; probe-op: MemcpyOp llvm.memcpy
; probe-op: MemsetOp llvm.memset
; probe-op: ByteSwapOp llvm.bswap
; probe-op: MaximumOp llvm.maximum
; probe-op: MinimumOp llvm.minimum
; probe-op: PtrMaskOp llvm.ptrmask
; probe-op: NoAliasScopeDeclOp - (emits no machine code)
define double @probe_sin(double %x) { %r = call double @llvm.sin.f64(double %x)
  ret double %r }
define double @probe_cos(double %x) { %r = call double @llvm.cos.f64(double %x)
  ret double %r }
define double @probe_tan(double %x) {
  %s = call double @llvm.sin.f64(double %x)
  %c = call double @llvm.cos.f64(double %x)
  %r = fdiv double %s, %c
  ret double %r }
define double @probe_pow(double %x, double %y) { %r = call double @llvm.pow.f64(double %x, double %y)
  ret double %r }
define double @probe_pow2(double %y) { %r = call double @llvm.pow.f64(double 2.0, double %y)
  ret double %r }
define double @probe_pow10(double %y) { %r = call double @llvm.pow.f64(double 10.0, double %y)
  ret double %r }
define double @probe_powhalf(double %x) { %r = call double @llvm.pow.f64(double %x, double 0.5)
  ret double %r }
define double @probe_log(double %x) { %r = call double @llvm.log.f64(double %x)
  ret double %r }
define double @probe_floor(double %x) { %r = call double @llvm.floor.f64(double %x)
  ret double %r }
define double @probe_ceil(double %x) { %r = call double @llvm.ceil.f64(double %x)
  ret double %r }
define double @probe_sqrt(double %x) { %r = call double @llvm.sqrt.f64(double %x)
  ret double %r }
define double @probe_fabs(double %x) { %r = call double @llvm.fabs.f64(double %x)
  ret double %r }
define double @probe_max(double %x, double %y) { %r = call double @llvm.maximum.f64(double %x, double %y)
  ret double %r }
define double @probe_min(double %x, double %y) { %r = call double @llvm.minimum.f64(double %x, double %y)
  ret double %r }
define i64 @probe_ctpop(i64 %x) { %r = call i64 @llvm.ctpop.i64(i64 %x)
  ret i64 %r }
define i32 @probe_ctpop32(i32 %x) { %r = call i32 @llvm.ctpop.i32(i32 %x)
  ret i32 %r }
define i64 @probe_bswap(i64 %x) { %r = call i64 @llvm.bswap.i64(i64 %x)
  ret i64 %r }
define ptr @probe_ptrmask(ptr %p) { %r = call ptr @llvm.ptrmask.p0.i64(ptr %p, i64 -8)
  ret ptr %r }
define void @probe_memcpy(ptr %d, ptr %s, i64 %n) {
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 %n, i1 false)
  ret void }
define void @probe_memcpy_big(ptr %d, ptr %s) {
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 65536, i1 false)
  ret void }
define void @probe_memset(ptr %d, i8 %v, i64 %n) {
  call void @llvm.memset.p0.i64(ptr %d, i8 %v, i64 %n, i1 false)
  ret void }
define void @probe_memset_big(ptr %d) {
  call void @llvm.memset.p0.i64(ptr %d, i8 0, i64 65536, i1 false)
  ret void }
define void @probe_copy_loop(ptr %d, ptr %s, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %done, label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %ps = getelementptr i64, ptr %s, i64 %i
  %v = load i64, ptr %ps
  %pd = getelementptr i64, ptr %d, i64 %i
  store i64 %v, ptr %pd
  %i1 = add i64 %i, 1
  %c = icmp eq i64 %i1, %n
  br i1 %c, label %done, label %loop
done:
  ret void }
declare double @llvm.sin.f64(double)
declare double @llvm.cos.f64(double)
declare double @llvm.pow.f64(double, double)
declare double @llvm.log.f64(double)
declare double @llvm.floor.f64(double)
declare double @llvm.ceil.f64(double)
declare double @llvm.sqrt.f64(double)
declare double @llvm.fabs.f64(double)
declare double @llvm.maximum.f64(double, double)
declare double @llvm.minimum.f64(double, double)
declare i64 @llvm.ctpop.i64(i64)
declare i32 @llvm.ctpop.i32(i32)
declare i64 @llvm.bswap.i64(i64)
declare ptr @llvm.ptrmask.p0.i64(ptr, i64)
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)
)ir";

/// One way to compile the sample.
struct Config {
    std::string triple, cpu;
    unsigned level;   ///< The optimisation level, 0 to 3, of both the IR passes and the code generator.
};

/// Returns the configurations to try: each combination of a target triple, a processor and a level from 0 to 3. A
/// target triple is a text that names a processor family, an operating system and its conventions.
///
/// The triples and the named processors are fixed for the platform this program is built for. The processor of the
/// machine it runs on is added to them as one more sample, so a configuration can appear twice. The JIT itself
/// compiles for one fixed processor, `kEcoTargetCPU`.
std::vector<Config> configs() {
    std::vector<std::string> triples, cpus;
#if defined(__APPLE__)
    triples = {"arm64-apple-macosx11.0.0"};
    cpus = {"generic", "apple-m1"};
#elif defined(_WIN32)
    triples = {"x86_64-pc-windows-msvc"};
    cpus = {"x86-64", "x86-64-v2", "x86-64-v3"};
#else
    triples = {"x86_64-unknown-linux-gnu", "x86_64-unknown-linux-musl"};
    cpus = {"x86-64", "x86-64-v2", "x86-64-v3"};
#endif
    cpus.push_back(llvm::sys::getHostCPUName().str());
    std::vector<Config> out;
    for (const auto &t : triples)
        for (const auto &c : cpus)
            for (unsigned l = 0; l <= 3; ++l) out.push_back({t, c, l});
    return out;
}

/// Compiles the sample for `c` and returns the names that the object file refers to but does not define.
///
/// The names are as written in C, without the underscore that Mach-O puts before them. Fails if the sample does not
/// parse, if LLVM has no code generator for the triple, or if the object cannot be emitted or read.
llvm::Expected<std::set<std::string>> undefinedSymbols(const Config &c) {
    llvm::LLVMContext ctx;
    llvm::SMDiagnostic diag;
    std::unique_ptr<llvm::Module> m = llvm::parseAssemblyString(kProbeIR, diag, ctx);
    if (!m) {
        std::string s;
        llvm::raw_string_ostream os(s);
        diag.print("probe", os);
        return llvm::createStringError(llvm::inconvertibleErrorCode(), "probe IR: " + s);
    }
    llvm::Triple triple(c.triple);
    std::string err;
    const llvm::Target *target = llvm::TargetRegistry::lookupTarget(triple, err);
    if (!target) return llvm::createStringError(llvm::inconvertibleErrorCode(), err);
    static const llvm::CodeGenOptLevel kCg[] = {
        llvm::CodeGenOptLevel::None, llvm::CodeGenOptLevel::Less,
        llvm::CodeGenOptLevel::Default, llvm::CodeGenOptLevel::Aggressive};
    std::unique_ptr<llvm::TargetMachine> tm(target->createTargetMachine(
        triple, c.cpu, "", llvm::TargetOptions(), llvm::Reloc::PIC_, std::nullopt,
        kCg[c.level]));
    if (!tm) return llvm::createStringError(llvm::inconvertibleErrorCode(), "no target machine");
    m->setTargetTriple(triple);
    m->setDataLayout(tm->createDataLayout());

    // LLVM's standard pipelines with their default settings. `EcoBackend` can run the same ones, but with vectorisation
    // turned off and one pass skipped.
    {
        llvm::LoopAnalysisManager lam;
        llvm::FunctionAnalysisManager fam;
        llvm::CGSCCAnalysisManager cgam;
        llvm::ModuleAnalysisManager mam;
        llvm::PassBuilder pb(tm.get());
        pb.registerModuleAnalyses(mam);
        pb.registerCGSCCAnalyses(cgam);
        pb.registerFunctionAnalyses(fam);
        pb.registerLoopAnalyses(lam);
        pb.crossRegisterProxies(lam, fam, cgam, mam);
        static const llvm::OptimizationLevel kOl[] = {
            llvm::OptimizationLevel::O0, llvm::OptimizationLevel::O1,
            llvm::OptimizationLevel::O2, llvm::OptimizationLevel::O3};
        llvm::ModulePassManager mpm = c.level == 0
            ? pb.buildO0DefaultPipeline(llvm::OptimizationLevel::O0)
            : pb.buildPerModuleDefaultPipeline(kOl[c.level]);
        mpm.run(*m, mam);
    }

    llvm::SmallVector<char, 0> buf;
    {
        llvm::raw_svector_ostream os(buf);
        llvm::legacy::PassManager pm;
        if (tm->addPassesToEmitFile(pm, os, nullptr, llvm::CodeGenFileType::ObjectFile))
            return llvm::createStringError(llvm::inconvertibleErrorCode(), "cannot emit objects");
        pm.run(*m);
    }
    auto obj = llvm::object::ObjectFile::createObjectFile(
        llvm::MemoryBufferRef(llvm::StringRef(buf.data(), buf.size()), "probe.o"));
    if (!obj) return obj.takeError();
    std::set<std::string> out;
    for (const llvm::object::SymbolRef &sym : (*obj)->symbols()) {
        auto flags = sym.getFlags();
        if (!flags) return flags.takeError();
        if (!(*flags & llvm::object::SymbolRef::SF_Undefined)) continue;
        auto name = sym.getName();
        if (!name) return name.takeError();
        llvm::StringRef n = *name;
        if ((*obj)->isMachO()) n.consume_front("_");
        if (!n.empty()) out.insert(n.str());
    }
    return out;
}

} // namespace

/// Compiles the sample in every configuration and compares the undefined names with `kLibcSymbols`.
///
/// Returns 0 if all of them are listed, and prints them. Returns 1 if any is missing, after writing each missing name
/// to standard error with the first configuration that needs it. A configuration that cannot be compiled also gives 1,
/// and ends the run at once, without a report of names found missing before it.
int main() {
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
    std::set<std::string> listed;
    for (std::size_t i = 0; i < eco::jit::kLibcSymbolCount; ++i)
        listed.insert(eco::jit::kLibcSymbols[i].name);

    std::map<std::string, std::vector<std::string>> missing;   // By name, the configurations that need it.
    std::set<std::string> seen;
    std::size_t n = 0;
    for (const Config &c : configs()) {
        auto syms = undefinedSymbols(c);
        if (!syms) {
            std::fprintf(stderr, "eco-jit-libcall-probe: %s %s O%u: %s\n", c.triple.c_str(),
                         c.cpu.c_str(), c.level, llvm::toString(syms.takeError()).c_str());
            return 1;
        }
        ++n;
        for (const std::string &s : *syms) {
            seen.insert(s);
            if (!listed.count(s))
                missing[s].push_back(c.triple + " " + c.cpu + " O" + std::to_string(c.level));
        }
    }
    if (!missing.empty()) {
        std::fprintf(stderr, "eco-jit-libcall-probe: LLVM emits calls to functions missing from "
                             "runtime/src/codegen/JitLibcSymbols.cpp:\n");
        for (const auto &[name, where] : missing)
            std::fprintf(stderr, "  %s (%zu configurations, first: %s)\n", name.c_str(),
                         where.size(), where.front().c_str());
        return 1;
    }
    std::string list;
    for (const std::string &s : seen) list += " " + s;
    std::printf("eco-jit-libcall-probe: %zu configurations, libcalls seen:%s; all listed\n", n,
                list.c_str());
    return 0;
}
