//===- EcoNativeDriver.cpp - MLIR-to-native library implementation -------===//
//
// There are two routes from MLIR to object files, and `pipelineFromMlirModule` chooses between
// them once the Eco pipeline has run. If the output may be partitioned and
// `mlirSplitPartitionCount` asks for more than one partition, `lowerMlirSplit` cuts up the MLIR
// module and translates and lowers the partitions on worker threads. Otherwise the whole module
// is translated to LLVM IR here and goes to `runEcoBackend`, which may still split an
// executable as LLVM IR.
//
// Most of this file builds linker command lines, separately for each platform. On Linux the
// line also depends on the *link profile*, which is the choice of C library, linker and kind of
// output that the inputs and flags must agree with.
//
// Several of the flags are there for two things that a linker may otherwise leave out. One is the
// stack map section (`.llvm_stackmaps` in ELF), which nothing in the link refers to and from which
// the collector finds the roots on the stack. The other is archive members that no ordinary
// reference makes the linker take.
//
// The end of the file defines the two functions of `EcoNativeAPI.h` that build native output.
//
//===----------------------------------------------------------------------===//

#include "EcoNativeDriver.h"
#include <cstdlib>
#include <cstring>
#include <optional>
#include "EcoNativeAPI.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlow.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/Func/Extensions/AllExtensions.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/SCF/IR/SCF.h"

#include "mlir/IR/AsmState.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/IR/Verifier.h"

#include "mlir/Parser/Parser.h"
#include "mlir/Pass/Pass.h"
#include "mlir/Pass/PassManager.h"

#include "mlir/Support/FileUtilities.h"

#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Export.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Target/TargetOptions.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/SubtargetFeature.h"

#include "EcoBackend.h"
#include "dialect/EcoDialect.h"
#include "EcoPipeline.h"
#include "EcoProgramModule.h"
#include "EcoSplit.h"
#include "LoweringStats.h"
#include "Passes.h"
#include "Passes/EcoSymbolGraph.h"

#include "eco/EcoBootConfig.h"

#include <deque>
#include <string_view>

namespace eco {
void linkEcoGCStrategy();
} // namespace eco

namespace {

/// An object whose constructor calls `eco::linkEcoGCStrategy`, so that a program linking this
/// file from a static library also links the file that registers Eco's GC strategy with LLVM.
struct EcoGCStrategyLibLinker {
    /// Calls `eco::linkEcoGCStrategy`.
    EcoGCStrategyLibLinker() { eco::linkEcoGCStrategy(); }
} ecoGCStrategyLibLinker;

using namespace mlir;

/// Loads the program in the main buffer of `sourceMgr` as a verified module in `context`, which
/// must outlive it. Prints an error and returns null on failure.
OwningOpRef<ModuleOp> loadMLIRFromSourceMgr(MLIRContext &context,
                                             llvm::SourceMgr &sourceMgr) {
    auto module = eco::loadProgramModule(sourceMgr, &context);
    if (!module)
        llvm::errs() << "Error: Failed to parse MLIR\n";
    return module;
}

/// Lowers `module` in place from the Eco dialect to the LLVM dialect. Returns 0 on success and
/// 1 on failure. `stats` may be null.
///
/// `capClosedWorld` says that only `main` and `__eco_init_globals` are used from outside the
/// module, so that what they cannot reach may be erased. It must equal the
/// `EcoBackendJob::capClosedWorld` that the module is later lowered with.
int runPipeline(ModuleOp module, eco::LoweringStats *stats,
                bool capClosedWorld) {
    // The last argument of `runEcoToLLVMPipeline`, which applies MLIR's pass-manager
    // command-line options, is left false: those options are not registered in every program
    // that links this library.
    eco::EcoPipelineOptions pipeOpts;
    if (capClosedWorld) {
        pipeOpts = eco::closedWorldPipelineOptions();
        pipeOpts.memory = eco::MemoryPasses::forExecutable();
    }
    if (failed(eco::runEcoToLLVMPipeline(module, pipeOpts, stats)))
        return 1;
    return 0;
}

/// Translates `module` to an LLVM module in `llvmContext`, which must outlive the result, and
/// renames its `main` to `eco_main`. Prints an error and returns null on failure.
std::unique_ptr<llvm::Module>
translateToLLVMIR(ModuleOp module, llvm::LLVMContext &llvmContext) {
    registerBuiltinDialectTranslation(*module->getContext());
    registerLLVMDialectTranslation(*module->getContext());

    // LLVM's verifier over the whole module costs time that grows with the program, so only
    // validation builds run it.
#ifdef ECO_LOWERING_VALIDATION
    constexpr bool kDisableLLVMVerify = false;
#else
    constexpr bool kDisableLLVMVerify = true;
#endif
    auto llvmModule = translateModuleToLLVMIR(
        module, llvmContext, "LLVMDialectModule", kDisableLLVMVerify);
    if (!llvmModule) {
        llvm::errs() << "Error: Failed to translate MLIR to LLVM IR\n";
        return nullptr;
    }

    // In an executable, C's `main` comes from the entry library, so the program's own needs
    // another name. The rename is made for every kind of output.
    if (auto *mainFn = llvmModule->getFunction("main"))
        mainFn->setName("eco_main");

    return llvmModule;
}

/// Returns whether `path` ends with `suffix`, compared case-sensitively.
bool pathEndsWith(const std::string &path, const char *suffix) {
    size_t n = std::strlen(suffix);
    return path.size() >= n &&
           path.compare(path.size() - n, n, suffix) == 0;
}

/// Lowers `module` and writes the kind of output that the extension of `outputPath` asks for.
/// Returns 0 on success and 1 on failure.
///
/// The MLIRContext of `module` must outlive the call. The module itself is freed before the
/// linker runs.
int pipelineFromMlirModule(OwningOpRef<ModuleOp> module,
                           const std::string &outputPath,
                           const eco::EcoNativeOptions &opts) {
#ifdef ECO_LOWERING_VALIDATION
    // The module was already verified when it was loaded, so only validation builds repeat it.
    if (failed(verify(*module))) {
        llvm::errs() << "Error: Module verification failed\n";
        return 1;
    }
#endif

    {
        std::unique_ptr<eco::LoweringStats::Scope> scope;
        if (opts.stats)
            scope = std::make_unique<eco::LoweringStats::Scope>(
                *opts.stats, "MLIR lowering pipeline");
        const bool capClosedWorld = !pathEndsWith(outputPath, ".o") &&
                                    !pathEndsWith(outputPath, ".so") &&
                                    !pathEndsWith(outputPath, ".node");
        if (runPipeline(*module, opts.stats, capClosedWorld) != 0)
            return 1;
    }

    // The first route: partition in MLIR. An object file is eligible where its partitions can
    // be joined again into the one file asked for.
    {
        const bool objOnly = pathEndsWith(outputPath, ".o");
        const bool shared = pathEndsWith(outputPath, ".so") ||
                            pathEndsWith(outputPath, ".node");
        eco::EcoBackendJob job;
        job.kind = eco::BackendKind::EmitObjectFile;
        job.optLevel = opts.optLevel > 0
                           ? static_cast<llvm::CodeGenOptLevel>(
                                 std::min(opts.optLevel, 3u))
                           : llvm::CodeGenOptLevel::None;
        job.needsFramePointerAttr = true;
        job.preRS4GCDumpPath = opts.preRS4GCDumpPath;
        job.postRS4GCDumpPath = opts.postRS4GCDumpPath;
        job.splitCodegen = opts.splitCodegen;
        job.splitEligible = !shared && (!objOnly || eco::kCanRelocatableLink);
        job.capClosedWorld = !objOnly && !shared;
        job.parallelOpt = opts.parallelOpt == 1   ? eco::ParallelOpt::Dev
                          : opts.parallelOpt == 2 ? eco::ParallelOpt::Cgu
                                                  : eco::ParallelOpt::None;
        job.stats = opts.stats;
        const unsigned parts =
            job.splitEligible ? eco::mlirSplitPartitionCount(*module, job) : 1;
        if (parts > 1) {
            llvm::SmallString<256> tempObjPath;
            if (auto ec = llvm::sys::fs::createTemporaryFile(
                    "eco-driver", "o", tempObjPath)) {
                llvm::errs() << "Error: Could not create temp object file: "
                             << ec.message() << "\n";
                return 1;
            }
            job.objectFilePath = std::string(tempObjPath);
            eco::EcoBackendResult backendResult;
            {
                std::unique_ptr<eco::LoweringStats::Scope> scope;
                if (opts.stats)
                    scope = std::make_unique<eco::LoweringStats::Scope>(
                        *opts.stats,
                        "LLVM backend (EcoSplit: translate + lower per "
                        "partition)");
                if (auto err = eco::lowerMlirSplit(*module, job, parts,
                                                   &backendResult)) {
                    llvm::errs() << "Error: backend pipeline failed: "
                                 << llvm::toString(std::move(err)) << "\n";
                    llvm::sys::fs::remove(job.objectFilePath);
                    return 1;
                }
            }
            module = nullptr;
            int rc;
            if (objOnly) {
                std::unique_ptr<eco::LoweringStats::Scope> scope;
                if (opts.stats)
                    scope = std::make_unique<eco::LoweringStats::Scope>(
                        *opts.stats, "Relocatable link (ld -r)");
                rc = eco::relocatableLink(backendResult.objectFiles, outputPath);
                for (const std::string &f : backendResult.objectFiles)
                    llvm::sys::fs::remove(f);
            } else {
                std::unique_ptr<eco::LoweringStats::Scope> scope;
                if (opts.stats)
                    scope = std::make_unique<eco::LoweringStats::Scope>(
                        *opts.stats, "Link (system ld)");
                rc = eco::linkExecutable(backendResult.objectFiles, outputPath,
                                         opts, shared);
            }
            llvm::sys::fs::remove(job.objectFilePath);
            for (auto &f : backendResult.ownedTempFiles)
                llvm::sys::fs::remove(f);
            return rc;
        }
    }

    llvm::LLVMContext llvmContext;
    std::unique_ptr<llvm::Module> llvmModule;
    // When `ECO_REACH_VALIDATE` asks for the check: which functions have their address taken
    // according to MLIR. For an executable whose unreachable code was removed in MLIR, this is
    // compared with LLVM's answer below.
    llvm::StringMap<bool> reachTaken;
    {
        std::unique_ptr<eco::LoweringStats::Scope> scope;
        if (opts.stats)
            scope = std::make_unique<eco::LoweringStats::Scope>(
                *opts.stats, "MLIR -> LLVM IR translation");
        if (const char *e = ::getenv("ECO_REACH_VALIDATE"); e && *e && *e != '0')
            reachTaken = eco::symgraph::addressTakenByName(*module);
        llvmModule = translateToLLVMIR(*module, llvmContext);
        if (!llvmModule)
            return 1;
    }

    // Nothing below reads MLIR, so the operations are freed before the backend runs. The
    // MLIRContext and the source buffer belong to the caller.
    module = nullptr;

    const bool emitObjOnly = pathEndsWith(outputPath, ".o");
    const bool sharedLib = pathEndsWith(outputPath, ".so") ||
                           pathEndsWith(outputPath, ".node");

    // The Node.js addon code declares `__eco_root_module` as a weak symbol and names its
    // `Elm.<RootModule>` export after it, or `Main` without it. Only a shared library gets the
    // symbol: an executable has no use for it, and any reachability pass over the MLIR has already
    // run without seeing it.
    if (!opts.rootModule.empty() && sharedLib) {
        auto *init = llvm::ConstantDataArray::getString(
            llvmContext, opts.rootModule, /*AddNull=*/true);
        auto *strGV = new llvm::GlobalVariable(
            *llvmModule, init->getType(), /*isConstant=*/true,
            llvm::GlobalValue::PrivateLinkage, init, "__eco_root_module_str");
        new llvm::GlobalVariable(
            *llvmModule, llvm::PointerType::get(llvmContext, 0),
            /*isConstant=*/true, llvm::GlobalValue::ExternalLinkage, strGV,
            "__eco_root_module");
    }

    std::unique_ptr<llvm::TargetMachine> tm;
    {
        std::unique_ptr<eco::LoweringStats::Scope> scope;
        if (opts.stats)
            scope = std::make_unique<eco::LoweringStats::Scope>(
                *opts.stats, "TargetMachine init");
        tm = eco::createEcoTargetMachine(*llvmModule, opts.optLevel);
        if (!tm)
            return 1;
    }

    // An executable drops what `main` and the global initializer cannot reach. When a pass has
    // already done that in MLIR, all that is left is to clear what the translation left behind.
    // In an object file or a shared library, code outside the module may use any symbol, so this
    // step is skipped.
    if (!emitObjOnly && !sharedLib && eco::hasReachabilityStamp(*llvmModule)) {
        std::unique_ptr<eco::LoweringStats::Scope> scope;
        if (opts.stats)
            scope = std::make_unique<eco::LoweringStats::Scope>(
                *opts.stats, "Reachability finish (serial)");
        if (auto err = eco::finishReachability(
                *llvmModule, {"eco_main", "__eco_init_globals"})) {
            llvm::errs() << "Error: " << llvm::toString(std::move(err)) << "\n";
            return 1;
        }
        if (!reachTaken.empty())
            if (auto err = eco::checkAddressTaken(*llvmModule, reachTaken)) {
                llvm::errs() << "Error: " << llvm::toString(std::move(err))
                             << "\n";
                return 1;
            }
    } else if (!emitObjOnly && !sharedLib) {
        std::unique_ptr<eco::LoweringStats::Scope> scope;
        if (opts.stats)
            scope = std::make_unique<eco::LoweringStats::Scope>(
                *opts.stats, "Internalize + GlobalDCE");
        eco::internalizeAndDCEForExecutable(*llvmModule);
    }

    // An object file is written straight to `outputPath`. For anything else the backend writes a
    // temporary one, and more of them if it splits the module.
    std::string objFile;
    if (emitObjOnly) {
        objFile = outputPath;
    } else {
        llvm::SmallString<256> tempObjPath;
        if (auto ec = llvm::sys::fs::createTemporaryFile("eco-driver", "o",
                                                         tempObjPath)) {
            llvm::errs() << "Error: Could not create temp object file: "
                         << ec.message() << "\n";
            return 1;
        }
        objFile = std::string(tempObjPath);
    }

    // The second route may still split an executable, and the backend decides that. Nothing
    // here would join the parts of an object file, so that is not eligible.
    eco::EcoBackendResult backendResult;
    {
        std::unique_ptr<eco::LoweringStats::Scope> scope;
        if (opts.stats)
            scope = std::make_unique<eco::LoweringStats::Scope>(
                *opts.stats,
                "LLVM backend (RS4GC + opt + object emission)");
        llvm::errs() << "[eco-native::pipeline] runEcoBackend begin\n";
        eco::EcoBackendJob job;
        job.kind = eco::BackendKind::EmitObjectFile;
        job.tm = tm.get();
        job.optLevel = opts.optLevel > 0
                           ? static_cast<llvm::CodeGenOptLevel>(
                                 std::min(opts.optLevel, 3u))
                           : llvm::CodeGenOptLevel::None;
        job.needsFramePointerAttr = true;
        job.preRS4GCDumpPath = opts.preRS4GCDumpPath;
        job.postRS4GCDumpPath = opts.postRS4GCDumpPath;
        job.objectFilePath = objFile;
        job.splitCodegen = opts.splitCodegen;
        job.splitEligible = !emitObjOnly && !sharedLib;
        job.capClosedWorld = !emitObjOnly && !sharedLib;
        job.parallelOpt = opts.parallelOpt == 1   ? eco::ParallelOpt::Dev
                          : opts.parallelOpt == 2 ? eco::ParallelOpt::Cgu
                                                  : eco::ParallelOpt::None;
        job.stats = opts.stats;
        if (auto err = eco::runEcoBackend(*llvmModule, job, &backendResult)) {
            llvm::errs() << "Error: backend pipeline failed: " << llvm::toString(std::move(err)) << "\n";
            llvm::sys::fs::remove(objFile);
            return 1;
        }
    }

    if (emitObjOnly)
        return 0;

    int rc;
    {
        std::unique_ptr<eco::LoweringStats::Scope> scope;
        if (opts.stats)
            scope = std::make_unique<eco::LoweringStats::Scope>(
                *opts.stats, "Link (system ld)");
        rc = eco::linkExecutable(backendResult.objectFiles, outputPath, opts,
                                 sharedLib);
    }

    llvm::sys::fs::remove(objFile);
    for (auto &f : backendResult.ownedTempFiles)
        llvm::sys::fs::remove(f);
    return rc;
}

} // namespace

namespace eco {

void initializeLLVMNativeTarget() {
    static bool inited = false;
    if (inited)
        return;
    inited = true;
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
    llvm::InitializeNativeTargetAsmParser();
    eco::setDefaultCodegenOptions();
}

int compileMlirFileToExecutable(const std::string &mlirPath,
                                const std::string &outputPath,
                                const EcoNativeOptions &opts) {
    initializeLLVMNativeTarget();

    DialectRegistry registry;
    eco::registerRequiredDialects(registry);

    MLIRContext context(registry);
#if defined(_WIN32)
    // On Windows the context runs without a thread pool. As a consequence `mlirSplitPartitionCount`
    // returns 1, so the module is never split in MLIR there.
    context.disableMultithreading();
#endif
    eco::loadRequiredDialects(context);
    context.allowUnregisteredDialects();

    std::string errorMessage;
    auto inputFile = openInputFile(mlirPath, &errorMessage);
    if (!inputFile) {
        llvm::errs() << "Error: " << errorMessage << "\n";
        return 1;
    }

    llvm::SourceMgr sourceMgr;
    sourceMgr.AddNewSourceBuffer(std::move(inputFile), llvm::SMLoc());

    OwningOpRef<ModuleOp> module;
    {
        std::unique_ptr<eco::LoweringStats::Scope> scope;
        if (opts.stats)
            scope = std::make_unique<eco::LoweringStats::Scope>(
                *opts.stats, "MLIR parse + verify");
        module = loadMLIRFromSourceMgr(context, sourceMgr);
        if (!module)
            return 1;
    }

    return pipelineFromMlirModule(std::move(module), outputPath, opts);
}

int compileMlirBytesToExecutable(const char *mlirBytes, size_t mlirLen,
                                  const std::string &outputPath,
                                  const EcoNativeOptions &opts) {
    initializeLLVMNativeTarget();

    DialectRegistry registry;
    eco::registerRequiredDialects(registry);

    MLIRContext context(registry);
#if defined(_WIN32)
    // As in `compileMlirFileToExecutable`, there is no thread pool on Windows.
    context.disableMultithreading();
#endif
    eco::loadRequiredDialects(context);
    context.allowUnregisteredDialects();

    auto buffer = llvm::MemoryBuffer::getMemBuffer(
        llvm::StringRef(mlirBytes, mlirLen), "<in-memory MLIR>",
        /*RequiresNullTerminator=*/false);

    llvm::SourceMgr sourceMgr;
    sourceMgr.AddNewSourceBuffer(std::move(buffer), llvm::SMLoc());

    OwningOpRef<ModuleOp> module;
    {
        std::unique_ptr<eco::LoweringStats::Scope> scope;
        if (opts.stats)
            scope = std::make_unique<eco::LoweringStats::Scope>(
                *opts.stats, "MLIR parse + verify");
        module = loadMLIRFromSourceMgr(context, sourceMgr);
        if (!module)
            return 1;
    }

    return pipelineFromMlirModule(std::move(module), outputPath, opts);
}

#if defined(__APPLE__)
/// Runs `/usr/bin/xcrun` with `xcrunArgs` and returns its standard output without trailing
/// whitespace, or an empty string on any failure. What it writes to standard error is discarded.
static std::string runXcrun(llvm::ArrayRef<llvm::StringRef> xcrunArgs) {
    llvm::SmallString<128> outPath;
    if (llvm::sys::fs::createTemporaryFile("eco-xcrun", "txt", outPath))
        return "";
    llvm::FileRemover removeOut(outPath);

    llvm::SmallVector<llvm::StringRef> args{"/usr/bin/xcrun"};
    args.append(xcrunArgs.begin(), xcrunArgs.end());
    // An empty redirect is the null device. The caller reports a missing tool more clearly than
    // xcrun's own message would.
    std::optional<llvm::StringRef> redirects[] = {llvm::StringRef(""),
                                                   llvm::StringRef(outPath),
                                                   llvm::StringRef("")};
    int rc = llvm::sys::ExecuteAndWait(args[0], args, /*env=*/std::nullopt,
                                       redirects);
    if (rc != 0)
        return "";
    auto buf = llvm::MemoryBuffer::getFile(outPath);
    if (!buf)
        return "";
    return (*buf)->getBuffer().rtrim().str();
}

/// The clang driver and the SDK path for linking on macOS. An empty member means that it was
/// not found.
///
/// They are looked up when a link needs them, not when eco is built, so that an installed eco
/// works with the Xcode or Command Line Tools of the machine it is on.
struct DarwinToolchain {
    std::string clang;
    std::string sdkRoot;
};

/// Returns the macOS toolchain, which is looked up through xcrun on the first call and kept for
/// the life of the process, a failed lookup included. A non-empty environment variable
/// `SDKROOT` overrides the SDK path. The reference is always valid.
static const DarwinToolchain &darwinToolchain() {
    static const DarwinToolchain tc = [] {
        DarwinToolchain t;
        t.clang = runXcrun({"--sdk", "macosx", "-f", "clang"});
        const char *sdkEnv = std::getenv("SDKROOT");
        if (sdkEnv && *sdkEnv)
            t.sdkRoot = sdkEnv;
        else
            t.sdkRoot = runXcrun({"--sdk", "macosx", "--show-sdk-path"});
        return t;
    }();
    return tc;
}

/// Links `objectFiles` into a Mach-O executable at `outputPath`, with clang as the link driver.
/// Returns 0 on success and 1 on failure. A shared library is refused.
///
/// Going through clang leaves the startup code and the lookup of system libraries in the SDK to
/// it. There is no code-signing step, because the linker signs arm64 output itself.
/// `-dead_strip` must not be added: without it the linker keeps the stack map section, which
/// nothing refers to.
static int linkExecutableDarwin(const std::vector<std::string> &objectFiles,
                                const std::string &outputPath,
                                const EcoNativeOptions &opts,
                                bool sharedLib) {
    using eco::config::resolveFile;

    if (sharedLib) {
        llvm::errs()
            << "Error: Darwin shared-library output is not yet supported.\n";
        return 1;
    }

    std::deque<std::string> resolvedStrings;
    auto push = [&](std::string s) -> llvm::StringRef {
        resolvedStrings.emplace_back(std::move(s));
        return resolvedStrings.back();
    };

    const DarwinToolchain &tc = darwinToolchain();
    if (tc.clang.empty() || tc.sdkRoot.empty()) {
        llvm::errs()
            << "Error: building a macOS executable needs the Xcode Command "
               "Line Tools (the linker and the macOS SDK), and xcrun could "
               "not find them. Install them with:\n"
               "    xcode-select --install\n";
        return 1;
    }

    llvm::SmallVector<llvm::StringRef> args;
    args.push_back(tc.clang);

    // `-arch` is given explicitly so that the link does not depend on the architecture clang
    // itself runs as. The minimum macOS version is the one that `createEcoTargetMachine` puts
    // in the objects and that the runtime archives are built for.
    args.push_back("-isysroot");
    args.push_back(tc.sdkRoot);
    args.push_back("-arch");
    args.push_back(eco::config::darwinArch);
    args.push_back(push(std::string("-mmacosx-version-min=") +
                        eco::config::darwinMacosMin));

    args.push_back("-o");
    args.push_back(outputPath);
    for (const auto &o : objectFiles)
        args.push_back(o);

    // A linker takes a member from an archive only when something already loaded refers to a symbol
    // it defines. `-force_load` takes every member. The entry library needs it because no object
    // refers to `main()`, and ElmKernel_Utils gets it because the kernels' GC root hook refers to
    // one of its functions only weakly, which may not be enough for the linker to take the member.
    auto forceLoad = [&](const eco::config::RuntimeFile &f) {
        args.push_back(
            push(std::string("-Wl,-force_load,") + resolveFile(f)));
    };

    forceLoad(eco::config::entryLib);
    args.push_back(push(resolveFile(eco::config::runtimeLib)));

    for (const auto &lib : eco::config::elmKernelLibs()) {
        bool isUtils =
            std::string_view(lib.basename) == "libElmKernel_Utils.a";
        if (isUtils) {
            forceLoad(lib);
        } else {
            args.push_back(push(resolveFile(lib)));
        }
    }
    for (const auto &lib : eco::config::ecoKernelLibs()) {
        args.push_back(push(resolveFile(lib)));
    }
    for (const auto &lib : eco::config::ecoSystemLibs()) {
        args.push_back(push(resolveFile(lib)));
    }
    for (const auto &lib : eco::config::ecoExperimentalLibs()) {
        args.push_back(push(resolveFile(lib)));
    }
    // The elm-explorations kernels call the ElmKernel archives listed earlier, so the link
    // relies on the linker searching those again.
    for (const auto &lib : eco::config::elmExplorationsLibs()) {
        args.push_back(push(resolveFile(lib)));
    }
    // eco/test's kernels call the eco/system archives above.
    for (const auto &lib : eco::config::ecoTestLibs()) {
        args.push_back(push(resolveFile(lib)));
    }

    // These are not in the macOS SDK. libzip can refer to OpenSSL, and libssl refers to libcrypto.
    args.push_back(push(resolveFile(eco::config::darwinLibzipA)));
    args.push_back(push(resolveFile(eco::config::darwinLibsslA)));
    args.push_back(push(resolveFile(eco::config::darwinLibcryptoA)));

    // clang links libSystem, which holds the C library, without being asked.
    args.push_back("-lc++");
    args.push_back("-lcurl");
    args.push_back("-lz");

    if (opts.verbose) {
        llvm::errs() << "[eco-native] link (Darwin, clang driver):";
        for (auto &a : args)
            llvm::errs() << " " << a;
        llvm::errs() << "\n";
    }

    std::string errMsg;
    int rc = llvm::sys::ExecuteAndWait(tc.clang, args,
                                       /*env=*/std::nullopt,
                                       /*redirects=*/{},
                                       /*secondsToWait=*/0,
                                       /*memoryLimit=*/0, &errMsg);
    if (rc != 0) {
        llvm::errs() << "Error: Darwin link (clang driver) failed (rc=" << rc
                     << ")";
        if (!errMsg.empty())
            llvm::errs() << ": " << errMsg;
        llvm::errs() << "\n";
        return 1;
    }
    if (opts.verbose)
        llvm::errs() << "[eco-native] linked Mach-O executable: " << outputPath
                     << "\n";
    return 0;
}
#endif // __APPLE__

#if defined(_WIN32)
/// Links `objectFiles` into a PE executable at `outputPath`, with clang-cl as the link driver.
/// Returns 0 on success and 1 on failure. A shared library is refused.
///
/// clang-cl must be on PATH. It is used because it finds the Visual Studio Build Tools and the
/// Windows SDK. The C runtime is the static one (`/MT`). What the linker prints is collected in a
/// temporary file and copied to standard error when it has finished. If that file cannot be
/// created, the linker writes to this process's streams directly.
static int linkExecutableWindows(const std::vector<std::string>& objectFiles,
                                 const std::string& outputPath,
                                 const eco::EcoNativeOptions& opts,
                                 bool sharedLib) {
    using eco::config::resolveFile;

    if (sharedLib) {
        llvm::errs()
            << "Error: Windows shared-library output is not yet supported.\n";
        return 1;
    }

    std::deque<std::string> resolvedStrings;
    auto push = [&](std::string s) -> llvm::StringRef {
        resolvedStrings.emplace_back(std::move(s));
        return resolvedStrings.back();
    };

    // `ExecuteAndWait` does not search PATH.
    llvm::ErrorOr<std::string> clangCl = llvm::sys::findProgramByName("clang-cl");
    if (!clangCl) {
        llvm::errs()
            << "Error: clang-cl not found on PATH. The Windows AOT link "
               "shells out to it for VS Build Tools + Windows SDK discovery; "
               "install VS Build Tools 2022 or LLVM 20+ and ensure clang-cl "
               "is in PATH.\n";
        return 1;
    }
    llvm::SmallVector<llvm::StringRef> args;
    args.push_back(*clangCl);
    args.push_back("/nologo");
    args.push_back("/MT");              // The static C runtime.
    args.push_back("/EHsc");
    args.push_back(push(std::string("/Fe:") + outputPath));
    for (const auto &o : objectFiles)
        args.push_back(o);

    // Everything after `/link` goes to the linker that clang-cl runs.
    args.push_back("/link");
    args.push_back("/SUBSYSTEM:CONSOLE");
    // An incremental link can send address-taken functions through a table of jumps. The function
    // addresses in the stack map section would then be those of table entries, and the collector
    // would look up every frame in the wrong place.
    args.push_back("/INCREMENTAL:NO");

    // `/WHOLEARCHIVE` takes every member of an archive, as `-force_load` does on macOS, and for
    // the same two archives.
    auto wholeArchive = [&](const eco::config::RuntimeFile &f) {
        args.push_back(push(std::string("/WHOLEARCHIVE:") + resolveFile(f)));
    };
    wholeArchive(eco::config::entryLib);
    args.push_back(push(resolveFile(eco::config::runtimeLib)));

    for (const auto &lib : eco::config::elmKernelLibs()) {
        bool isUtils =
            std::string_view(lib.basename) == "libElmKernel_Utils.a";
        if (isUtils) {
            wholeArchive(lib);
        } else {
            args.push_back(push(resolveFile(lib)));
        }
    }
    for (const auto &lib : eco::config::ecoKernelLibs()) {
        args.push_back(push(resolveFile(lib)));
    }
    for (const auto &lib : eco::config::ecoSystemLibs()) {
        args.push_back(push(resolveFile(lib)));
    }
    for (const auto &lib : eco::config::ecoExperimentalLibs()) {
        args.push_back(push(resolveFile(lib)));
    }
    // The elm-explorations kernels call the ElmKernel archives listed earlier, so the link
    // relies on the linker searching those again.
    for (const auto &lib : eco::config::elmExplorationsLibs()) {
        args.push_back(push(resolveFile(lib)));
    }
    // eco/test's kernels call the eco/system archives above.
    for (const auto &lib : eco::config::ecoTestLibs()) {
        args.push_back(push(resolveFile(lib)));
    }

    // The vendored static libraries. libcurl and libzip both use zlib.
    args.push_back(push(resolveFile(eco::config::windowsLibcurlA)));
    args.push_back(push(resolveFile(eco::config::windowsLibzipA)));
    args.push_back(push(resolveFile(eco::config::windowsZlibA)));

    // Import libraries of the Windows SDK, for the runtime and for curl's TLS, which uses the
    // Windows implementation (schannel).
    args.push_back("kernel32.lib");
    args.push_back("user32.lib");
    args.push_back("ws2_32.lib");
    args.push_back("crypt32.lib");
    args.push_back("bcrypt.lib");
    args.push_back("secur32.lib");
    args.push_back("advapi32.lib");

    if (opts.verbose) {
        llvm::errs() << "[eco-native] link (Windows, clang-cl + lld-link):";
        for (auto &a : args)
            llvm::errs() << " " << a;
        llvm::errs() << "\n";
    }

    std::string errMsg;
    // By default the linker would inherit this process's standard output and error. If those are a
    // build tool's pipe, a process that the linker started can keep its copy of the pipe open after
    // this one exits, and the build tool then waits for an end of file that does not come. So the
    // output goes to a temporary file, if one can be created.
    llvm::SmallString<256> linkLog;
    bool haveLog =
        !llvm::sys::fs::createTemporaryFile("eco-link", "log", linkLog);
    if (opts.verbose) {
        llvm::errs() << "[eco-native] link child stdio -> "
                     << (haveLog ? linkLog.str()
                                 : llvm::StringRef("(temp-file failed; inheriting pipe)"))
                     << "\n";
    }
    std::optional<llvm::StringRef> redirects[3] = {
        llvm::StringRef(""),  // Standard input: the null device.
        haveLog ? std::optional<llvm::StringRef>(llvm::StringRef(linkLog))
                : std::nullopt,  // Standard output.
        haveLog ? std::optional<llvm::StringRef>(llvm::StringRef(linkLog))
                : std::nullopt,  // Standard error, to the same file.
    };
    int rc = llvm::sys::ExecuteAndWait(*clangCl, args,
                                       /*env=*/std::nullopt,
                                       /*redirects=*/redirects,
                                       /*secondsToWait=*/0,
                                       /*memoryLimit=*/0, &errMsg);
    if (haveLog) {
        if (auto buf = llvm::MemoryBuffer::getFile(linkLog)) {
            llvm::StringRef captured = (*buf)->getBuffer();
            if (!captured.empty())
                llvm::errs() << captured;
        }
        llvm::sys::fs::remove(linkLog);
    }
    if (rc != 0) {
        llvm::errs() << "Error: Windows link (clang-cl/lld-link) failed (rc="
                     << rc << ")";
        if (!errMsg.empty())
            llvm::errs() << ": " << errMsg;
        llvm::errs() << "\n";
        return 1;
    }
    if (opts.verbose)
        llvm::errs() << "[eco-native] linked PE executable: " << outputPath
                     << "\n";
    return 0;
}
#endif

int linkExecutable(const std::string &objectFile,
                   const std::string &outputPath,
                   const EcoNativeOptions &opts,
                   bool sharedLib) {
    return linkExecutable(std::vector<std::string>{objectFile}, outputPath,
                          opts, sharedLib);
}

int linkExecutable(const std::vector<std::string> &objectFiles,
                   const std::string &outputPath,
                   const EcoNativeOptions &opts,
                   bool sharedLib) {
#if defined(_WIN32)
    return linkExecutableWindows(objectFiles, outputPath, opts, sharedLib);
#elif defined(__APPLE__)
    return linkExecutableDarwin(objectFiles, outputPath, opts, sharedLib);
#else
    // The linker is run directly, not through a compiler driver, so everything a driver would
    // add is spelled out below: startup objects, search directories, C and C++ libraries,
    // compiler builtins and unwinder. The order of the arguments can matter, because a linker
    // may search each archive only once, where it stands.

    using eco::config::resolveFile;

    // The kinds of Linux link. Which one applies follows from the kind of output and from
    // whether this eco is the static-musl bundle, an installation that carries its own linker
    // and libraries.
    enum class LinkProfile {
        MuslStaticExe,     // A fully static executable, from the bundle's musl, libc++ and compiler-rt.
        HostExe,           // A position-independent executable, from the build machine's libraries.
        HostShared,        // A shared library, from the build machine's libraries.
        GlibcBundleShared, // A shared library, from the bundle's glibc inputs.
    };
    LinkProfile profile;
    if (sharedLib) {
        if (eco::config::ecoStaticMusl) {
            // A shared library cannot be linked fully static against musl, because the host
            // process loads it beside its own C library. The bundle can carry a second set of
            // inputs, built for glibc, for this case.
            if (!eco::config::hasGlibcOutputProfile()) {
                llvm::errs()
                    << "Error: this eco bundle lacks the glibc output "
                       "profile (lib/eco-runtime/glibc/), which .so/.node "
                       "outputs require: shared libraries cannot be "
                       "fully-static musl objects\n";
                return 1;
            }
            profile = LinkProfile::GlibcBundleShared;
        } else {
            profile = LinkProfile::HostShared;
        }
    } else {
        profile = eco::config::ecoStaticMusl ? LinkProfile::MuslStaticExe
                                             : LinkProfile::HostExe;
    }
    // The bundle profiles name every input by its path, normally in the bundle. The host
    // profiles take the linker, the startup objects and the system libraries from where they
    // were found when eco was built.
    const bool bundleProfile = profile == LinkProfile::MuslStaticExe ||
                               profile == LinkProfile::GlibcBundleShared;
    const bool hostProfile = !bundleProfile;

    // The bundle's ld.lld serves the glibc profile too, as a linker does not depend on the
    // target's C library.
    std::string linkerPath = bundleProfile
        ? resolveFile(eco::config::bundledLinker)
        : std::string(eco::config::systemLinker);

    // `args` holds references to the strings kept here. A deque does not move its elements when
    // it grows at the end.
    std::deque<std::string> resolvedStrings;
    auto push = [&](std::string s) -> llvm::StringRef {
        resolvedStrings.emplace_back(std::move(s));
        return resolvedStrings.back();
    };

    llvm::SmallVector<llvm::StringRef> args;
    args.push_back(linkerPath);
    args.push_back("--eh-frame-hdr");

    // `.llvm_stackmaps` must be kept explicitly, because nothing refers to it: the runtime finds it
    // by its section name. Without the section the collector would find no roots on the stack.
    // `INSERT AFTER` makes the script an addition to the linker's default script, not a
    // replacement.
    std::string gcSectionsScript;
    if (opts.gcSections && !sharedLib) {
        llvm::SmallString<256> scriptPath;
        if (!llvm::sys::fs::createTemporaryFile("eco-keep-stackmaps", "ld",
                                                scriptPath)) {
            std::error_code ec;
            llvm::raw_fd_ostream os(scriptPath, ec);
            if (!ec) {
                os << "SECTIONS { .llvm_stackmaps : { KEEP(*(.llvm_stackmaps)) } }"
                      " INSERT AFTER .rodata;\n";
                os.close();
                gcSectionsScript = std::string(scriptPath);
                args.push_back("--gc-sections");
                args.push_back(push("-T"));
                args.push_back(push(gcSectionsScript));
            }
        }
        if (gcSectionsScript.empty())
            llvm::errs() << "Warning: --gc-sections requested but the KEEP "
                            "linker script could not be created; skipping "
                            "(stackmap safety).\n";
    }

    // The bundle's libc++ archives ask for `-lrt` and `-lpthread` in their dependent-library
    // records. No search directories are passed under these profiles, so the linker could not
    // find them, and it does not need to: musl has both in libc.a, and the glibc profile leaves
    // C library symbols undefined.
    if (bundleProfile) {
        args.push_back("--no-dependent-libraries");
    }

    if (sharedLib) {
        args.push_back("-shared");
        // The stack map section holds absolute function addresses, and it is loaded with the
        // library, so the loader has to relocate it. lld refuses such relocations in a
        // read-only section unless told `-z notext`. The embedding runtime depends on their
        // being applied: it reads the addresses as they are in memory.
        args.push_back("-z");
        args.push_back("notext");
    } else if (profile == LinkProfile::MuslStaticExe) {
        args.push_back("-static");
    } else {
        args.push_back("-pie");
        // The stack map section needs relocation at load time here too, because a
        // position-independent executable has no fixed address.
        args.push_back("-z");
        args.push_back("notext");
        args.push_back("-dynamic-linker");
        args.push_back(eco::config::dynamicLinker);
    }

    args.push_back("-o");
    args.push_back(outputPath);

    // Only the host profiles have `-l` arguments to resolve.
    if (hostProfile) {
        auto libSearchDirs = eco::config::librarySearchDirs();
        for (const auto &d : libSearchDirs) {
            if (d.empty())
                continue;
            args.push_back("-L");
            args.push_back(push(d));
        }
        args.push_back("-L");
        args.push_back(eco::config::gccLibDir);
    }

    // The startup objects, which must come first. A shared library has no `crt1.o`, because it
    // has no `_start`, but still needs the other two for its initialisers and finalisers. The
    // `S` in the names of the glibc objects marks the position-independent variants.
    if (profile == LinkProfile::MuslStaticExe) {
        args.push_back(push(resolveFile(eco::config::crt1ObjStatic)));
        args.push_back(push(resolveFile(eco::config::crtiObjStatic)));
        args.push_back(push(resolveFile(eco::config::crtbeginObjStatic)));
        // mimalloc replaces musl's malloc. It is an object file ahead of the archives, so its
        // definitions are the ones used, and musl's allocator is not taken from libc.a.
        args.push_back(push(resolveFile(eco::config::mimallocObjStatic)));
        // LLVM libc's memcpy, memmove, memset, bcmp and memcmp replace musl's in the same way.
        args.push_back(push(resolveFile(eco::config::memfuncsObjStatic)));
    } else if (profile == LinkProfile::GlibcBundleShared) {
        args.push_back(push(resolveFile(eco::config::glibcCrtiObj)));
        args.push_back(push(resolveFile(eco::config::glibcCrtbeginObj)));
    } else {
        if (!sharedLib)
            args.push_back(eco::config::crt1Obj);
        args.push_back(eco::config::crtiObj);
        args.push_back(eco::config::crtbeginObj);
    }

    for (const auto &o : objectFiles)
        args.push_back(o);

    // The glibc profile links copies of the project archives that were compiled for glibc. They
    // have the same basenames and lie in another directory.
    const bool glibcTree = profile == LinkProfile::GlibcBundleShared;
    const eco::config::RuntimeFile &embedLibFile =
        glibcTree ? eco::config::glibcEmbedLib : eco::config::embedLib;
    const eco::config::RuntimeFile &nodeGlueFile =
        glibcTree ? eco::config::glibcNodeGlueLib : eco::config::nodeGlueLib;
    const eco::config::RuntimeFile &runtimeLibFile =
        glibcTree ? eco::config::glibcRuntimeLib : eco::config::runtimeLib;
    const auto elmKernelFiles = glibcTree ? eco::config::glibcElmKernelLibs()
                                          : eco::config::elmKernelLibs();
    // The eco/kernel, eco/system, eco/experimental, elm-explorations and eco/test archives are
    // all linked alike, so they share one list.
    auto ecoKernelFiles = glibcTree ? eco::config::glibcEcoKernelLibs()
                                    : eco::config::ecoKernelLibs();
    for (const auto &lib : glibcTree ? eco::config::glibcEcoSystemLibs()
                                     : eco::config::ecoSystemLibs())
        ecoKernelFiles.push_back(lib);
    for (const auto &lib : glibcTree ? eco::config::glibcEcoExperimentalLibs()
                                     : eco::config::ecoExperimentalLibs())
        ecoKernelFiles.push_back(lib);
    for (const auto &lib : glibcTree ? eco::config::glibcElmExplorationsLibs()
                                     : eco::config::elmExplorationsLibs())
        ecoKernelFiles.push_back(lib);
    for (const auto &lib : glibcTree ? eco::config::glibcEcoTestLibs()
                                     : eco::config::ecoTestLibs())
        ecoKernelFiles.push_back(lib);

    // Put the project archives' code ahead of the generated code, so that the size of the
    // generated code has less effect on how the archives' code is aligned. The address of that code
    // can still change, because sections before it, such as the dynamic relocations, can grow with
    // the program.
    //
    // A linker normally lays out code in input order, with the program's objects before the
    // archive members they pull in. A change in the generated code would then move the runtime
    // and kernel code and change the alignment of its hot loops, and two builds of a program
    // could run the same runtime code at different speeds. So this script, added to the default
    // one, gives the project archives' code a section of its own ahead of `.text`. It has to
    // come before `.text` because the first rule in a script that matches an input section
    // claims it.
    std::string runtimeTextScript;
    if (!sharedLib) {
        llvm::SmallString<256> scriptPath;
        if (!llvm::sys::fs::createTemporaryFile("eco-runtime-text", "ld",
                                                scriptPath)) {
            std::error_code ec;
            llvm::raw_fd_ostream os(scriptPath, ec);
            if (!ec) {
                os << "SECTIONS { .text.eco_runtime : {";
                auto archive = [&](const eco::config::RuntimeFile &f) {
                    os << " *" << f.basename << ":*(.text .text.*)";
                };
                archive(eco::config::entryLib);
                archive(runtimeLibFile);
                for (const auto &lib : elmKernelFiles)
                    archive(lib);
                for (const auto &lib : ecoKernelFiles)
                    archive(lib);
                os << " } } INSERT BEFORE .text;\n";
                os.close();
                runtimeTextScript = std::string(scriptPath);
                args.push_back(push("-T"));
                args.push_back(push(runtimeTextScript));
            }
        }
    }

    // The project archives refer to one another in cycles. GNU ld resolves those inside a group,
    // which it searches until nothing new is found. lld does not need the group and ignores it.
    args.push_back("--start-group");

    // A host program looks up the embedding functions when it loads the library, and nothing
    // inside the library refers to them, so the whole archive is linked.
    if (sharedLib) {
        args.push_back("--whole-archive");
        args.push_back(push(resolveFile(embedLibFile)));
        // The same holds for the addon code, whose entry point only Node.js looks up.
        if (pathEndsWith(outputPath, ".node")) {
            args.push_back(push(resolveFile(nodeGlueFile)));
        }
        args.push_back("--no-whole-archive");
    } else {
        args.push_back(push(resolveFile(eco::config::entryLib)));
    }
    args.push_back(push(resolveFile(runtimeLibFile)));

    // ElmKernel_Utils is linked whole because the kernels' GC root hook refers to one of its
    // functions weakly, and a weak reference does not make the linker take an archive member.
    for (const auto &lib : elmKernelFiles) {
        bool isUtils = std::string_view(lib.basename) == "libElmKernel_Utils.a";
        if (isUtils)
            args.push_back("--whole-archive");
        args.push_back(push(resolveFile(lib)));
        if (isUtils)
            args.push_back("--no-whole-archive");
    }

    for (const auto &lib : ecoKernelFiles)
        args.push_back(push(resolveFile(lib)));

    args.push_back("--end-group");

    // The glibc profile links no C library apart from the small static part added below. The
    // other C library symbols stay undefined, which `-shared` allows, and are bound when the
    // library is loaded to the glibc that the host process already has. A C host that links
    // against such a library must pass `-lm` itself.
    if (profile == LinkProfile::MuslStaticExe) {
        args.push_back(push(resolveFile(eco::config::libcStaticA)));
    } else if (hostProfile) {
        args.push_back("-lpthread");
        args.push_back("-lm");
        args.push_back("-lc");
    }

    if (profile == LinkProfile::GlibcBundleShared) {
        // libc++abi follows libc++, which uses it, and libz follows libzip and libcurl, which
        // use it.
        args.push_back(push(resolveFile(eco::config::glibcLibcxxA)));
        args.push_back(push(resolveFile(eco::config::glibcLibcxxabiA)));
        args.push_back(push(resolveFile(eco::config::glibcCurlA)));
        args.push_back(push(resolveFile(eco::config::glibcSslA)));
        args.push_back(push(resolveFile(eco::config::glibcCryptoA)));
        args.push_back(push(resolveFile(eco::config::glibcZipA)));
        args.push_back(push(resolveFile(eco::config::glibcZA)));
    } else if (eco::config::ecoStatic) {
        if (eco::config::ecoStaticMusl) {
            args.push_back(push(resolveFile(eco::config::libcxxStaticA)));
            args.push_back(push(resolveFile(eco::config::libcxxabiStaticA)));
        } else {
            args.push_back(push(resolveFile(eco::config::libstdcxxStaticA)));
        }
        args.push_back(push(resolveFile(eco::config::libcurlStaticA)));
        args.push_back(push(resolveFile(eco::config::libsslStaticA)));
        args.push_back(push(resolveFile(eco::config::libcryptoStaticA)));
        args.push_back(push(resolveFile(eco::config::libzipStaticA)));
        args.push_back(push(resolveFile(eco::config::libzStaticA)));
    } else {
        args.push_back("-lstdc++");
        args.push_back("-lcurl");
        args.push_back("-lssl");
        args.push_back("-lcrypto");
        auto kernelSysLibs = eco::config::kernelSystemLibs();
        for (const auto &lib : kernelSysLibs)
            args.push_back(push(lib));
        args.push_back("-lzip");
        // The Stream kernels of eco/system call zlib directly, not only through libzip and
        // libcurl.
        args.push_back("-lz");
    }

    // Compiler builtins. The bundle profiles use compiler-rt, and the host profiles use libgcc.a.
    // With static libraries the host link also allows multiple definitions. The dynamic host link
    // adds libgcc_s, which defines the `_Unwind_Resume` that libgcc.a refers to.
    if (profile == LinkProfile::GlibcBundleShared) {
        args.push_back(push(resolveFile(eco::config::glibcBuiltinsA)));
    } else if (profile == LinkProfile::MuslStaticExe) {
        args.push_back(push(resolveFile(eco::config::compilerRtBuiltinsA)));
    } else if (eco::config::ecoStatic) {
        args.push_back(eco::config::libgccA);
        args.push_back("--allow-multiple-definition");
    } else {
        args.push_back("-lgcc_s");
        args.push_back(eco::config::libgccA);
        args.push_back("-lgcc_s");
    }

    args.push_back(push(resolveFile(
        glibcTree ? eco::config::glibcUnwindA : eco::config::unwindLib)));

    if (profile == LinkProfile::GlibcBundleShared) {
        // libc_nonshared.a is the part of glibc that is always linked statically. It defines
        // `atexit`, which the embedding runtime calls and which the shared libc does not
        // export, so it could not be bound at load time as the rest of the C library is. It
        // comes after the archives that refer to it.
        args.push_back(push(resolveFile(eco::config::glibcLibcNonsharedA)));
    }

    if (profile == LinkProfile::GlibcBundleShared) {
        // Hide the symbols of the archives, except for the two entry archives, whose functions the
        // host looks up. `ALL` is not used, because those two must stay exported.
        //
        // Hiding stops the host's own libstdc++ or libgcc_s from taking the place of the
        // library's `operator new`, `__cxa_*` and `_Unwind_*` definitions, and it lets code
        // that assumes a definition in the same library link, such as what clang emits for
        // `__builtin_cpu_supports`. It also keeps the archives' symbols out of the exported
        // ones. The program's own symbols are not in an archive, so the option leaves them
        // alone.
        std::string excludeLibs =
            "--exclude-libs=libc++.a,libc++abi.a,libunwind.a,"
            "libclang_rt.builtins-x86_64.a,libc_nonshared.a,libcurl.a,"
            "libssl.a,libcrypto.a,libzip.a,libz.a";
        excludeLibs += ",";
        excludeLibs += runtimeLibFile.basename;
        for (const auto &lib : elmKernelFiles) {
            excludeLibs += ",";
            excludeLibs += lib.basename;
        }
        for (const auto &lib : ecoKernelFiles) {
            excludeLibs += ",";
            excludeLibs += lib.basename;
        }
        args.push_back(push(std::move(excludeLibs)));
    }

    // The closing halves of the startup objects, which must come after every other input.
    if (profile == LinkProfile::MuslStaticExe) {
        args.push_back(push(resolveFile(eco::config::crtendObjStatic)));
        args.push_back(push(resolveFile(eco::config::crtnObjStatic)));
    } else if (profile == LinkProfile::GlibcBundleShared) {
        args.push_back(push(resolveFile(eco::config::glibcCrtendObj)));
        args.push_back(push(resolveFile(eco::config::glibcCrtnObj)));
    } else {
        args.push_back(eco::config::crtendObj);
        args.push_back(eco::config::crtnObj);
    }

    if (!eco::config::ecoStatic) {
        // The output needs this to find libunwind.so at run time without `LD_LIBRARY_PATH`.
        args.push_back("-rpath");
        args.push_back(eco::config::unwindLibDir);
    }

    if (opts.verbose) {
        llvm::errs() << "[eco-native] link (direct ld):";
        for (auto &a : args)
            llvm::errs() << " " << a;
        llvm::errs() << "\n";
    }

    std::string errMsg;
    int rc = llvm::sys::ExecuteAndWait(linkerPath, args,
                                       /*env=*/std::nullopt,
                                       /*redirects=*/{},
                                       /*secondsToWait=*/0,
                                       /*memoryLimit=*/0, &errMsg);
    if (!gcSectionsScript.empty())
        llvm::sys::fs::remove(gcSectionsScript);
    if (!runtimeTextScript.empty())
        llvm::sys::fs::remove(runtimeTextScript);
    if (rc != 0) {
        llvm::errs() << "Error: ld link failed (rc=" << rc << ")";
        if (!errMsg.empty())
            llvm::errs() << ": " << errMsg;
        llvm::errs() << "\n";
        return 1;
    }

    if (opts.verbose)
        llvm::errs() << "[eco-native] linked executable: " << outputPath
                     << "\n";

    // Write the CommonJS loader. If the addon does not load, and Node's report gives no glibc
    // version, the loader takes Node to be a musl build and says that such a Node is not
    // supported.
    if (pathEndsWith(outputPath, ".node")) {
        llvm::SmallString<256> shimPath(outputPath.c_str());
        llvm::sys::path::replace_extension(shimPath, ".js");
        std::string base = std::string(llvm::sys::path::filename(outputPath));
        std::error_code ec;
        llvm::raw_fd_ostream shim(shimPath, ec);
        if (!ec) {
            shim << "// Generated by eco: loads the native Elm addon.\n"
                 << "try {\n"
                 << "    module.exports = require('./" << base << "');\n"
                 << "} catch (e) {\n"
                 << "    var report = process.report && process.report.getReport\n"
                 << "        ? process.report.getReport() : undefined;\n"
                 << "    if (!(report && report.header && "
                    "report.header.glibcVersionRuntime)) {\n"
                 << "        throw new Error(\"eco .node addons are "
                    "glibc-ABI; musl-libc Node (e.g. Alpine) is not "
                    "supported\", { cause: e });\n"
                 << "    }\n"
                 << "    throw e;\n"
                 << "}\n";
        }
    }

    return 0;
#endif // _WIN32 / __APPLE__ / else
}

int relocatableLink(const std::vector<std::string> &objectFiles,
                    const std::string &outputPath) {
#if defined(_WIN32)
    (void)objectFiles;
    (void)outputPath;
    llvm::errs() << "Error: a relocatable link (-r) is not supported on "
                    "Windows\n";
    return 1;
#else
    std::deque<std::string> owned;
    llvm::SmallVector<llvm::StringRef> args;
#if defined(__APPLE__)
    // `-nostdlib` keeps clang from adding the startup objects and libraries of an executable.
    const DarwinToolchain &tc = darwinToolchain();
    if (tc.clang.empty()) {
        llvm::errs() << "Error: a relocatable link needs the Xcode Command "
                        "Line Tools, and xcrun could not find clang. Install "
                        "them with:\n    xcode-select --install\n";
        return 1;
    }
    args = {tc.clang, "-r", "-nostdlib", "-arch", eco::config::darwinArch};
#else
    // The linker that `linkExecutable` uses for an executable.
    owned.push_back(eco::config::ecoStaticMusl
                        ? eco::config::resolveFile(eco::config::bundledLinker)
                        : std::string(eco::config::systemLinker));
    args = {owned.back(), "-r"};
#endif
    const std::string program = args[0].str();
    args.push_back("-o");
    args.push_back(outputPath);
    for (const std::string &f : objectFiles)
        args.push_back(f);
    std::string errMsg;
    int rc = llvm::sys::ExecuteAndWait(program, args, std::nullopt, {}, 0, 0,
                                       &errMsg);
    if (rc != 0) {
        llvm::errs() << "Error: relocatable link with " << program
                     << " failed (rc=" << rc << "): " << errMsg << "\n";
        llvm::sys::fs::remove(outputPath);
        return 1;
    }
    return 0;
#endif
}

} // namespace eco

//===----------------------------------------------------------------------===//
// The C functions of `EcoNativeAPI.h` that build native output.
//===----------------------------------------------------------------------===//

namespace {
/// Returns whether this eco can write native output, and if it cannot, says so on standard
/// error. It cannot when built with the CMake option `ECO_BUNDLE_NATIVE_OUTPUT` off, which
/// gives an installation without the inputs of a native link.
bool nativeOutputAvailable() {
    if (eco::config::nativeOutput)
        return true;
    llvm::errs() << "Error: this eco bundle writes .jar output only (it carries no native link "
                    "inputs): give --output=<name>.jar\n";
    return false;
}
} // namespace

extern "C" int eco_native_lower_and_link(const char *mlirPath,
                                          const char *outputPath,
                                          const char *rootModule, int optLevel,
                                          int splitCodegen, int parallelOpt) {
    if (!nativeOutputAvailable())
        return 1;
    eco::EcoNativeOptions opts;
    if (rootModule != nullptr)
        opts.rootModule = rootModule;
    if (optLevel >= 0)
        opts.optLevel = static_cast<unsigned>(optLevel);
    if (splitCodegen >= 0)
        opts.splitCodegen = static_cast<unsigned>(splitCodegen);
    if (parallelOpt >= 0)
        opts.parallelOpt = static_cast<unsigned>(parallelOpt);
    return eco::compileMlirFileToExecutable(mlirPath, outputPath, opts);
}

extern "C" int eco_native_lower_and_link_bytes(const char *mlirBytes,
                                                size_t mlirLen,
                                                const char *outputPath) {
    if (!nativeOutputAvailable())
        return 1;
    eco::EcoNativeOptions opts;
    return eco::compileMlirBytesToExecutable(mlirBytes, mlirLen, outputPath,
                                              opts);
}
