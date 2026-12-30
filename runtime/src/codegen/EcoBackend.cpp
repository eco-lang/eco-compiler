//===- EcoBackend.cpp - Shared Eco LLVM backend helpers -------------------===//
//
// The implementation has these parts, in file order: the call census and object emission, the
// optimization pipelines, emission in partitions, the transforms of a lazy JIT unit, the target
// machine, the RS4GC run with its checks, reachability, the expansion of each kind of marker, the
// GC-free stamps, capacity hoisting, the prepass that inlines closure bodies before RS4GC, and
// `runEcoBackend`, which calls most of them, in an order of its own that its body explains.
//
//===----------------------------------------------------------------------===//

#include "EcoBackend.h"
#include "EcoObjectLowering.h"
#include "EcoProfile.h"
#include "EcoTlsSymbols.h"
#include "../jit/JitExternalNames.h"

#include "LoweringStats.h"
#include "Passes/EcoPtrIntVerify.h" // for addEcoGCPipeline
#include "Passes/EcoCapHoistCore.h"  // capacity-hoisting core and switches
#include "Passes/EcoMarkerFacts.h"   // marker table
#include "Passes/EcoSlotCastBarriers.h" // slotCastBarriersEnabled


#include <algorithm>

#include "llvm/IR/Function.h"
#include "llvm/IR/Dominators.h"           // DominatorTree (list-cursor groups)
#include "llvm/ADT/MapVector.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Analysis/ConstantFolding.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Target/TargetOptions.h"
#include "llvm/TargetParser/Host.h"   // getDefaultTargetTriple
#include "llvm/TargetParser/Triple.h"
#include "llvm/Transforms/IPO/Internalize.h"
#include "llvm/Transforms/IPO/GlobalDCE.h"
#include "llvm/Transforms/IPO/SCCP.h"           // IPSCCPPass
#include "llvm/Transforms/IPO/GlobalOpt.h"      // GlobalOptPass
#include "llvm/Transforms/IPO/FunctionAttrs.h"  // Post/ReversePostOrderFunctionAttrsPass
#include "llvm/Transforms/IPO/AlwaysInliner.h"  // AlwaysInlinerPass
#include "llvm/Analysis/CGSCCPassManager.h"     // createModuleToPostOrderCGSCCPassAdaptor
#include "llvm/Analysis/LoopAnalysisManager.h"
#include "llvm/Analysis/LoopInfo.h"            // LoopInfo (unit counters)
#include "llvm/Passes/OptimizationLevel.h"
#include "llvm/Transforms/Utils/SplitModule.h"
#include "llvm/Transforms/Utils/Local.h"        // callsGCLeafFunction
#include "llvm/Transforms/Utils/Cloning.h"      // InlineFunction (inlineArmCalls)
#include "llvm/Analysis/TargetLibraryInfo.h"    // TargetLibraryInfo
#include "llvm/IR/Statepoint.h"                 // GCStatepointInst
#include "llvm/ADT/SCCIterator.h"               // scc_iterator
#include "llvm/IR/CFG.h"                        // GraphTraits<Function*>
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/Bitcode/BitcodeReader.h"
#include <cstdlib>  // getenv/strtoul ($cap inline threshold override)
#include <fstream>  // ECO_CAP_INLINE_LIST
#include <queue>
#include <map>
#include <set>
#include "llvm/Support/Format.h"
#include <chrono>
#include <string>
#include "llvm/IR/GlobalAlias.h"
#include "llvm/IR/GlobalIFunc.h"
#include "llvm/IR/GlobalValue.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/Intrinsics.h"                 // Intrinsic::trap
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"                    // call-census name cache
#include "llvm/Transforms/Utils/ModuleUtils.h"     // appendToGlobalCtors (call-census)
#include "llvm/Transforms/Utils/BasicBlockUtils.h" // SplitBlockAndInsertIfThen
#include "../allocator/Heap.hpp"                   // TAG_BITS, Elm::Tag_Forward

#include <cstddef>  // offsetof (string-length header offset)
#include <cstdint>

#include <array>    // call-census bucket filter
#include <cstring>  // strcmp (call-census env gate)
#include <atomic>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

using namespace llvm;

namespace eco {

char LoweringCancelled::ID = 0;

/// The index that `setPartitionIndex` last gave this thread, or -1 if it gave none. Diagnostic
/// output uses it to tell partitions apart. Only the workers of `EcoSplit` are given one, so other
/// concurrent lowerings can write the same diagnostic path.
static thread_local int tlPartitionIndex = -1;

void setPartitionIndex(int i) { tlPartitionIndex = i; }

std::string partitionDumpPath(StringRef path) {
    if (tlPartitionIndex < 0)
        return path.str();
    return path.str() + ".p" + std::to_string(tlPartitionIndex);
}

namespace {

/// A timing scope for one backend sub-phase, recorded from construction to destruction, or nothing
/// at all when there is no `LoweringStats`.
struct MaybeScope {
    /// Opens the scope `name` on `stats`, or does nothing when `stats` is null. `stats` must
    /// outlive this object.
    MaybeScope(eco::LoweringStats *stats, llvm::StringRef name) {
        if (stats)
            scope.emplace(*stats, name);
    }
    /// The open scope, or empty when nothing is recorded.
    std::optional<eco::LoweringStats::Scope> scope;
};

/// Returns whether the environment variable `key` is set to a non-empty value, whatever that value
/// is.
///
/// The GC-free and capacity-hoisting switches are on by default. Their one-line summaries are
/// printed only when the user set the variable, so an ordinary build prints nothing.
bool envNamed(const char *key) {
    const char *e = ::getenv(key);
    return e && *e;
}

// The GC-free and capacity-hoisting switches (`gcFreeLeafMode`, `capHoistMode`, `capHoistMaxBytes`,
// `capHoistFoldOwnMarkers`) are declared in `Passes/EcoCapHoistCore.h`, because the MLIR planning
// passes read the same switches.

/// Writes `m` as text IR to the path that `partitionDumpPath` gives for `path0`, and reports the
/// outcome on stderr under `tag`. A file that cannot be opened is reported and otherwise ignored.
void dumpIRTo(const Module &m, const std::string &path0, const char *tag) {
    const std::string path = partitionDumpPath(path0);
    std::error_code ec;
    raw_fd_ostream out(path, ec);
    if (!ec) {
        out << m;
        errs() << "[" << tag << "] Dumped " << tag << " IR to " << path
               << "\n";
    } else {
        errs() << "[" << tag << "] Error: could not open " << path << ": "
               << ec.message() << "\n";
    }
}

//===----------------------------------------------------------------------===//
// Call census.
//
// The census counts the call instructions that are left when an object is emitted, except those of
// inline assembly and LLVM intrinsics. That is after every inliner and all dead-code elimination,
// so a call that was inlined is not counted. The instrumentation is added in `emitObjectTo`,
// through which every object of this backend goes.
//
// It is on when `callCensusEnabled` returns true as an object is lowered; when it is off no code is
// added. The value "1" or "all" of `ECO_CALL_CENSUS` counts every bucket at run time. A comma list
// such as "elm,cap,helper" counts only those buckets, and the others still get a static tally of
// their call sites.
//
// The buckets are:
//   elm      generated Elm code, defined here or in another partition
//   kernel   Elm_Kernel_* and Eco_Kernel_* functions
//   cap      direct calls to a *$cap function
//   helper   the 5 entry points that dispatch a closure call. The indirect call
//            that one of them then makes is inside the runtime, and no bucket
//            counts it
//   runtime  the other eco_*, __eco_*, elm_* and Eco_Runtime_* functions
//   extern   libm and libc functions
//   indirect a call whose target is not a constant
//===----------------------------------------------------------------------===//

/// The census buckets. The runtime's table `kCallCensusKindNames` (`allocator/RuntimeExports.cpp`)
/// gives the names in this order and must change with it; nothing checks that it does. `CK_COUNT`
/// is the number of buckets.
enum CallCensusKind : uint8_t {
    CK_Elm = 0, CK_Kernel, CK_Cap, CK_Helper,
    CK_Runtime, CK_Extern, CK_Indirect, CK_COUNT
};

/// Returns the bucket name that `k` is printed and selected by, or "?" for a value that is not a
/// bucket. The result is a string literal.
const char *callCensusKindName(uint8_t k) {
    switch (k) {
    case CK_Elm:      return "elm";
    case CK_Kernel:   return "kernel";
    case CK_Cap:      return "cap";
    case CK_Helper:   return "helper";
    case CK_Runtime:  return "runtime";
    case CK_Extern:   return "extern";
    case CK_Indirect: return "indirect";
    }
    return "?";
}

} // namespace

bool callCensusEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_CALL_CENSUS");
        return e && *e && std::strcmp(e, "0") != 0;
    }();
    return on;
}

namespace {

/// Returns whether bucket `k` is counted at run time under the value of `ECO_CALL_CENSUS`: every
/// bucket for "1", "all" or an empty value, otherwise the buckets named in its comma list. An
/// unrecognised name selects nothing. The variable is read once per process.
bool callCensusKindCounted(uint8_t k) {
    static const auto counted = [] {
        std::array<bool, CK_COUNT> c{};
        const char *e = ::getenv("ECO_CALL_CENSUS");
        StringRef v = e ? e : "";
        if (v.empty() || v == "1" || v == "all") {
            c.fill(true);
            return c;
        }
        SmallVector<StringRef> toks;
        v.split(toks, ',', /*MaxSplit=*/-1, /*KeepEmpty=*/false);
        for (StringRef tok : toks)
            for (uint8_t i = 0; i < CK_COUNT; ++i)
                if (tok.trim() == callCensusKindName(i))
                    c[i] = true;
        return c;
    }();
    return counted[k];
}

/// Returns whether `n` names one of the closure-dispatch entry points that generated code calls.
/// `eco_pap_extend_l` is not one: it grows a partial application and never dispatches, so it counts
/// as runtime.
bool callCensusIsTrampoline(StringRef n) {
    return n == "eco_apply_closure" || n == "eco_apply_closure_eval" ||
           n == "eco_apply_closure_typed" ||
           n == "eco_closure_call_saturated" ||
           n == "eco_closure_call_saturated_eval";
}

/// Returns whether `n` names one of the libm or libc functions the census
/// counts as extern.
bool callCensusIsExtern(StringRef n) {
    static const std::set<std::string> externs = {
        "acos", "asin", "atan", "atan2", "sin", "cos", "tan", "exp",
        "log", "log2", "log10", "pow", "fmod", "floor", "ceil", "sqrt",
        "fabs", "trunc", "round", "ldexp",
        "memcpy", "memset", "memmove", "memcmp", "malloc", "free"};
    return externs.count(n.str()) != 0;
}

/// Returns the census bucket of the call target `fn`, already unwrapped from any statepoint and
/// stripped of casts. Null stands for an indirect call.
///
/// The bucket is chosen by name and never by `isDeclaration()`, because in a partition a callee
/// defined in another partition is a declaration.
uint8_t callCensusClassify(const Function *fn) {
    if (!fn)
        return CK_Indirect;
    StringRef n = fn->getName();
    if (callCensusIsTrampoline(n))
        return CK_Helper;
    if (n.ends_with("$cap"))
        return CK_Cap;
    if (n.starts_with("Elm_Kernel_") || n.starts_with("Eco_Kernel_"))
        return CK_Kernel;
    if (n.starts_with("eco_") || n.starts_with("__eco_") ||
        n.starts_with("elm_") || n.starts_with("Eco_Runtime_"))
        return CK_Runtime;
    if (callCensusIsExtern(n))
        return CK_Extern;
    return CK_Elm;
}

/// Adds the call census to `m`: a counter increment before each counted call, the tables naming
/// each site, and a constructor that registers them with `eco_call_census_register`. Prints the
/// static tally of each bucket to stderr. Adds nothing if `m` has no call to count, and does nothing
/// if `m` is already instrumented.
///
/// It may run at the same time on distinct modules. The tally on stderr is the only state they
/// share, and a mutex guards it. The increment is a plain load, add and store, so counts can be
/// lost when several threads run the code.
void instrumentCallCensus(Module &m) {
    if (m.getNamedGlobal("__eco_census_counts"))
        return; // idempotence guard

    struct Site {
        CallBase *cb;
        const Function *callee; // null for an indirect call
        uint8_t kind;
    };
    std::vector<Site> sites;
    uint64_t staticTally[CK_COUNT] = {};
    uint64_t skippedIntrinsics = 0;

    // Collect the sites first. Inserting code while iterating over a block would invalidate the
    // iteration, so the increments go in at the end.
    for (Function &f : m) {
        if (f.isDeclaration())
            continue;
        for (BasicBlock &bb : f)
            for (Instruction &inst : bb) {
                auto *cb = dyn_cast<CallBase>(&inst);
                if (!cb || cb->isInlineAsm())
                    continue;
                // A call that RS4GC wrapped carries its real callee inside the statepoint, so
                // unwrap it before the intrinsic test. `getCalledFunction` would return null where
                // the call's function type differs from the callee's, as it does on purpose in the
                // fast form of a closure call.
                const Value *target;
                if (auto *sp = dyn_cast<GCStatepointInst>(cb))
                    target = sp->getActualCalledOperand()
                                 ->stripPointerCastsAndAliases();
                else
                    target = cb->getCalledOperand()
                                 ->stripPointerCastsAndAliases();
                const Function *fn = dyn_cast<Function>(target);
                if (fn && (fn->isIntrinsic() ||
                           fn->getName().starts_with("llvm."))) {
                    ++skippedIntrinsics; // gc.relocate/result, memcpy, ...
                    continue;
                }
                uint8_t kind = callCensusClassify(fn);
                ++staticTally[kind];
                if (callCensusKindCounted(kind))
                    sites.push_back({cb, fn, kind});
            }
    }

    // Printed under a mutex, because partition threads run this at the same time.
    {
        static std::mutex tallyMu;
        std::lock_guard<std::mutex> lock(tallyMu);
        errs() << "[call-census] partition sites:";
        for (uint8_t k = 0; k < CK_COUNT; ++k)
            errs() << " " << callCensusKindName(k) << "=" << staticTally[k];
        errs() << " skipped_intrinsics=" << skippedIntrinsics
               << " counted=" << sites.size() << "\n";
    }
    if (sites.empty())
        return; // nothing to register

    // The tables and the registration constructor. All are private; the constructor's call into the
    // runtime keeps the tables alive.
    LLVMContext &ctx = m.getContext();
    auto *i64Ty = Type::getInt64Ty(ctx);
    auto *i8Ty = Type::getInt8Ty(ctx);
    auto *ptrTy = PointerType::get(ctx, 0);
    const uint64_t n = sites.size();

    auto *countsTy = ArrayType::get(i64Ty, n);
    auto *counts = new GlobalVariable(
        m, countsTy, /*isConstant=*/false, GlobalValue::PrivateLinkage,
        ConstantAggregateZero::get(countsTy), "__eco_census_counts");
    counts->setAlignment(Align(8));

    StringMap<Constant *> nameCache;
    auto nameStr = [&](StringRef s) -> Constant * {
        auto it = nameCache.find(s);
        if (it != nameCache.end())
            return it->second;
        Constant *data = ConstantDataArray::getString(ctx, s, true);
        auto *gv = new GlobalVariable(m, data->getType(), /*isConstant=*/true,
                                      GlobalValue::PrivateLinkage, data,
                                      "__eco_census_str");
        gv->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
        nameCache[s] = gv;
        return gv;
    };

    SmallVector<Constant *> nameConsts, kindConsts;
    nameConsts.reserve(n);
    kindConsts.reserve(n);
    for (const Site &s : sites) {
        nameConsts.push_back(
            nameStr(s.callee ? s.callee->getName() : StringRef("<indirect>")));
        kindConsts.push_back(ConstantInt::get(i8Ty, s.kind));
    }
    auto *namesTy = ArrayType::get(ptrTy, n);
    auto *names = new GlobalVariable(
        m, namesTy, /*isConstant=*/true, GlobalValue::PrivateLinkage,
        ConstantArray::get(namesTy, nameConsts), "__eco_census_names");
    auto *kindsTy = ArrayType::get(i8Ty, n);
    auto *kinds = new GlobalVariable(
        m, kindsTy, /*isConstant=*/true, GlobalValue::PrivateLinkage,
        ConstantArray::get(kindsTy, kindConsts), "__eco_census_kinds");

    FunctionCallee reg = m.getOrInsertFunction(
        "eco_call_census_register",
        FunctionType::get(Type::getVoidTy(ctx), {ptrTy, ptrTy, ptrTy, i64Ty},
                          /*isVarArg=*/false));

    auto *ctorTy = FunctionType::get(Type::getVoidTy(ctx), false);
    Function *ctor = Function::Create(ctorTy, GlobalValue::PrivateLinkage,
                                      "__eco_census_ctor", &m);
    IRBuilder<> cb(BasicBlock::Create(ctx, "entry", ctor));
    cb.CreateCall(reg, {counts, names, kinds, ConstantInt::get(i64Ty, n)});
    cb.CreateRetVoid();
    appendToGlobalCtors(m, ctor, /*Priority=*/65535);

    // The increments, immediately before each counted call. That is legal even for a `musttail`
    // call, whose constraints bind only what follows it.
    for (uint64_t i = 0; i < n; ++i) {
        IRBuilder<> ib(sites[i].cb);
        Value *slot = ib.CreateConstInBoundsGEP2_64(countsTy, counts, 0, i);
        Value *cur = ib.CreateLoad(i64Ty, slot);
        Value *inc = ib.CreateAdd(cur, ConstantInt::get(i64Ty, 1));
        ib.CreateStore(inc, slot);
    }
}

/// Moves every `gc.relocate` in `m` that the optimizer has sunk back up to its statepoint.
///
/// The optimizer runs after RS4GC here, and to it a relocate is a pure call, which InstCombine sinks to its single use.
/// Instruction selection lowers a relocate, where it stands, to a load of the statepoint's spill slot. A later
/// statepoint may use the slot for something else, so no statepoint may lie between a relocate and its own. The only
/// operand that is not a constant is the token, so a relocate can always stand right after its statepoint.
static void raiseRelocates(Module &m) {
    for (Function &f : m) {
        SmallVector<GCRelocateInst *> sunk;
        for (BasicBlock &b : f) {
            const Value *last = nullptr;     // The last statepoint in the block so far.
            for (Instruction &i : b) {
                if (isa<GCStatepointInst>(i)) {
                    last = &i;
                } else if (auto *r = dyn_cast<GCRelocateInst>(&i)) {
                    const Value *own = r->getArgOperand(0);
                    if (own != last && isa<CallInst>(own)) sunk.push_back(r);
                }
            }
        }
        for (GCRelocateInst *r : sunk) r->moveAfter(cast<Instruction>(r->getArgOperand(0)));
    }
}

/// Emits `m` as an object file into `dest` using `tm`, adding the call census first when it is
/// enabled. Every object of the backend is emitted here.
///
/// Returns an error if a function with a statepoint has no frame pointer (see
/// `checkStatepointFramePointers`) or `tm` cannot emit objects.
Error emitObjectTo(Module &m, TargetMachine &tm, raw_pwrite_stream &dest) {
    raiseRelocates(m);
    if (auto err = checkStatepointFramePointers(m))
        return err;
    if (callCensusEnabled())
        instrumentCallCensus(m);
    legacy::PassManager emitPM;
    if (tm.addPassesToEmitFile(emitPM, dest, nullptr,
                                CodeGenFileType::ObjectFile))
        return createStringError(std::errc::not_supported,
            "Target machine can't emit object files");

    emitPM.run(m);
    return Error::success();
}

/// Emits `m` as an object file at `path` using `tm`, as `emitObjectTo` does. Returns an error if
/// the file cannot be opened or the emission fails.
Error emitObjectFile(Module &m, TargetMachine &tm, const std::string &path) {
    std::error_code ec;
    raw_fd_ostream dest(path, ec, sys::fs::OF_None);
    if (ec)
        return createStringError(ec,
            "Could not open object file output '" + path + "': " +
            ec.message());
    if (Error err = emitObjectTo(m, tm, dest))
        return err;
    dest.flush();
    return Error::success();
}

/// Returns the `PassBuilder` optimization level for the code generation level `lvl`.
///
/// The function simplification pipeline does not accept O0, so `None`, for which no caller
/// optimizes, gives O2 as `Default` does.
OptimizationLevel toOptLevel(CodeGenOptLevel lvl) {
    switch (lvl) {
    case CodeGenOptLevel::Less:
        return OptimizationLevel::O1;
    case CodeGenOptLevel::Aggressive:
        return OptimizationLevel::O3;
    case CodeGenOptLevel::Default:
    default:
        return OptimizationLevel::O2;
    }
}

// Per-pass optimizer timing. When `ECO_OPT_PASS_TIMES` is set, the pipelines that optimize a module
// in this file charge each new-pass-manager pass and analysis its exclusive wall time, and
// `printOptPassTimes` prints the totals over all threads. When it is unset no timing
// callback is registered.

/// Returns whether `ECO_OPT_PASS_TIMES` is set, to any value. It is read once per process.
bool optPassTimesEnabled() {
    static const bool on = ::getenv("ECO_OPT_PASS_TIMES") != nullptr;
    return on;
}
/// The process-wide pass-time totals, keyed by pass name.
struct OptPassTimesGlobal {
    std::mutex mu;  ///< Guards `total`.
    llvm::StringMap<std::pair<double, uint64_t>> total; ///< Seconds and number of runs.
};
/// Returns the process-wide totals, created on first use. The reference is valid until the process
/// exits.
OptPassTimesGlobal &optPassTimesGlobal() {
    static OptPassTimesGlobal g;
    return g;
}
/// The pass timings of one pipeline run on one thread, added to the process-wide totals when the
/// timer is destroyed. Each pass is charged its own time minus the time of the passes nested inside
/// it.
///
/// `attach` registers callbacks that capture `this`, so the timer must stay where it is and outlive
/// every pipeline run with the callbacks it was attached to.
struct OptPassTimer {
    using Clock = std::chrono::steady_clock;
    /// A pass or analysis that has started and not finished.
    struct Frame {
        std::string name;
        Clock::time_point start;
        /// The seconds spent in passes nested directly inside this one.
        double child = 0;
    };
    /// The open frames, outermost first.
    std::vector<Frame> stack;
    /// This timer's totals by pass name: seconds and number of runs.
    llvm::StringMap<std::pair<double, uint64_t>> local;

    /// Opens a frame for the pass or analysis `name`.
    void push(std::string name) { stack.push_back({std::move(name), Clock::now()}); }
    /// Closes the innermost frame and charges its exclusive time. Does nothing when no frame is
    /// open.
    void pop() {
        if (stack.empty())
            return;
        Frame f = std::move(stack.back());
        stack.pop_back();
        double el = std::chrono::duration<double>(Clock::now() - f.start).count();
        auto &e = local[f.name];
        e.first += el - f.child;
        e.second += 1;
        if (!stack.empty())
            stack.back().child += el;
    }
    /// Registers this timer's callbacks on `pic`.
    void attach(PassInstrumentationCallbacks &pic) {
        pic.registerBeforeNonSkippedPassCallback(
            [this](StringRef p, IRUnitRef) { push(p.str()); });
        pic.registerAfterPassCallback(
            [this](StringRef, IRUnitRef, const PreservedAnalyses &) { pop(); });
        pic.registerAfterPassInvalidatedCallback(
            [this](StringRef, const PreservedAnalyses &) { pop(); });
        pic.registerBeforeAnalysisCallback(
            [this](StringRef p, IRUnitRef) { push(("analysis: " + p).str()); });
        pic.registerAfterAnalysisCallback([this](StringRef, IRUnitRef) { pop(); });
    }
    ~OptPassTimer() {
        auto &g = optPassTimesGlobal();
        std::lock_guard<std::mutex> lock(g.mu);
        for (auto &kv : local) {
            auto &e = g.total[kv.first()];
            e.first += kv.second.first;
            e.second += kv.second.second;
        }
    }
};
/// Optimizes `m` in place with the pipeline of the `Dev` tier. Calls to `alwaysinline` functions
/// are inlined, and then LLVM's per-function simplification pipeline runs at the level `toOptLevel`
/// gives for `optLevel`. Always returns success.
///
/// There is no cost-model inliner, so each function is optimized on its own, which saves compile
/// time. Once `cancel`, when not null, is set, the remaining optional passes are skipped.
Error runNoInlineFunctionPipeline(Module &m, TargetMachine *tm,
                                  CodeGenOptLevel optLevel,
                                  const std::atomic<bool> *cancel = nullptr) {
    PassInstrumentationCallbacks pic;
    // A cancelled job does not return success, so skipping passes is harmless.
    if (cancel)
        pic.registerShouldRunOptionalPassCallback([cancel](StringRef, IRUnitRef) {
            return !cancel->load(std::memory_order_relaxed);
        });
    std::optional<OptPassTimer> timer;
    if (optPassTimesEnabled()) {
        timer.emplace();
        timer->attach(pic);
    }
    PassBuilder PB(tm, PipelineTuningOptions(), std::nullopt, &pic);
    LoopAnalysisManager LAM;
    FunctionAnalysisManager FAM;
    CGSCCAnalysisManager CGAM;
    ModuleAnalysisManager MAM;
    PB.registerModuleAnalyses(MAM);
    PB.registerCGSCCAnalyses(CGAM);
    PB.registerFunctionAnalyses(FAM);
    PB.registerLoopAnalyses(LAM);
    PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);

    ModulePassManager MPM;
    MPM.addPass(AlwaysInlinerPass());
    MPM.addPass(createModuleToFunctionPassAdaptor(
        PB.buildFunctionSimplificationPipeline(
            toOptLevel(optLevel),
            ThinOrFullLTOPhase::None)));
    MPM.run(m, MAM);
    return Error::success();
}

/// Optimizes `m` in place with eco's whole-module pipeline at the level `toOptLevel` gives for
/// `optLevel`. Always returns success.
///
/// This is LLVM's per-module default pipeline with loop unrolling and interleaving on, and with two
/// changes. SLP and loop vectorization are off, because eco code is mostly pointer chasing and
/// little gain from vector registers is expected. And `CalledValuePropagationPass` is skipped,
/// because it only attaches `!callees` metadata, and after RS4GC an indirect call that can collect
/// is a statepoint.
///
/// `cancel`, when not null, is a JIT unit's cancellation flag. Once it is set, the remaining
/// optional passes are skipped, and the caller must discard the module. While it is clear every
/// other pass runs.
Error runEcoModuleOpt(Module &m, TargetMachine *tm, CodeGenOptLevel optLevel,
                      const std::atomic<bool> *cancel = nullptr) {
    OptimizationLevel ol = toOptLevel(optLevel);
    PipelineTuningOptions pto;
    pto.LoopUnrolling = true;
    pto.LoopInterleaving = true;
    pto.LoopVectorization = false;
    pto.SLPVectorization = false;

    PassInstrumentationCallbacks pic;
    pic.registerShouldRunOptionalPassCallback([cancel](StringRef pass, IRUnitRef) {
        if (cancel && cancel->load(std::memory_order_relaxed))
            return false;
        return pass != "CalledValuePropagationPass";
    });
    std::optional<OptPassTimer> timer;
    if (optPassTimesEnabled()) {
        timer.emplace();
        timer->attach(pic);
    }

    PassBuilder PB(tm, pto, std::nullopt, &pic);
    LoopAnalysisManager LAM;
    FunctionAnalysisManager FAM;
    CGSCCAnalysisManager CGAM;
    ModuleAnalysisManager MAM;
    PB.registerModuleAnalyses(MAM);
    PB.registerCGSCCAnalyses(CGAM);
    PB.registerFunctionAnalyses(FAM);
    PB.registerLoopAnalyses(LAM);
    PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);

    ModulePassManager MPM;
    if (ol == OptimizationLevel::O0)
        MPM.addPass(PB.buildO0DefaultPipeline(ol));
    else
        MPM.addPass(PB.buildPerModuleDefaultPipeline(ol));
    MPM.run(m, MAM);
    return Error::success();
}

/// Optimizes one partition module in place for the tier `mode`: `Cgu` runs `runEcoModuleOpt`, and
/// any other value runs `runNoInlineFunctionPipeline`. `cancel` is as they say.
Error optimizePartitionModule(Module &m, TargetMachine *tm, ParallelOpt mode,
                              CodeGenOptLevel optLevel,
                              const std::atomic<bool> *cancel = nullptr) {
    if (mode == ParallelOpt::Cgu) {
        return runEcoModuleOpt(m, tm, optLevel, cancel);
    }
    return runNoInlineFunctionPipeline(m, tm, optLevel, cancel);
}

// The check of GC-free stamps across partitions. A `gc-leaf-function` declaration in one partition
// is sound only if the function's definition, in whichever partition owns it, carries the stamp
// too, and no check inside one partition can see that. Each partition reports what it defines,
// stamps and declares as leaf after its RS4GC, and the reports are joined afterwards.

/// Adds to `r` the defined functions of `m`, those of them stamped `gc-leaf-function`, and the
/// declarations and import copies that carry the attribute. Adds nothing unless the GC-free mode is
/// `Stamp`.
static void collectGcLeafReport(const Module &m, GcLeafPartitionReport &r) {
    if (gcFreeLeafMode() != GcFreeMode::Stamp)
        return;
    for (const Function &f : m) {
        const bool leaf = f.hasFnAttribute("gc-leaf-function");
        // An import copy is checked as a declaration is: its owner must be stamped too.
        if (f.isDeclaration() || f.hasAvailableExternallyLinkage()) {
            if (leaf)
                r.leafDecls.push_back(f.getName().str());
            continue;
        }
        r.allDefs.push_back(f.getName().str());
        if (leaf)
            r.stampedDefs.push_back(f.getName().str());
    }
}

/// Does the work of `joinPartitionGcLeafReports`. It also prints counts to stderr when
/// `ECO_GCFREE_PLAN_STATS` is set to a non-empty value that does not start with "0".
Error checkCrossPartitionGcLeaf(
    const std::vector<GcLeafPartitionReport> &reports) {
    if (gcFreeLeafMode() != GcFreeMode::Stamp)
        return Error::success();
    llvm::StringSet<> defs, stamped;
    for (const auto &r : reports) {
        for (const auto &n : r.allDefs)
            defs.insert(n);
        for (const auto &n : r.stampedDefs)
            stamped.insert(n);
    }
    unsigned decls = 0, checked = 0;
    for (const auto &r : reports)
        for (const auto &n : r.leafDecls) {
            ++decls;
            if (!defs.contains(n))
                continue; // a runtime or kernel function, which is trusted
            ++checked;
            if (!stamped.contains(n))
                return createStringError(
                    std::errc::invalid_argument,
                    "cross-partition gc-leaf declaration '%s' has an "
                    "unstamped owner (CGEN_072 X)",
                    n.c_str());
        }
    if (const char *e = ::getenv("ECO_GCFREE_PLAN_STATS"); e && *e && *e != '0')
        errs() << "[gcfree-x] partitions=" << reports.size()
               << " decls=" << decls << " checked=" << checked << "\n";
    return Error::success();
}

/// Splits `m` with `llvm::SplitModule` into `numPartitions` parts and emits part i to `paths[i]`,
/// each on its own thread. `paths` must have `numPartitions` entries. The split modifies `m`
/// itself: its local symbols are given external linkage. If the split should make fewer parts, the
/// remaining paths get empty objects, so that a linker can read every file.
///
/// Each worker runs, in order:
/// - RS4GC with `*partitionRS4GC`, when it is not null; when it is null the caller must have run
///   RS4GC on `m` already;
/// - the optimization for `perPartitionMode`, unless it is `None`;
/// - object emission.
///
/// After every worker has finished, the gc-leaf reports are joined as `checkCrossPartitionGcLeaf`
/// describes. Returns an error if `paths` has the wrong length or the split makes no part, otherwise
/// the first worker error in partition order, otherwise the result of the join. A failure to emit an
/// empty object is ignored. `stats`, when not null, is recorded into from every worker.
///
/// Correctness rests on three facts. The split runs with `PreserveLocals` false, so a local global
/// that several parts refer to is externalized with one definition rather than copied, and a global
/// that is a GC root keeps exactly one definition. Each part travels as bitcode into its own
/// `LLVMContext` and gets its own `TargetMachine`, because neither can be shared across threads.
/// Each part emits its own stack map section, and the runtime's stack-map parser reads every
/// section the linker concatenates.
Error emitObjectFilesSplit(Module &m, unsigned numPartitions,
                           const std::vector<std::string> &paths,
                           CodeGenOptLevel optLevel,
                           ParallelOpt perPartitionMode,
                           eco::LoweringStats *stats,
                           const RS4GCOptions *partitionRS4GC) {
    if (paths.size() != numPartitions)
        return createStringError(std::errc::invalid_argument,
            "emitObjectFilesSplit: paths count != numPartitions");

    // `SplitModule` hands over one part at a time on this thread. Each part is serialized here,
    // because an `LLVMContext` is not thread-safe, and its worker starts at once, so the remaining
    // parts are cloned and serialized while the first workers run.
    std::vector<SmallString<0>> bitcodes(numPartitions);
    std::atomic<unsigned> nextFail{0};
    std::vector<std::string> errs(numPartitions);
    std::vector<std::thread> threads;
    threads.reserve(numPartitions);
    std::vector<GcLeafPartitionReport> gcReports(numPartitions);

    auto worker = [&, optLevel, perPartitionMode](unsigned i) {
        LLVMContext ctx;
        auto buf = MemoryBuffer::getMemBuffer(
            StringRef(bitcodes[i].data(), bitcodes[i].size()),
            "eco-partition", /*RequiresNullTerminator=*/false);
        auto modOr = parseBitcodeFile(buf->getMemBufferRef(), ctx);
        if (!modOr) {
            errs[i] = "parseBitcodeFile failed for partition " +
                      std::to_string(i);
            nextFail++;
            return;
        }
        std::unique_ptr<Module> mod = std::move(*modOr);
        auto tm = createEcoTargetMachine(*mod, static_cast<unsigned>(optLevel));
        if (!tm) {
            errs[i] = "createEcoTargetMachine failed for partition " +
                      std::to_string(i);
            nextFail++;
            return;
        }
        // RS4GC works function by function, and the split preserves the `gc-leaf-function`
        // attributes that it reads, so running it on a part gives the same result as on the whole
        // module.
        if (partitionRS4GC) {
            MaybeScope s(stats, "  partition RS4GC (sum over workers)");
            runRS4GCAndMaybeFramePointers(*mod, *partitionRS4GC);
        }
        collectGcLeafReport(*mod, gcReports[i]);
        if (perPartitionMode != ParallelOpt::None) {
            MaybeScope s(stats, "  partition opt (sum over workers)");
            if (auto err = optimizePartitionModule(
                    *mod, tm.get(), perPartitionMode, optLevel)) {
                errs[i] = "partition opt failed for partition " +
                          std::to_string(i) + ": " +
                          toString(std::move(err));
                nextFail++;
                return;
            }
        }
        MaybeScope s(stats, "  partition emit (sum over workers)");
        if (auto err = emitObjectFile(*mod, *tm, paths[i])) {
            errs[i] = "emitObjectFile failed for partition " +
                      std::to_string(i) + ": " + toString(std::move(err));
            nextFail++;
            return;
        }
    };

    unsigned idx = 0;
    {
        MaybeScope s(stats, "  split + bitcode serialize (serial)");
        SplitModule(
            m, numPartitions,
            [&](std::unique_ptr<Module> mp) {
                if (idx < numPartitions) {
                    {
                        raw_svector_ostream os(bitcodes[idx]);
                        WriteBitcodeToFile(*mp, os);
                    }
                    // Free the part before its worker starts, which makes its own from the bitcode.
                    mp.reset();
                    threads.emplace_back(worker, idx);
                }
                ++idx;
            },
            /*PreserveLocals=*/false);
    }

    unsigned produced = std::min(idx, numPartitions);
    if (produced == 0)
        return createStringError(std::errc::invalid_argument,
            "emitObjectFilesSplit: SplitModule produced no partitions");

    {
        MaybeScope s(stats, "  parallel opt+emit drain (post-split wait)");
        for (auto &t : threads)
            t.join();
    }

    // A failure here is ignored.
    for (unsigned i = produced; i < numPartitions; ++i) {
        LLVMContext ctx;
        Module empty("eco-empty-partition", ctx);
        empty.setTargetTriple(m.getTargetTriple());
        empty.setDataLayout(m.getDataLayout());
        auto tm = createEcoTargetMachine(empty,
                                         static_cast<unsigned>(optLevel));
        if (tm)
            if (auto err = emitObjectFile(empty, *tm, paths[i]))
                consumeError(std::move(err));
    }

    if (nextFail.load() != 0) {
        for (auto &e : errs)
            if (!e.empty())
                return createStringError(std::errc::io_error, "%s", e.c_str());
    }
    return checkCrossPartitionGcLeaf(gcReports);
}


/// Gives every local symbol of `m` external linkage with hidden visibility, and a name if it has
/// none, so that references between partitions resolve at link time when each partition keeps only
/// its own definitions. `llvm::SplitModule` does the same with `PreserveLocals` false.
void externalizeAllLocals(Module &m) {
    auto ext = [](GlobalValue &GV) {
        if (GV.hasLocalLinkage()) {
            // setVisibility(Hidden) requires non-local linkage, so promote first.
            GV.setLinkage(GlobalValue::ExternalLinkage);
            GV.setVisibility(GlobalValue::HiddenVisibility);
        }
        if (!GV.hasName())
            GV.setName("__eco_lazysplit"); // symbol table auto-uniquifies
    };
    for (Function &F : m.functions())
        ext(F);
    for (GlobalVariable &G : m.globals())
        ext(G);
    for (GlobalAlias &A : m.aliases())
        ext(A);
    for (GlobalIFunc &I : m.ifuncs())
        ext(I);
}


/// Returns whether `u` uses its value as the callee of a call: as the called operand, or as the
/// target (operand 2) of a `gc.statepoint`.
bool isCalleeUse(const Use &u) {
    auto *cb = dyn_cast<CallBase>(u.getUser());
    if (!cb)
        return false;
    if (cb->isCallee(&u))
        return true;
    if (const Function *f = cb->getCalledFunction())
        return f->getIntrinsicID() == Intrinsic::experimental_gc_statepoint &&
               u.getOperandNo() == 2;
    return false;
}

/// Rewrites the calls that a lazy JIT unit makes out of its object, so that each goes through a
/// pointer in memory rather than through a stub that the linker would add. It runs after
/// `renameLazyUnitBodies`.
///
/// - A call of another unit's function `n`, which is a hidden declaration or a hidden import copy
///   that the optimizer did not inline, loads the word `__eco_slot.n` and calls through it. The
///   word leads to the body once its unit is published, and to the lazy entry, which has the unit
///   lowered, before that. The load is volatile, so that no later pass hoists a lazy entry's
///   address out of a loop. The call site keeps its attributes and, if it is a statepoint, its
///   stack map record.
/// - A call of a runtime, kernel or libc function goes through the GOT: the function gets
///   `nonlazybind`, and `RtLibUseGOT` does the same for the library calls that code generation
///   adds.
void applyLazyCallForms(Module &m) {
    LLVMContext &ctx = m.getContext();
    PointerType *ptrTy = PointerType::get(ctx, 0);
    for (Function &f : m)
        if (f.isDeclaration() && !f.isIntrinsic() && !f.hasHiddenVisibility() && !f.use_empty())
            f.addFnAttr(Attribute::NonLazyBind);
    m.setRtLibUseGOT();
    SmallVector<Function *, 64> targets;
    for (Function &f : m)
        if (!f.isIntrinsic() && !f.use_empty() && f.hasHiddenVisibility() &&
            (f.isDeclaration() || f.hasAvailableExternallyLinkage()))
            targets.push_back(&f);
    for (Function *f : targets) {
        GlobalVariable *slot = nullptr;
        SmallVector<Use *, 16> calls;
        for (Use &u : f->uses())
            if (isCalleeUse(u))
                calls.push_back(&u);
        for (Use *u : calls) {
            if (!slot) {
                std::string name = "__eco_slot." + f->getName().str();
                slot = m.getGlobalVariable(name);
                if (!slot) {
                    slot = new GlobalVariable(m, ptrTy, /*isConstant=*/false,
                                              GlobalValue::ExternalLinkage, nullptr, name);
                    slot->setVisibility(GlobalValue::HiddenVisibility);
                    slot->setDSOLocal(true);
                }
            }
            auto *cb = cast<CallBase>(u->getUser());
            IRBuilder<> b(cb);
            LoadInst *target = b.CreateAlignedLoad(ptrTy, slot, Align(8), f->getName() + ".slot");
            target->setVolatile(true);
            u->set(target);
        }
    }
}

/// Renames each owned definition `n` of `m` to `names.bodyPrefix` plus `n`, and creates a hidden
/// external declaration `n` with the same type, calling convention and attributes, which stands for
/// the function's stub. Every use that is not the callee of a call moves to the declaration, and
/// direct calls inside the unit keep the body. An import copy is not owned, so it keeps its name,
/// and `applyLazyCallForms` then handles the calls to it that were not inlined.
///
/// Fills `names.bodies`. Returns an error if an owned function has no definition, or if the name of
/// a body is taken. The functions before it have then been renamed.
Error renameLazyUnitBodies(Module &m, LazyUnitNames &names) {
    names.bodies.clear();
    names.bodies.reserve(names.owned.size());
    for (const std::string &n : names.owned) {
        Function *body = m.getFunction(n);
        if (!body || body->isDeclaration())
            return createStringError(std::errc::invalid_argument,
                                     "lazy unit: owned function '%s' has no "
                                     "definition after optimisation",
                                     n.c_str());
        std::string bodyName = names.bodyPrefix + n;
        body->setName(bodyName);
        if (body->getName() != bodyName)
            return createStringError(std::errc::invalid_argument,
                                     "lazy unit: '%s' is already defined",
                                     bodyName.c_str());
        Function *stub = Function::Create(body->getFunctionType(),
                                          GlobalValue::ExternalLinkage, n, m);
        stub->setCallingConv(body->getCallingConv());
        stub->setAttributes(body->getAttributes());
        stub->setVisibility(GlobalValue::HiddenVisibility);
        stub->setDSOLocal(true);
        // Every use moves to the stub, constant users included, and then each callee use moves back
        // to the body.
        body->replaceAllUsesWith(stub);
        SmallVector<Use *, 16> calls;
        for (Use &u : stub->uses())
            if (isCalleeUse(u))
                calls.push_back(&u);
        for (Use *u : calls)
            u->set(body);
        names.bodies.push_back(std::move(bodyName));
    }
    return Error::success();
}

/// Adds the code that counts how often the unit runs, by which `eco-run` finds the units to lower
/// at tier 1. Does nothing when `names.counting` is `None`.
///
/// Each function in `names.bodies` adds 1 to the unit's counter word, the external hidden i64
/// `__eco_count.<owned[0]>` that the engine defines:
///
///    %c  = load i64, ptr @__eco_count.<head>, align 8
///    %c1 = add i64 %c, 1
///    store i64 %c1, ptr @__eco_count.<head>, align 8
///
/// It does so in the entry block after the allocas and, under `EntriesAndLoops`, before the
/// terminator of every loop latch. A block that is the latch of two loops counts once. A cycle that
/// is not a natural loop has no latch and is not counted. A `naked` body is skipped.
///
/// The access is neither volatile nor atomic: only the thread that runs Elm code writes the word,
/// and the engine reads it as a hint. The code goes in after RS4GC and the optimizer and adds no
/// call, so it adds no stack map record.
void addUnitCounters(Module &m, const LazyUnitNames &names) {
    if (names.counting == UnitCounting::None || names.owned.empty())
        return;
    LLVMContext &ctx = m.getContext();
    IntegerType *i64 = Type::getInt64Ty(ctx);
    const std::string name = std::string(kUnitCounterPrefix) + names.owned[0];
    GlobalVariable *counter = m.getGlobalVariable(name, /*AllowInternal=*/true);
    if (!counter) {
        counter = new GlobalVariable(m, i64, /*isConstant=*/false, GlobalValue::ExternalLinkage,
                                     nullptr, name);
        counter->setVisibility(GlobalValue::HiddenVisibility);
        counter->setDSOLocal(true);
        counter->setAlignment(Align(8));
    }
    auto bump = [&](IRBuilder<> &b) {
        LoadInst *c = b.CreateAlignedLoad(i64, counter, Align(8), "eco.count");
        b.CreateAlignedStore(b.CreateAdd(c, ConstantInt::get(i64, 1), "eco.count.next"), counter,
                             Align(8));
    };
    for (const std::string &bodyName : names.bodies) {
        Function *f = m.getFunction(bodyName);
        if (!f || f->isDeclaration() || f->hasFnAttribute(Attribute::Naked))
            continue;
        BasicBlock &entry = f->getEntryBlock();
        {
            IRBuilder<> b(&entry, entry.getFirstNonPHIOrDbgOrAlloca());
            bump(b);
        }
        if (names.counting != UnitCounting::EntriesAndLoops)
            continue;
        DominatorTree dt(*f);
        LoopInfo li(dt);
        SmallPtrSet<BasicBlock *, 8> done;
        for (Loop *loop : li.getLoopsInPreorder()) {
            SmallVector<BasicBlock *, 4> latches;
            loop->getLoopLatches(latches);
            for (BasicBlock *latch : latches) {
                if (!done.insert(latch).second)
                    continue;
                IRBuilder<> b(latch->getTerminator());
                bump(b);
            }
        }
    }
}

} // namespace

Error joinPartitionGcLeafReports(
    const std::vector<GcLeafPartitionReport> &reports) {
    return checkCrossPartitionGcLeaf(reports);
}

unsigned choosePartitionCountForCount(unsigned numDefinedFns, unsigned request,
                                      bool eligible) {
    if (!eligible || request == 1)
        return 1;
    // A split must pay for its threads and its link. `ECO_SPLIT_MIN_FUNCS` lets tests force a split
    // on a small program. 256 and the 128 below are tuned values.
    static const unsigned kMinFnsToSplit = [] {
        if (const char *e = ::getenv("ECO_SPLIT_MIN_FUNCS"))
            return (unsigned)strtoul(e, nullptr, 10);
        return 256u;
    }();
    if (numDefinedFns < kMinFnsToSplit)
        return 1;
    unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    // Automatic makes up to 4 partitions per core. By default `EcoSplit` runs at most one per core
    // at a time, so smaller partitions keep less LLVM IR live at once with the same parallelism.
    unsigned want = (request == 0) ? 4 * cores : request;
    // An explicit count is taken as given, except that no partition is left without a function.
    // Automatic makes about one partition per 128 functions, and at least 2.
    if (request != 0)
        return std::max(1u, std::min(want, numDefinedFns));
    unsigned bySize = std::max(2u, numDefinedFns / 128u);
    return std::min(want, bySize);
}

namespace {

/// Returns the partition count that `choosePartitionCountForCount` gives for the number of
/// functions `m` defines, import copies included.
unsigned choosePartitionCount(const Module &m, unsigned request, bool eligible) {
    unsigned numDefinedFns = 0;
    for (const Function &F : m)
        if (!F.isDeclaration())
            ++numDefinedFns;
    return choosePartitionCountForCount(numDefinedFns, request, eligible);
}

} // namespace

std::vector<const char *> defaultCodegenArgs() {
#if defined(__x86_64__) || defined(_M_X64)
    return {"-x86-experimental-pref-innermost-loop-alignment=5"};
#else
    return {};
#endif
}

std::vector<const char *> withDefaultCodegenArgs(int argc, char **argv) {
    std::vector<const char *> out(argv, argv + argc);
    for (const char *d : defaultCodegenArgs()) {
        StringRef name = StringRef(d).ltrim('-').split('=').first;
        bool given = false;
        for (int i = 1; i < argc; ++i)
            given |= StringRef(argv[i]).ltrim('-').split('=').first == name;
        if (!given)
            out.push_back(d);
    }
    return out;
}

void setDefaultCodegenOptions() {
    static std::once_flag once;
    std::call_once(once, [] {
        std::vector<const char *> args = {"eco"};
        for (const char *d : defaultCodegenArgs())
            args.push_back(d);
        if (args.size() > 1)
            cl::ParseCommandLineOptions((int)args.size(), args.data(), "",
                                        &nulls());
    });
}

std::unique_ptr<TargetMachine> createEcoTargetMachine(Module &module,
                                                      unsigned optLevel,
                                                      const EcoObjectCodegenOptions &codegen) {
    std::string triple = sys::getDefaultTargetTriple();
#if defined(__APPLE__) && defined(ECO_MACOS_MIN)
    // The objects' minimum macOS version is the one eco and the runtime archives are built for, not
    // the darwin<N> version of the host LLVM was built on.
    triple = Triple(Triple(triple).getArchName(), "apple",
                    std::string("macosx") + ECO_MACOS_MIN)
                 .str();
#endif
    module.setTargetTriple(Triple(triple));

    std::string error;
    const Target *target = TargetRegistry::lookupTarget(module.getTargetTriple(), error);
    if (!target) {
        errs() << "Error: Could not find target: " << error << "\n";
        return nullptr;
    }

    TargetOptions targetOpts;
    // Sections of their own let a `--gc-sections` link drop dead code and data. Such a link must
    // keep the .llvm_stackmaps section explicitly, because nothing refers to it.
    targetOpts.FunctionSections = codegen.functionSections;
    targetOpts.DataSections = true;
    if (codegen.dwarfUnwindAlways)
        targetOpts.MCOptions.EmitDwarfUnwind = EmitDwarfUnwindType::Always;
    if (codegen.useInitArray)
        targetOpts.UseInitArray = true;
    auto codeGenOpt = static_cast<CodeGenOptLevel>(std::min(optLevel, 3u));

    TargetMachine *tm = target->createTargetMachine(
        Triple(triple), kEcoTargetCPU, kEcoTargetFeatures, targetOpts,
        Reloc::PIC_, CodeModel::Small, codeGenOpt);
    if (!tm) {
        errs() << "Error: Could not create TargetMachine\n";
        return nullptr;
    }

    module.setDataLayout(tm->createDataLayout());
    return std::unique_ptr<TargetMachine>(tm);
}

EcoTargetIdentity ecoTargetIdentity(const EcoObjectCodegenOptions &codegen) {
    LLVMContext ctx;
    Module scratch("eco-target-identity", ctx);
    std::unique_ptr<TargetMachine> tm = createEcoTargetMachine(scratch, 0, codegen);
    if (!tm)
        return {};
    return {tm->getTargetTriple().str(), tm->getTargetCPU().str(),
            tm->getTargetFeatureString().str()};
}

/// Returns whether `f` is an import copy stamped `gc-leaf-function`. An import copy is an
/// `available_externally` definition, which `EcoSplit` makes, or `EcoLoopSwap` in a JIT unit.
///
/// RS4GC gives such a copy no statepoint, so the inliner may still use it afterwards.
/// `runEcoBackend` drops every other import copy before RS4GC.
static bool isLeafImportCopy(const Function &f) {
    return !f.isDeclaration() && f.hasAvailableExternallyLinkage() &&
           f.hasFnAttribute("gc-leaf-function");
}

/// Returns whether a partition worker under `Cgu` keeps a `$cap` import copy stamped
/// `gc-leaf-function` past the prepass, so that the optimizer's inliner can inline it at the sites
/// the prepass did not. True unless `ECO_SPLIT_KEEP_LEAF_CAP_COPIES` is `0`; the variable is read
/// once.
static bool keepLeafCapCopies() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_SPLIT_KEEP_LEAF_CAP_COPIES");
        return !(e && std::strcmp(e, "0") == 0);
    }();
    return on;
}

/// Stops the process with a fatal error if a definition in `m` stamped `gc-leaf-function` has
/// interposable linkage, or makes a call that `llvm::callsGCLeafFunction` does not count as leaf,
/// that is, a call RS4GC would turn into a statepoint.
///
/// The check does not depend on `hasGC()`, so it also covers functions RS4GC never processes, in
/// which the check after RS4GC in `runRS4GCAndMaybeFramePointers` finds nothing.
static void checkStampedBodies(Module &m) {
    TargetLibraryInfoImpl TLII(m.getTargetTriple());
    TargetLibraryInfo TLI(TLII);
    for (Function &f : m) {
        if (f.isDeclaration() || !f.hasFnAttribute("gc-leaf-function"))
            continue;
        if (f.isInterposable())
            report_fatal_error(Twine("[gcfree] stamped function '") +
                               f.getName() + "' has interposable linkage");
        for (BasicBlock &bb : f)
            for (Instruction &i : bb)
                if (auto *cb = dyn_cast<CallBase>(&i))
                    if (!llvm::callsGCLeafFunction(cb, TLI)) {
                        const Function *c = cb->getCalledFunction();
                        report_fatal_error(
                            Twine("[gcfree] stamped function '") +
                            f.getName() + "' calls '" +
                            (c ? c->getName() : StringRef("<indirect>")) +
                            "', which may GC");
                    }
    }
}

/// Returns whether `md` is a non-empty `!noalias` list whose scopes all belong to "eco.span.array",
/// the alias scope domain that the lowering of span templates gives to array builders. `md` may be
/// null.
static bool isSpanArrayNoalias(const MDNode *md) {
    if (!md || md->getNumOperands() == 0)
        return false;
    for (const MDOperand &op : md->operands()) {
        auto *scope = dyn_cast<MDNode>(op.get());
        if (!scope || scope->getNumOperands() < 2)
            return false;
        // The domain is `!{!self, ..., !"eco.span.array"}`: its name is the
        // last operand.
        auto *domain = dyn_cast<MDNode>(scope->getOperand(1).get());
        if (!domain || domain->getNumOperands() < 2)
            return false;
        auto *name = dyn_cast<MDString>(domain->getOperand(domain->getNumOperands() - 1).get());
        if (!name || name->getString() != "eco.span.array")
            return false;
    }
    return true;
}

void runRS4GCAndMaybeFramePointers(Module &m, const RS4GCOptions &opts) {
    if (!opts.preDumpPath.empty())
        dumpIRTo(m, opts.preDumpPath, "pre-rs4gc");

    // RS4GC drops `!noalias` from loads and stores, since a statepoint may touch the whole heap.
    // The load of a span template is `noalias` with the stores into an array allocated after the
    // loaded array existed, which no statepoint changes, so those lists are put back afterwards.
    SmallVector<std::pair<WeakVH, MDNode *>, 32> spanNoalias;
    for (Function &f : m)
        for (BasicBlock &bb : f)
            for (Instruction &i : bb)
                if (isa<LoadInst>(i))
                    if (MDNode *md = i.getMetadata(LLVMContext::MD_noalias); isSpanArrayNoalias(md))
                        spanNoalias.emplace_back(WeakVH(&i), md);

    if (gcFreeLeafMode() == GcFreeMode::Stamp)
        checkStampedBodies(m);

    LoopAnalysisManager LAM;
    FunctionAnalysisManager FAM;
    CGSCCAnalysisManager CGAM;
    ModuleAnalysisManager MAM;
    PassBuilder PB;
    PB.registerModuleAnalyses(MAM);
    PB.registerCGSCCAnalyses(CGAM);
    PB.registerFunctionAnalyses(FAM);
    PB.registerLoopAnalyses(LAM);
    PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);

    ModulePassManager MPM;
    addEcoGCPipeline(MPM);
    MPM.run(m, MAM);

    for (auto &[vh, md] : spanNoalias)
        if (auto *i = dyn_cast_or_null<Instruction>(vh))
            i->setMetadata(LLVMContext::MD_noalias, md);

    if (!opts.postDumpPath.empty())
        dumpIRTo(m, opts.postDumpPath, "rs4gc");

    // A statepoint in a stamped function means that the GC-free analysis was wrong, and a wrongly
    // stamped function that allocates leaves stale pointers in its callers. RS4GC processes a
    // function on `hasGC()` alone, whatever its own gc-leaf attribute, so this scan can fail. It
    // follows the dump, so that a failing build still leaves the IR on disk.
    if (gcFreeLeafMode() == GcFreeMode::Stamp) {
        for (Function &f : m) {
            if (f.isDeclaration() || !f.hasFnAttribute("gc-leaf-function"))
                continue;
            for (BasicBlock &bb : f)
                for (Instruction &i : bb)
                    if (auto *cb = dyn_cast<CallBase>(&i))
                        if (isa<GCStatepointInst>(cb))
                            report_fatal_error(
                                Twine("[gcfree] stamped function contains a "
                                      "statepoint after RS4GC: ") +
                                f.getName());
        }
    }

    // A function gets a frame pointer if it contains a statepoint, whose stack-map record is read
    // during a stack walk, or a call to `eco_gc_push_stack_range` that `expandRootRangeOps` left.
    // The second test must not be narrowed to the entry block, because argument and capture arrays
    // are registered outside it. A function without a statepoint makes only gc-leaf calls, so no
    // collection can start beneath it, and it may use the frame-pointer register freely.
    if (opts.addFramePointerAttr) {
        static const bool fpLeaf = [] {
            const char *e = ::getenv("ECO_FP_LEAF");
            return !e || !*e || !(e[0] == '0' && e[1] == '\0');
        }();
        unsigned numStamped = 0, numLeaf = 0;
        for (Function &F : m) {
            if (F.isDeclaration())
                continue;
            bool needsFP = !fpLeaf;
            if (!needsFP) {
                for (BasicBlock &bb : F) {
                    for (Instruction &i : bb) {
                        auto *cb = dyn_cast<CallBase>(&i);
                        if (!cb)
                            continue;
                        if (isa<GCStatepointInst>(cb)) {
                            needsFP = true;
                            break;
                        }
                        if (Function *cf = cb->getCalledFunction();
                            cf && cf->getName() == "eco_gc_push_stack_range") {
                            needsFP = true;
                            break;
                        }
                    }
                    if (needsFP)
                        break;
                }
            }
            if (needsFP) {
                F.addFnAttr("frame-pointer", "all");
                ++numStamped;
            } else {
                ++numLeaf;
            }
        }
        if (fpLeaf && envNamed("ECO_FP_LEAF")) {
            // Written in one call, because partition threads run this at the same time and `errs()`
            // is unbuffered.
            std::string line;
            raw_string_ostream os(line);
            os << "[gcfree-fp] frame-pointer=all on " << numStamped
               << " statepointed, omitted on " << numLeaf
               << " statepoint-free functions\n";
            llvm::errs() << os.str();
        }
    }
}

Error checkStatepointFramePointers(const Module &m) {
    for (const Function &f : m) {
        if (f.isDeclaration())
            continue;
        if (f.getFnAttribute("frame-pointer").getValueAsString() == "all")
            continue;
        for (const BasicBlock &bb : f)
            for (const Instruction &i : bb)
                if (isa<GCStatepointInst>(i))
                    return createStringError(std::errc::invalid_argument,
                        "[gc-fp] function '%s' contains a statepoint but not "
                        "\"frame-pointer\"=\"all\" (CGEN_073, HEAP_101)",
                        f.getName().str().c_str());
    }
    return Error::success();
}

void internalizeAndDCEForExecutable(Module &m) {
    internalizeAndDCE(m, {"eco_main", "__eco_init_globals"});
}

bool hasReachabilityStamp(const Module &m) {
    return m.getModuleFlag("eco-reach") != nullptr;
}

/// Removes the `eco-reach` module flag from `m`, if it is there. The flag must not reach an object.
static void stripReachabilityStamp(Module &m);

// Translation's constant folder can leave unused constant expressions that make
// `Function::hasAddressTaken` true, and capacity hoisting reads that, so they are removed here.
Error finishReachability(Module &m, ArrayRef<std::string> keep,
                         bool partition) {
    if (!hasReachabilityStamp(m))
        return createStringError(std::errc::invalid_argument,
                                 "finishReachability: no eco-reach stamp");
    stripReachabilityStamp(m);
    for (Function &f : m)
        f.removeDeadConstantUsers();
    for (GlobalVariable &g : m.globals())
        g.removeDeadConstantUsers();

    static const bool validate = [] {
        const char *e = ::getenv("ECO_REACH_VALIDATE");
        return e && *e && !(e[0] == '0' && e[1] == '\0');
    }();
    // In a partition the check would delete every definition that only another partition refers to.
    if (!validate || partition)
        return Error::success();
    StringMap<GlobalValue::LinkageTypes> before;
    for (GlobalValue &gv : m.global_values())
        before[gv.getName()] = gv.getLinkage();
    const size_t nBefore = before.size();
    internalizeAndDCE(m, keep);
    size_t nAfter = 0;
    unsigned changed = 0;
    for (GlobalValue &gv : m.global_values()) {
        ++nAfter;
        auto it = before.find(gv.getName());
        if (it == before.end() || it->second != gv.getLinkage()) {
            if (++changed <= 20)
                errs() << "[reach-validate] linkage changed: '"
                       << gv.getName() << "'\n";
        }
    }
    errs() << "[reach-validate] symbols=" << nBefore
           << " removed_by_llvm=" << (nBefore - nAfter)
           << " linkage_changed=" << changed << "\n";
    if (nBefore != nAfter || changed)
        return createStringError(
            std::errc::invalid_argument,
            "reachability validate: LLVM internalize + GlobalDCE changed the "
            "MLIR-reached module (%zu removed, %u relinked)",
            nBefore - nAfter, changed);
    return Error::success();
}

Error checkAddressTaken(const Module &m, const StringMap<bool> &mlirTaken) {
    unsigned compared = 0, mismatch = 0;
    for (const Function &f : m) {
        if (f.isDeclaration())
            continue;
        StringRef n = f.getName();
        auto it = mlirTaken.find(n);
        if (it == mlirTaken.end() && n == "eco_main")
            it = mlirTaken.find("main"); // renamed after translation
        if (it == mlirTaken.end())
            continue; // created in LLVM
        ++compared;
        if (it->second != f.hasAddressTaken() && ++mismatch <= 20)
            errs() << "[reach-validate] address-taken mismatch '" << n
                   << "': mlir=" << it->second
                   << " llvm=" << f.hasAddressTaken() << "\n";
    }
    errs() << "[reach-validate] compared=" << compared
           << " addr_mismatch=" << mismatch << "\n";
    if (mismatch)
        return createStringError(std::errc::invalid_argument,
                                 "reachability validate: %u address-taken "
                                 "mismatches", mismatch);
    return Error::success();
}

void internalizeAndDCE(Module &m, ArrayRef<std::string> keep) {
    StringSet<> keepSet;
    for (const std::string &k : keep)
        keepSet.insert(k);
    auto mustPreserve = [&](const GlobalValue &GV) {
        return keepSet.contains(GV.getName());
    };
    internalizeModule(m, mustPreserve);

    PassBuilder PB;
    ModuleAnalysisManager MAM;
    PB.registerModuleAnalyses(MAM);
    ModulePassManager MPM;
    MPM.addPass(GlobalDCEPass());
    MPM.run(m, MAM);
}

/// Returns whether the call `cb` may start a collection. It may unless it calls an LLVM intrinsic,
/// a function with the `gc-leaf-function` attribute, or inline assembly. An indirect call may.
static bool reresolveCallMayCollect(const CallBase &cb) {
    const Function *f = cb.getCalledFunction();
    if (!f)
        return !cb.isInlineAsm();
    return !(f->isIntrinsic() || f->hasFnAttribute("gc-leaf-function"));
}

/// Returns whether no call that may collect lies on the way back from `at` to the definition of
/// `prev`.
///
/// The walk follows unique predecessors from the start of a block. The result is false if the walk
/// meets a block without a unique predecessor before it finds `prev`, or passes 4096 instructions.
/// If `prev` is an argument, its definition is the start of the entry block.
static bool noGcPointSince(Value *prev, Instruction *at) {
    BasicBlock *bb = at->getParent();
    BasicBlock::reverse_iterator it(at->getIterator());
    unsigned budget = 4096;
    while (bb && budget > 0) {
        for (auto e = bb->rend(); it != e && budget > 0; ++it, --budget) {
            Instruction &inst = *it;
            if (&inst == prev)
                return true;
            if (auto *cb = dyn_cast<CallBase>(&inst))
                if (reresolveCallMayCollect(*cb))
                    return false;
        }
        if (auto *arg = dyn_cast<Argument>(prev))
            if (bb == &bb->getParent()->getEntryBlock())
                return arg->getParent() == bb->getParent();
        bb = bb->getUniquePredecessor();
        if (bb)
            it = bb->rbegin();
    }
    return false;
}

/// Replaces each `__eco_reresolve_fwd(buffer, prev)` marker call in `m`, which asks for the base of
/// the array `buffer` after an operation that might collect. `prev` is the base found before it.
///
/// The result is `prev` itself when no call that may collect lies between its definition and the
/// marker, and a `__eco_resolve_fwd(buffer)` marker otherwise, which `expandInlineDerefs` then
/// expands. An array moves only in a collection, so `prev` stays right while none can run.
static void expandReresolveMarkers(Module &m) {
    Function *marker = m.getFunction("__eco_reresolve_fwd");
    if (!marker || marker->use_empty())
        return;
    PointerType *as1 = PointerType::get(m.getContext(), 1);
    FunctionCallee resolve = m.getOrInsertFunction(
        "__eco_resolve_fwd", FunctionType::get(as1, {as1}, /*isVarArg=*/false));
    if (auto *rf = dyn_cast<Function>(resolve.getCallee()))
        rf->addFnAttr("gc-leaf-function");
    SmallVector<CallInst *, 32> calls;
    for (User *u : marker->users())
        if (auto *ci = dyn_cast<CallInst>(u))
            calls.push_back(ci);
    for (CallInst *ci : calls) {
        Value *buffer = ci->getArgOperand(0);
        Value *prev = ci->getArgOperand(1);
        Value *replacement;
        if (noGcPointSince(prev, ci)) {
            replacement = prev;
        } else {
            IRBuilder<> b(ci);
            replacement = b.CreateCall(resolve, {buffer}, "eco.reresolved");
        }
        ci->replaceAllUsesWith(replacement);
        ci->eraseFromParent();
    }
}

/// Replaces each `__eco_resolve_fwd` marker call in `m` with its operand. The word of a heap
/// pointer is the object's address, and native code never runs while an object's header holds a
/// forwarding address, so there is nothing to resolve. In a build with `ECO_HEAP_VALIDATE` the
/// header is still tested and a forwarding header traps (`llvm.trap`), so that a mistake stops the
/// program.
///
/// Must run before RS4GC, so that RS4GC tracks the operand and the field pointers derived from it
/// as ordinary GC pointers. Does nothing when the marker has no uses.
static void expandInlineDerefs(Module &m) {
    Function *marker = m.getFunction("__eco_resolve_fwd");
    if (!marker || marker->use_empty())
        return;

    SmallVector<CallInst *, 64> uses;
    for (User *u : marker->users())
        if (auto *ci = dyn_cast<CallInst>(u))
            uses.push_back(ci);
#if ECO_HEAP_VALIDATE
    LLVMContext &ctx = m.getContext();
    Type *i32Ty = Type::getInt32Ty(ctx);
    const uint64_t tagMask = (1ULL << TAG_BITS) - 1;
    Function *trap = Intrinsic::getOrInsertDeclaration(&m, Intrinsic::trap);
    MDNode *never = MDBuilder(ctx).createBranchWeights(/*fwd=*/1, /*cont=*/1u << 20);
#endif
    for (CallInst *ci : uses) {
        Value *h = ci->getArgOperand(0);
#if ECO_HEAP_VALIDATE
        IRBuilder<> b(ci);
        LoadInst *hdr = b.CreateAlignedLoad(i32Ty, h, Align(8), "eco.hdr");
        Value *isfwd = b.CreateICmpEQ(b.CreateAnd(hdr, tagMask),
                                      ConstantInt::get(i32Ty, (uint64_t)Elm::Tag_Forward), "eco.fwdseen");
        Instruction *trapTerm = SplitBlockAndInsertIfThen(isfwd, ci, /*Unreachable=*/true, never);
        IRBuilder<>(trapTerm).CreateCall(trap);
#endif
        ci->replaceAllUsesWith(h);
        ci->eraseFromParent();
    }
}

/// Which `__eco_alloc_inline` markers may expand to an unchecked bump, because capacity-check
/// hoisting has already guaranteed their nursery space. `applyCapacityHoisting` fills it and
/// `expandInlineAllocs` reads it. When it is empty, every marker keeps its check.
struct CapHoistDecisions {
    /// The covered functions, in which every marker expands unchecked. Their callers, or the
    /// callers of those, have reserved the space.
    DenseSet<Function *> coveredFns;
    /// The markers in other functions that a check earlier in the same function covers. No marker
    /// here is in a function of `coveredFns`.
    DenseSet<CallInst *> uncheckedMarkers;

    /// Returns whether `marker` expands unchecked.
    bool isUnchecked(CallInst *marker) const {
        return coveredFns.contains(marker->getFunction()) ||
               uncheckedMarkers.contains(marker);
    }
};

//===----------------------------------------------------------------------===//
// Bump-state access.
//
// Inline allocation (`expandInlineAllocs`) and the hoisted capacity check (`applyCapacityHoisting`)
// both need the address of the calling thread's bump state, the pair of the next free byte and the
// limit. The runtime function `eco_bump_state()` returns it, but LLVM cannot see its body, so each
// use would be a call. Where the linker can resolve it (`EcoBackendJob::inlineTls`), the address is
// instead loaded from the initial-exec TLS variable `eco_tl_bump_state`, which the runtime keeps
// equal to what the function returns. The address does not change while a thread runs Elm code, but
// the contents do, so they are loaded again for each use.
//===----------------------------------------------------------------------===//

/// Returns whether the bump state's address may be loaded from TLS: true unless
/// `ECO_INLINE_BUMP_STATE` is exactly "0". The variable is read once per process.
static bool bumpStateInlineEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_INLINE_BUMP_STATE");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Returns `m`'s declaration of the runtime's initial-exec TLS variable `eco_tl_bump_state`, adding
/// one if there is none. The module owns it.
static GlobalVariable *getOrCreateBumpStateTls(Module &m) {
    if (auto *gv = m.getGlobalVariable(eco::kTlsBumpStateName, /*AllowInternal=*/true))
        return gv;
    auto *gv = new GlobalVariable(
        m, PointerType::get(m.getContext(), 0), /*isConstant=*/false,
        GlobalValue::ExternalLinkage, /*Initializer=*/nullptr,
        eco::kTlsBumpStateName, /*InsertBefore=*/nullptr,
        GlobalValue::InitialExecTLSModel);
    gv->setAlignment(Align(8));
    return gv;
}

/// Emits code at `b`'s insert point that yields the bump state's address, and returns that value.
/// The code is a load from `tls`, or a call to `bumpStateCallee` when `tls` is null.
static Value *emitBumpStateAddr(IRBuilder<> &b, GlobalVariable *tls,
                                FunctionCallee bumpStateCallee) {
    if (!tls)
        return b.CreateCall(bumpStateCallee, {}, "eco.bump.state");
    Value *slot = b.CreateThreadLocalAddress(tls);
    return b.CreateAlignedLoad(b.getPtrTy(0), slot, Align(8), "eco.bump.state");
}

/// Replaces each `__eco_alloc_inline(SIZE)` marker call in `m` with inline nursery allocation, by
/// default a checked bump of the allocation pointer:
///
///     %state = call ptr @eco_bump_state()          ; memory(none) gc-leaf
///     %top   = load ptr addrspace(1), ptr %state   ; bump.ptr at +0
///     %end   = load ptr addrspace(1), ptr %state+8 ; bump.end at +8 (clamped)
///     %new   = gep i8, %top, SIZE
///     %miss  = icmp ugt %new, %end
///     br %miss, slow, fast                          ; !prof slow=1 fast=1<<20
///   slow:  %r = call ptr addrspace(1) @eco_alloc_inline_slow(SIZE)  ; statepointed
///   fast:  store %new, %state                       ; publish the bump
///   cont:  %obj = phi [ %top, fast ], [ %r, slow ]
///
/// One compare is enough. The runtime sets the limit to the point where a collection is due or to
/// the end of the space for new objects, so both cases miss into the slow call, which collects. That
/// space is one contiguous extent, so there is no next block to step to.
///
/// The bump slots are loaded and stored as `ptr addrspace(1)`, because the word of a heap pointer
/// is its address, so the expansion makes no `ptrtoint` or `inttoptr` that LLVM could fold before
/// RS4GC.
///
/// No pointer into the nursery that the bump made is live across the slow call. `%end` and `%miss`
/// die at the branch, `%new` at the store on the fast edge, and `%top` is used after the branch
/// only by the phi's fast edge. The phi is a fresh base pointer on both edges. The header and field
/// stores that the lowering emitted after the marker land in the merge block with no safepoint
/// before them, so a collection never sees an object that is partly initialized.
///
/// Must run before RS4GC. Does nothing when the marker has no uses, and otherwise erases the
/// marker's declaration.
///
/// `decisions`, when not null, selects the unchecked form for the markers it covers: a bump with no
/// limit, no compare, no slow edge and no phi. Every other marker keeps its check.
///
/// `%state` comes from a load of the TLS variable `eco_tl_bump_state` when `allowTls` and
/// `bumpStateInlineEnabled` are both true, and from the call to `eco_bump_state()` otherwise.
///
/// Stops the process with a fatal error if a marker's size is not a constant multiple of 8 in (0,
/// 4096], or if the number of unchecked expansions differs from what `decisions` covers.
static void expandInlineAllocs(Module &m,
                               const CapHoistDecisions *decisions = nullptr,
                               bool allowTls = false) {
    Function *marker = m.getFunction("__eco_alloc_inline");
    if (!marker || marker->use_empty())
        return;

    LLVMContext &ctx = m.getContext();
    Type *i64Ty = Type::getInt64Ty(ctx);
    Type *i8Ty = Type::getInt8Ty(ctx);
    PointerType *as0 = PointerType::get(ctx, 0);
    PointerType *as1 = PointerType::get(ctx, 1);

    // The address does not change while a thread runs Elm code, so the call counts as reading no
    // memory, and LLVM may merge repeated calls and move them out of loops. It is speculatable
    // because the thread has its heap before any compiled code runs. The contents change, and each
    // allocation loads them.
    FunctionCallee bumpStateCallee = m.getOrInsertFunction(
        "eco_bump_state", FunctionType::get(as0, {}, /*isVarArg=*/false));
    if (auto *bs = dyn_cast<Function>(bumpStateCallee.getCallee())) {
        bs->setDoesNotAccessMemory();
        bs->setDoesNotThrow();
        bs->setWillReturn();
        bs->setSpeculatable();
        bs->addFnAttr("gc-leaf-function");
    }

    const bool useTlsBumpState = allowTls && bumpStateInlineEnabled();
    GlobalVariable *bumpStateTls =
        useTlsBumpState ? getOrCreateBumpStateTls(m) : nullptr;

    // Not gc-leaf: the slow call is the one statepoint of an inline allocation. RS4GC relocates the
    // field values that are live across it as ordinary SSA values.
    FunctionCallee slowCallee = m.getOrInsertFunction(
        "eco_alloc_inline_slow",
        FunctionType::get(as1, {i64Ty}, /*isVarArg=*/false));
    if (auto *sf = dyn_cast<Function>(slowCallee.getCallee()))
        sf->setDoesNotThrow();

    MDBuilder mdb(ctx);
    // The slow edge is taken only when a collection is due or the space has run out.
    MDNode *unlikely = mdb.createBranchWeights(/*slow=*/1, /*fast=*/1u << 20);

    SmallVector<CallInst *, 64> calls;
    for (User *u : marker->users())
        if (auto *ci = dyn_cast<CallInst>(u))
            calls.push_back(ci);

    // Cross-check: how many markers the decisions claim, against how many unchecked forms are
    // emitted.
    unsigned expectUnchecked = 0, gotUnchecked = 0;
    if (decisions)
        for (CallInst *ci : calls)
            if (decisions->isUnchecked(ci))
                ++expectUnchecked;

    for (CallInst *ci : calls) {
        auto *sizeC = dyn_cast<ConstantInt>(ci->getArgOperand(0));
        if (!sizeC || sizeC->getZExtValue() == 0 ||
            (sizeC->getZExtValue() & 7) != 0 || sizeC->getZExtValue() > 4096)
            report_fatal_error("expandInlineAllocs: __eco_alloc_inline size "
                               "must be a constant, 8-aligned, in (0, 4096]");

        IRBuilder<> b(ci);
        Value *state = emitBumpStateAddr(b, bumpStateTls, bumpStateCallee);
        Value *top = b.CreateAlignedLoad(as1, state, Align(8), "eco.bump.top");

        // A covered marker needs no check: a check earlier in this function reserved the space, or,
        // in a covered function, one in a caller. With no slow edge there is no statepoint, which
        // is what lets the enclosing function be stamped GC-free.
        //
        // The pointer is loaded again for each bump. Store-to-load forwarding turns a chain of
        // bumps into register arithmetic where that is legal, and a call in between blocks it.
        if (decisions && decisions->isUnchecked(ci)) {
            Value *newTop = b.CreateGEP(i8Ty, top,
                                        {b.getInt64(sizeC->getSExtValue())},
                                        "eco.bump.new");
            b.CreateAlignedStore(newTop, state, Align(8));
            ci->replaceAllUsesWith(top);
            ci->eraseFromParent();
            ++gotUnchecked;
            continue;
        }

        Value *endp = b.CreateGEP(i8Ty, state, {b.getInt64(8)}, "eco.bump.endp");
        Value *end = b.CreateAlignedLoad(as1, endp, Align(8), "eco.bump.end");
        // Not `inbounds`: when the nursery is nearly full, the bumped address may pass the end of
        // the extent before the compare rejects it.
        Value *newTop = b.CreateGEP(i8Ty, top,
                                    {b.getInt64(sizeC->getSExtValue())},
                                    "eco.bump.new");
        Value *miss = b.CreateICmpUGT(newTop, end, "eco.bump.miss");

        Instruction *thenTerm = nullptr;  // slow
        Instruction *elseTerm = nullptr;  // fast
        SplitBlockAndInsertIfThenElse(miss, ci, &thenTerm, &elseTerm, unlikely);

        IRBuilder<> tb(thenTerm);
        CallInst *slowObj = tb.CreateCall(slowCallee, {sizeC}, "eco.alloc.slow");

        IRBuilder<> eb(elseTerm);
        eb.CreateAlignedStore(newTop, state, Align(8));

        IRBuilder<> pb(&*ci->getParent()->getFirstInsertionPt());
        PHINode *phi = pb.CreatePHI(as1, 2, "eco.alloc.obj");
        phi->addIncoming(top, elseTerm->getParent());
        phi->addIncoming(slowObj, thenTerm->getParent());

        ci->replaceAllUsesWith(phi);
        ci->eraseFromParent();
    }

    if (!marker->use_empty())
        report_fatal_error("expandInlineAllocs: surviving __eco_alloc_inline use");
    marker->eraseFromParent();

    if (decisions && gotUnchecked != expectUnchecked)
        report_fatal_error("expandInlineAllocs: CGEN_074 unchecked-marker "
                           "bookkeeping mismatch");
}

/// Replaces the calls `t = eco_scope_begin()` and `eco_scope_end(t)`, which the pass from `createEcoScopesPass` has put
/// around a scope, with code. A scope in which the bump pointer does not move costs a few loads and stores of
/// `eco_scope_state` (allocator/Scopes.hpp). Otherwise `eco_scope_end_slow` decides whether to set it back.
///
/// Until here the two are calls that may collect, so no capacity check and no group of allocations spans one. The bump
/// pointer is kept as an `i64`: a collection must not take it for a reference. This must run before RS4GC, so that the
/// two are not statepoints.
static void expandScopes(Module &m, bool allowTls) {
    Function *bf = m.getFunction("eco_scope_begin"), *ef = m.getFunction("eco_scope_end");
    if (!bf || !ef) return;
    LLVMContext &ctx = m.getContext();
    Type *i64 = Type::getInt64Ty(ctx), *as0 = PointerType::get(ctx, 0);
    FunctionCallee stateFn = m.getOrInsertFunction("eco_bump_state", FunctionType::get(as0, {}, false));
    if (auto *bs = dyn_cast<Function>(stateFn.getCallee())) {
        bs->setDoesNotAccessMemory(); bs->setDoesNotThrow(); bs->setWillReturn(); bs->setSpeculatable();
        bs->addFnAttr("gc-leaf-function");
    }
    GlobalVariable *tls = allowTls && bumpStateInlineEnabled() ? getOrCreateBumpStateTls(m) : nullptr;
    Constant *state = m.getOrInsertGlobal("eco_scope_state", ArrayType::get(i64, 3)), *stack = m.getOrInsertGlobal("eco_object_stack", ArrayType::get(i64, 3));
    FunctionCallee slow = m.getOrInsertFunction("eco_scope_end_slow", FunctionType::get(Type::getVoidTy(ctx), {i64, i64, i64, i64}, false));
    if (auto *f = dyn_cast<Function>(slow.getCallee())) { f->setDoesNotThrow(); f->addFnAttr("gc-leaf-function"); }
    struct Saved { Value *mark, *inner, *written, *breaks, *stack; };
    DenseMap<Value *, Saved> saved;
    auto at = [&](IRBuilder<> &b, unsigned i) { return b.CreateConstInBoundsGEP1_64(i64, state, i); };
    SmallVector<CallInst *> begins, ends;
    for (User *u : bf->users()) begins.push_back(cast<CallInst>(u));
    for (User *u : ef->users()) ends.push_back(cast<CallInst>(u));
    for (CallInst *c : begins) {
        // A scope that EcoScopes has moved out of a recursive function stays out of it.
        if (c->getFunction()->getName().contains("$scope")) c->getFunction()->addFnAttr(Attribute::NoInline);
        IRBuilder<> b(c);
        Saved s;
        s.mark = b.CreateAlignedLoad(i64, emitBumpStateAddr(b, tls, stateFn), Align(8), "scope.mark");
        s.inner = b.CreateAlignedLoad(i64, at(b, 0), Align(8), "scope.inner");
        s.written = b.CreateAlignedLoad(i64, at(b, 1), Align(8), "scope.written");
        s.breaks = b.CreateAlignedLoad(i64, at(b, 2), Align(8), "scope.breaks");
        s.stack = b.CreateAlignedLoad(i64, stack, Align(8), "scope.stack");
        b.CreateAlignedStore(s.mark, at(b, 0), Align(8));
        b.CreateAlignedStore(b.getInt64(~0ull), at(b, 1), Align(8));
        saved[c] = s;
    }
    for (CallInst *c : ends) {
        auto it = saved.find(c->getArgOperand(0));
        if (it == saved.end()) report_fatal_error("expandScopes: an end without its begin");
        const Saved s = it->second;
        IRBuilder<> b(c);
        Value *now = b.CreateAlignedLoad(i64, emitBumpStateAddr(b, tls, stateFn), Align(8), "scope.now");
        Value *w = b.CreateAlignedLoad(i64, at(b, 1), Align(8), "scope.w");
        b.CreateAlignedStore(s.inner, at(b, 0), Align(8));
        b.CreateAlignedStore(b.CreateBinaryIntrinsic(Intrinsic::umin, s.written, w), at(b, 1), Align(8));
        Instruction *then = SplitBlockAndInsertIfThen(b.CreateICmpNE(now, s.mark), c, /*Unreachable=*/false);
        IRBuilder<>(then).CreateCall(slow, {s.mark, s.breaks, w, s.stack});
    }
    for (CallInst *c : ends) c->eraseFromParent();
    for (CallInst *c : begins) c->eraseFromParent();
    if (!bf->use_empty() || !ef->use_empty()) report_fatal_error("expandScopes: surviving use");
    bf->eraseFromParent(); ef->eraseFromParent();
}

/// Replaces each `__eco_alloc_inline_dyn(size)` marker call in `m` with the checked bump of
/// `expandInlineAllocs`, for a size known only at run time, such as that of a List template's
/// backing.
///
/// The size must be a multiple of 8 in (0, 4096]. The code that emits the marker must guarantee it:
/// the fast path does not check, and the slow path asserts only the upper bound and the alignment.
/// Capacity hoisting cannot bound this marker, so its limit is always tested. `allowTls` is as for
/// `expandInlineAllocs`. Must run before RS4GC; erases the marker's declaration.
static void expandInlineAllocsDyn(Module &m, bool allowTls) {
    Function *marker = m.getFunction("__eco_alloc_inline_dyn");
    if (!marker)
        return;
    LLVMContext &ctx = m.getContext();
    Type *i64Ty = Type::getInt64Ty(ctx);
    Type *i8Ty = Type::getInt8Ty(ctx);
    PointerType *as0 = PointerType::get(ctx, 0);
    PointerType *as1 = PointerType::get(ctx, 1);
    FunctionCallee bumpStateCallee = m.getOrInsertFunction(
        "eco_bump_state", FunctionType::get(as0, {}, /*isVarArg=*/false));
    if (auto *bs = dyn_cast<Function>(bumpStateCallee.getCallee())) {
        bs->setDoesNotAccessMemory();
        bs->setDoesNotThrow();
        bs->setWillReturn();
        bs->setSpeculatable();
        bs->addFnAttr("gc-leaf-function");
    }
    GlobalVariable *bumpStateTls =
        (allowTls && bumpStateInlineEnabled()) ? getOrCreateBumpStateTls(m) : nullptr;
    FunctionCallee slowCallee = m.getOrInsertFunction(
        "eco_alloc_inline_slow", FunctionType::get(as1, {i64Ty}, /*isVarArg=*/false));
    if (auto *sf = dyn_cast<Function>(slowCallee.getCallee()))
        sf->setDoesNotThrow();
    MDNode *unlikely = MDBuilder(ctx).createBranchWeights(/*slow=*/1, /*fast=*/1u << 20);

    SmallVector<CallInst *, 16> calls;
    for (User *u : marker->users())
        if (auto *ci = dyn_cast<CallInst>(u))
            calls.push_back(ci);
    for (CallInst *ci : calls) {
        Value *size = ci->getArgOperand(0);
        IRBuilder<> b(ci);
        Value *state = emitBumpStateAddr(b, bumpStateTls, bumpStateCallee);
        Value *top = b.CreateAlignedLoad(as1, state, Align(8), "eco.bump.top");
        Value *endp = b.CreateGEP(i8Ty, state, {b.getInt64(8)}, "eco.bump.endp");
        Value *end = b.CreateAlignedLoad(as1, endp, Align(8), "eco.bump.end");
        Value *newTop = b.CreateGEP(i8Ty, top, {size}, "eco.bump.new");
        Value *miss = b.CreateICmpUGT(newTop, end, "eco.bump.miss");
        Instruction *thenTerm = nullptr, *elseTerm = nullptr;
        SplitBlockAndInsertIfThenElse(miss, ci, &thenTerm, &elseTerm, unlikely);
        IRBuilder<> tb(thenTerm);
        CallInst *slowObj = tb.CreateCall(slowCallee, {size}, "eco.alloc.slow");
        IRBuilder<> eb(elseTerm);
        eb.CreateAlignedStore(newTop, state, Align(8));
        IRBuilder<> pb(&*ci->getParent()->getFirstInsertionPt());
        PHINode *phi = pb.CreatePHI(as1, 2, "eco.alloc.obj");
        phi->addIncoming(top, elseTerm->getParent());
        phi->addIncoming(slowObj, thenTerm->getParent());
        ci->replaceAllUsesWith(phi);
        ci->eraseFromParent();
    }
    if (!marker->use_empty())
        report_fatal_error("expandInlineAllocsDyn: surviving __eco_alloc_inline_dyn use");
    marker->eraseFromParent();
}

//===----------------------------------------------------------------------===//
// Expansion of the shadow root stack's calls.
//
// Generated code registers each argument array with the shadow root stack through three runtime
// calls, `eco_gc_stack_range_point`, `eco_gc_push_stack_range` and
// `eco_gc_restore_stack_range_point`, which LLVM cannot see into. The stack's cursor is the TLS
// variable `eco_tl_root_sp`, so where the linker can resolve it (`EcoBackendJob::inlineTls`) the
// calls become inline memory accesses:
//
//  point()     -> %p = threadlocal.address @eco_tl_root_sp ; load ptr
//  push(b,n,m) -> load sp ; store b/+0, n/+8, m/+16 ; store sp+24
//  restore(t)  -> store t
//
// The record's layout is that of `StackRootRangeRec` in `allocator/RootSet.hpp`, which asserts
// these offsets. A record needs no destruction, so a restore is a single store. The restore point
// is the cursor's address as an integer, the same value the runtime calls use, so inline and called
// sites can mix.
//
// RS4GC does not make this redundant. Once a GC pointer is written into the array as an integer it
// is not an SSA pointer that a statepoint covers, and the registered range is what lets the
// collector find it. The expansion changes only how the range is registered. It creates, loads and
// stores no `addrspace(1)` value, so RS4GC does not see it.
//
// A push is expanded only when `count` is a constant from 1 to 64, and the base is provably not
// null. Any other push keeps the call, which tests both itself.
//===----------------------------------------------------------------------===//

/// Returns whether the root-stack calls may be inlined: true unless `ECO_TLS_ROOT_STACK` is exactly
/// "0". The variable is read once per process.
static bool rootStackInlineEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_TLS_ROOT_STACK");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Returns `m`'s declaration of the runtime's initial-exec TLS variable `eco_tl_root_sp`, adding
/// one if there is none. The module owns it.
static GlobalVariable *getOrCreateRootSpTls(Module &m) {
    if (auto *gv = m.getGlobalVariable(eco::kTlsRootSpName, /*AllowInternal=*/true))
        return gv;
    auto *gv = new GlobalVariable(
        m, PointerType::get(m.getContext(), 0), /*isConstant=*/false,
        GlobalValue::ExternalLinkage, /*Initializer=*/nullptr,
        eco::kTlsRootSpName, /*InsertBefore=*/nullptr,
        GlobalValue::InitialExecTLSModel);
    gv->setAlignment(Align(8));
    return gv;
}

/// Returns whether `v`, after stripping casts and GEPs, is an alloca or a global, and so cannot be
/// null. False says only that it may be.
static bool isProvablyNonNullStackPtr(Value *v) {
    v = v->stripPointerCastsAndAliases();
    if (isa<AllocaInst>(v) || isa<GlobalValue>(v))
        return true;
    if (auto *gep = dyn_cast<GEPOperator>(v))
        return isProvablyNonNullStackPtr(gep->getPointerOperand());
    return false;
}

/// Replaces the root-stack calls in `m` with inline TLS accesses as described above. Does nothing
/// unless `allowTls` and `rootStackInlineEnabled` are both true. A push whose count or base fails
/// the conditions above keeps its call.
static void expandRootRangeOps(Module &m, bool allowTls) {
    if (!allowTls || !rootStackInlineEnabled())
        return;

    Function *pointF = m.getFunction("eco_gc_stack_range_point");
    Function *pushF = m.getFunction("eco_gc_push_stack_range");
    Function *restoreF = m.getFunction("eco_gc_restore_stack_range_point");
    if ((!pointF || pointF->use_empty()) && (!pushF || pushF->use_empty()) &&
        (!restoreF || restoreF->use_empty()))
        return;

    LLVMContext &ctx = m.getContext();
    Type *i8Ty = Type::getInt8Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    PointerType *as0 = PointerType::get(ctx, 0);
    GlobalVariable *spTls = getOrCreateRootSpTls(m);

    auto collect = [](Function *f, SmallVectorImpl<CallInst *> &out) {
        if (!f)
            return;
        for (User *u : f->users())
            if (auto *ci = dyn_cast<CallInst>(u))
                if (ci->getCalledFunction() == f)
                    out.push_back(ci);
    };

    SmallVector<CallInst *, 64> points, pushes, restores;
    collect(pointF, points);
    collect(pushF, pushes);
    collect(restoreF, restores);

    // point(): one TLS load. LLVM may merge the `threadlocal.address` calls, because the address
    // does not change within a thread. The load reads mutable state, so it is done again wherever
    // the value is needed.
    for (CallInst *ci : points) {
        IRBuilder<> b(ci);
        Value *slot = b.CreateThreadLocalAddress(spTls);
        Value *sp = b.CreateAlignedLoad(as0, slot, Align(8), "eco.root.sp");
        Value *tok = b.CreatePtrToInt(sp, i64Ty, "eco.root.point");
        ci->replaceAllUsesWith(tok);
        ci->eraseFromParent();
    }

    // restore(token): a single store. The runtime function tests the token against the cursor
    // first, which is not needed here: compiled code emits point, push, call and restore as one
    // balanced unit for each call site, so the token is never above the cursor.
    for (CallInst *ci : restores) {
        IRBuilder<> b(ci);
        Value *slot = b.CreateThreadLocalAddress(spTls);
        Value *v = b.CreateIntToPtr(ci->getArgOperand(0), as0, "eco.root.tok");
        b.CreateAlignedStore(v, slot, Align(8));
        ci->eraseFromParent();
    }

    // push(base, count, mask): three stores plus the cursor bump.
    for (CallInst *ci : pushes) {
        auto *countC = dyn_cast<ConstantInt>(ci->getArgOperand(1));
        Value *base = ci->getArgOperand(0);
        if (!countC || countC->getZExtValue() == 0 ||
            countC->getZExtValue() > 64 || !isProvablyNonNullStackPtr(base))
            continue;  // the call stays, and checks base and count itself

        IRBuilder<> b(ci);
        Value *slot = b.CreateThreadLocalAddress(spTls);
        Value *sp = b.CreateAlignedLoad(as0, slot, Align(8), "eco.root.sp");
        b.CreateAlignedStore(base, sp, Align(8));
        Value *cntSlot = b.CreateGEP(i8Ty, sp, {b.getInt64(8)});
        b.CreateAlignedStore(ci->getArgOperand(1), cntSlot, Align(8));
        Value *maskSlot = b.CreateGEP(i8Ty, sp, {b.getInt64(16)});
        b.CreateAlignedStore(ci->getArgOperand(2), maskSlot, Align(8));
        Value *next = b.CreateGEP(i8Ty, sp, {b.getInt64(24)}, "eco.root.next");
        b.CreateAlignedStore(next, slot, Align(8));
        ci->eraseFromParent();
    }
    (void)i64Ty;
}

//===----------------------------------------------------------------------===//
// The fast path of a saturated closure call (`$sat`).
//
// Applying a closure in the general way builds an argument array, registers it and calls the
// runtime. When the new arguments exactly saturate the closure and their kinds are the ones it
// declares, the code can instead call the closure's saturated entry with the arguments in
// registers. The MLIR lowering brackets each such site with a marker pair:
//
//  %tok = call ptr @__eco_sat_begin(ptr as1 %clo, i64 N, i64 KC, i64 RC,
//                                   i64 satByteOff, ...newargs)
//    ... the generic sequence: alloca, memset, N ptrtoints, the three root
//        registrations, and the runtime call that splices combined_args ...
//  call void @__eco_sat_end(ptr %tok, <R> %slowResult)
//
// The backend turns the pair into the branches below. The lowering cannot, because such a call can
// sit inside a single-block `scf` region, where it cannot create blocks.
//
//  entry:  %W   = load i64, %clo+8                ; n:11|max:11|rk:2|unboxed:40
//          %n   = W & 0x7FF ; %mx = (W>>11)&0x7FF ; %rk = (W>>22)&3 ; %ub = W>>24
//          %c1  = (%mx - %n) == N
//          %c1b = %mx <= SAT_MAX_ARITY (20)       ; every slot described by %ub
//          %c2  = %rk == RC
//          %c3  = ((%ub >> 2*(%c1b ? %n : 0)) & ((1<<2N)-1)) == KC
//          br %c1&%c1b&%c2&%c3, maybe, slow
//  maybe:  %d   = load ptr, %clo+16               ; the EvaluatorDesc
//          %sat = load ptr, %d+satByteOff         ; in bounds: %c1 proved N<=P,
//                                                 ; %c1b proved P<=SAT_MAX_ARITY
//          br %sat != null, fast, slow
//  fast:   %rf  = call <R> %sat(ptr as1 %clo, %a0..%aN-1)
//  slow:   ... the generic sequence ...
//  cont:   %r   = phi [%rf, fast], [%slowResult, slow]
//
// `%c3` makes it sound to pass the arguments unboxed: it proves that the closure declares for its
// remaining slots the kinds that the site assumed. `%c1b` is needed as well. `unboxed` describes
// only 20 slots, so for a wider closure the mask test could pass on unrelated bits. `%c1b` also
// makes `sat[]` readable, because a descriptor has `sat[]` only when `stage_arity` is at most
// `SAT_MAX_ARITY`, and every compiled closure has `max_values` equal to `stage_arity`.
//
// The fast edge skips the argument array and its registration. Its pointer arguments stay
// `ptr addrspace(1)` into the call, so RS4GC covers them as ordinary SSA values. That is why the
// expansion must run before RS4GC.
//===----------------------------------------------------------------------===//

/// Returns whether the `$sat` marker pairs get their fast path: true unless `ECO_SAT_FAST` is
/// exactly "0". The variable is read once per process.
static bool satFastBackendEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_SAT_FAST");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Returns whether the arms that profile feedback asks for are built: true unless `ECO_SAT_ARMS` is
/// exactly "0". The variable is read once per process.
static bool satArmsEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_SAT_ARMS");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Replaces each `__eco_sat_begin` and `__eco_sat_end` pair in `m` with the branches above, then
/// erases the marker declarations once unused.
///
/// A pair is dropped instead, leaving only the generic sequence, when the fast path is switched
/// off, an operand that must be constant is not, or the number of new arguments is not in 1 to 8.
/// Both markers of a pair must be in one block. Prints counts to stderr when `ECO_PAP_HISTO` is set.
///
/// `pp` is a lazy unit's table of call sites, or null. When it is given:
/// - for a begin marker that the table holds as a site, the descriptor load and the block of the
///   generic sequence are recorded in the table, for the code that counts a site's targets;
/// - a begin marker with the call-site attribute `eco-sat-arms` gets its arms. An arm is a compare
///   of the descriptor with one the attribute names and, if they are equal, a direct call of the
///   entry it names with the arguments of the fast call. The indirect call would have loaded that
///   entry from that descriptor, so the arm calls the same function. The arms stand in `maybe`
///   before the load of `sat[N]`. A pair of names is dropped if its descriptor or entry is not in
///   the module or the entry's type is not the one expected, and every arm is dropped when
///   `satArmsEnabled` is false. The calls are recorded for `inlineArmCalls`.
static void expandSatMarkers(Module &m, ProfilePoints *pp = nullptr) {
    Function *beginF = m.getFunction("__eco_sat_begin");
    Function *endF = m.getFunction("__eco_sat_end");
    if (!beginF || beginF->use_empty())
        return;

    LLVMContext &ctx = m.getContext();
    Type *i8Ty = Type::getInt8Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    Type *i1Ty = Type::getInt1Ty(ctx);
    PointerType *as0 = PointerType::get(ctx, 0);
    PointerType *as1 = PointerType::get(ctx, 1);
    const bool enabled = satFastBackendEnabled();

    SmallVector<CallInst *, 64> begins;
    for (User *u : beginF->users())
        if (auto *ci = dyn_cast<CallInst>(u))
            if (ci->getCalledFunction() == beginF)
                begins.push_back(ci);

    MDBuilder mdb(ctx);
    unsigned expanded = 0, dropped = 0;
    // The index in `pp->sites` of each recorded begin marker.
    DenseMap<const Value *, size_t> siteOf;
    if (pp)
        for (size_t k = 0; k < pp->sites.size(); ++k)
            if (Value *v = pp->sites[k].begin)
                siteOf[v] = k;
    const bool armsOn = satArmsEnabled();

    for (CallInst *B : begins) {
        // The pair's end is the `__eco_sat_end` whose token is `B`. It is emitted into the same
        // block.
        CallInst *E = nullptr;
        for (User *u : B->users()) {
            auto *ci = dyn_cast<CallInst>(u);
            if (!ci || ci->getCalledFunction() != endF)
                continue;
            if (ci->getParent() != B->getParent())
                continue;
            E = ci;
            break;
        }

        if (!E || !enabled || E->arg_size() != 2) {
            if (E) E->eraseFromParent();
            B->eraseFromParent();
            ++dropped;
            continue;
        }

        Value *clo = B->getArgOperand(0);
        auto *nC = dyn_cast<ConstantInt>(B->getArgOperand(1));
        auto *kcC = dyn_cast<ConstantInt>(B->getArgOperand(2));
        auto *rcC = dyn_cast<ConstantInt>(B->getArgOperand(3));
        auto *offC = dyn_cast<ConstantInt>(B->getArgOperand(4));
        Value *slowVal = E->getArgOperand(1);
        if (!nC || !kcC || !rcC || !offC) {
            E->eraseFromParent();
            B->eraseFromParent();
            ++dropped;
            continue;
        }
        const uint64_t N = nC->getZExtValue();
        if (N == 0 || N > 8 || B->arg_size() != 5 + N) {
            E->eraseFromParent();
            B->eraseFromParent();
            ++dropped;
            continue;
        }

        SmallVector<Value *, 8> fastArgs;
        SmallVector<Type *, 8> fastParamTys;
        fastArgs.push_back(clo);
        fastParamTys.push_back(as1);
        for (uint64_t i = 0; i < N; ++i) {
            Value *a = B->getArgOperand(5 + i);
            fastArgs.push_back(a);
            fastParamTys.push_back(a->getType());
        }
        FunctionType *satTy =
            FunctionType::get(slowVal->getType(), fastParamTys, /*isVarArg=*/false);

        // Split so the generic sequence between the markers becomes `slow`.
        BasicBlock *entry = B->getParent();
        BasicBlock *slow = entry->splitBasicBlock(B, "eco.sat.slow");
        BasicBlock *cont = slow->splitBasicBlock(E, "eco.sat.cont");

        // The tests replace the unconditional branch that the split left in `entry`.
        Instruction *entryTerm = entry->getTerminator();
        IRBuilder<> b(entryTerm);
        Value *packedSlot = b.CreateGEP(i8Ty, clo, {b.getInt64(8)}, "eco.clo.packed");
        Value *W = b.CreateAlignedLoad(i64Ty, packedSlot, Align(8), "eco.clo.w");
        // The packed word is n_values:11 | max_values:11 | rk:2 | unboxed:40, from the low bits up.
        Value *n = b.CreateAnd(W, b.getInt64(0x7FF), "eco.clo.n");
        Value *mx = b.CreateAnd(b.CreateLShr(W, b.getInt64(11)), b.getInt64(0x7FF),
                                "eco.clo.max");
        Value *rk = b.CreateAnd(b.CreateLShr(W, b.getInt64(22)), b.getInt64(3),
                                "eco.clo.rk");
        Value *ub = b.CreateLShr(W, b.getInt64(24), "eco.clo.ub");
        Value *rem = b.CreateSub(mx, n, "eco.clo.rem");
        Value *c1 = b.CreateICmpEQ(rem, b.getInt64(N));
        Value *c1b = b.CreateICmpULE(mx, b.getInt64(Elm::SAT_MAX_ARITY));
        Value *c2 = b.CreateICmpEQ(rk, b.getInt64(rcC->getZExtValue()));
        // A shift by 64 or more gives poison, and branching on poison is undefined behaviour, so
        // the shift amount is kept in range even when `%c1b` is false.
        Value *nSafe = b.CreateSelect(c1b, n, b.getInt64(0), "eco.clo.nsafe");
        Value *shift = b.CreateShl(nSafe, b.getInt64(1));
        // `N` is at most 8 here, so the mask of 2N bits is never shifted past bit 63.
        assert(N <= 16 && "sat marker: newarg count past the entry bound");
        Value *km = b.CreateAnd(b.CreateLShr(ub, shift),
                                b.getInt64((uint64_t{1} << (2 * N)) - 1));
        Value *c3 = b.CreateICmpEQ(km, b.getInt64(kcC->getZExtValue()));
        Value *ok = b.CreateAnd(b.CreateAnd(c1, c1b), b.CreateAnd(c2, c3));

        BasicBlock *maybe =
            BasicBlock::Create(ctx, "eco.sat.maybe", entry->getParent(), slow);
        BasicBlock *fast =
            BasicBlock::Create(ctx, "eco.sat.fast", entry->getParent(), slow);
        auto *br0 = CondBrInst::Create(ok, maybe, slow, entryTerm->getIterator());
        (void)br0;
        entryTerm->eraseFromParent();

        // `%c1` proved N <= stage_arity and `%c1b` proved stage_arity <= SAT_MAX_ARITY, so `sat[]`
        // has stage_arity + 1 slots here and the load of `sat[N]` is in bounds.
        IRBuilder<> bm(maybe);
        Value *descSlot = bm.CreateGEP(i8Ty, clo, {bm.getInt64(16)}, "eco.clo.desc");
        Value *desc = bm.CreateAlignedLoad(as0, descSlot, Align(8), "eco.evaldesc");
        if (pp)
            if (auto it = siteOf.find(B); it != siteOf.end()) {
                pp->sites[it->second].desc = desc;
                pp->sites[it->second].slow = slow;
            }
        // The arms: a compare and a direct call for each usable pair of names.
        SmallVector<std::pair<BasicBlock *, CallInst *>, 2> arms;
        if (pp && armsOn) {
            const Attribute a = B->getAttributes().getFnAttr(kSatArmsAttr);
            SmallVector<StringRef, 8> words;
            if (a.isStringAttribute())
                a.getValueAsString().split(words, ' ', -1, /*KeepEmpty=*/false);
            for (size_t k = 0; k + 1 < words.size(); k += 2) {
                GlobalVariable *gd = m.getNamedGlobal(words[k]);
                Function *fe = m.getFunction(words[k + 1]);
                // The entry takes the closure as a plain `ptr` and only loads the captures through
                // it before its one call. The indirect call on the fast edge can pass the
                // `ptr addrspace(1)` as it is, but a direct call needs the callee's own type, so
                // the arm casts it. The cast is dead after those loads, so RS4GC has nothing of it
                // to relocate.
                FunctionType *feTy = fe ? fe->getFunctionType() : nullptr;
                if (!gd || !feTy || feTy->getReturnType() != satTy->getReturnType() ||
                    feTy->getNumParams() != satTy->getNumParams() || feTy->isVarArg() ||
                    feTy->getParamType(0) != as0)
                    continue;
                bool same = true;
                for (unsigned i = 1; i < feTy->getNumParams(); ++i)
                    same &= feTy->getParamType(i) == satTy->getParamType(i);
                if (!same)
                    continue;
                BasicBlock *armB = BasicBlock::Create(ctx, "eco.sat.arm", entry->getParent(), slow);
                BasicBlock *next = BasicBlock::Create(ctx, "eco.sat.test", entry->getParent(), slow);
                bm.CreateCondBr(bm.CreateICmpEQ(desc, gd), armB, next);
                IRBuilder<> ba(armB);
                SmallVector<Value *, 8> armArgs(fastArgs.begin(), fastArgs.end());
                armArgs[0] = ba.CreateAddrSpaceCast(clo, as0, "eco.sat.arm.clo");
                CallInst *call = ba.CreateCall(fe, armArgs, "eco.sat.arm.r");
                ba.CreateBr(cont);
                arms.push_back({armB, call});
                pp->armCalls.push_back(call);
                ++pp->armsEmitted;
                bm.SetInsertPoint(next);
            }
        }
        Value *satSlot = bm.CreateGEP(
            i8Ty, desc, {bm.getInt64(static_cast<int64_t>(offC->getZExtValue()))},
            "eco.sat.slot");
        Value *sat = bm.CreateAlignedLoad(as0, satSlot, Align(8), "eco.sat.fn");
        Value *has = bm.CreateICmpNE(sat, ConstantPointerNull::get(as0));
        bm.CreateCondBr(has, fast, slow);

        IRBuilder<> bf(fast);
        CallInst *fastCall = bf.CreateCall(satTy, sat, fastArgs, "eco.sat.r");
        bf.CreateBr(cont);

        // `slow` still falls through to `cont` from the split.
        PHINode *phi = PHINode::Create(slowVal->getType(), 2, "eco.sat.merge",
                                       cont->begin());
        phi->addIncoming(fastCall, fast);
        phi->addIncoming(slowVal, slow);
        slowVal->replaceAllUsesWith(phi);
        phi->setIncomingValue(1, slowVal);
        for (auto [armB, call] : arms)
            phi->addIncoming(call, armB);

        E->eraseFromParent();
        B->eraseFromParent();
        ++expanded;
        (void)i1Ty;
        (void)mdb;
    }

    if (::getenv("ECO_PAP_HISTO")) {
        llvm::errs() << "[sat-expand] diamonds=" << expanded
                     << " dropped=" << dropped << "\n";
        unsigned satFns = 0, descs = 0;
        for (Function &f : m)
            if (!f.isDeclaration() && f.getName().starts_with("__closure_sat_"))
                ++satFns;
        for (GlobalVariable &g : m.globals())
            if (g.getName().starts_with("__eco_evaldesc_"))
                ++descs;
        llvm::errs() << "[sat-expand] satEntries=" << satFns
                     << " descriptors=" << descs << "\n";
    }

    // Nothing after this should see the markers' declarations.
    if (beginF->use_empty()) beginF->eraseFromParent();
    if (endF && endF->use_empty()) endF->eraseFromParent();
}



/// Replaces each call to the marker `markerName` in `m`, a projection of a list value that is not
/// Nil, with a test of the value's tag, fast for a cons cell and slow for a chunk. The fast edge
/// loads the cell word at `slotOffset`. The slow edge calls the runtime function `slowName`,
/// declared gc-leaf when `slowIsGcLeaf` is set:
///
///  base = __eco_resolve_fwd(v); tag = header(base) & mask;
///  tag == Tag_Cons ?  load the cell slot (head +8, tail +16) through the
///                     __eco_slot_to_hptr barrier
///                  :  call the runtime function
///
/// The head function is gc-leaf. The tail function may allocate a view of the rest of the chunk, so
/// it is not, and RS4GC gives it a statepoint. The cell edge is weighted as the likely one.
///
/// The marker exists because a projection can sit inside a single-block `scf` region. Must run
/// before `expandInlineDerefs`, which expands the `__eco_resolve_fwd` it emits, and before RS4GC.
/// Erases the marker's declaration, and stops the process with a fatal error if a use survives.
static void expandListProjMarker(Module &m, const char *markerName,
                                 uint64_t slotOffset, const char *slowName,
                                 bool slowIsGcLeaf) {
    Function *marker = m.getFunction(markerName);
    if (!marker || marker->use_empty()) {
        if (marker) marker->eraseFromParent();
        return;
    }

    LLVMContext &ctx = m.getContext();
    Type *i8Ty = Type::getInt8Ty(ctx);
    Type *i32Ty = Type::getInt32Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    PointerType *as1 = PointerType::get(ctx, 1);
    const uint64_t tagMask = (1ULL << TAG_BITS) - 1;

    FunctionCallee fwdMarker = m.getOrInsertFunction(
        "__eco_resolve_fwd", FunctionType::get(as1, {as1}, /*isVarArg=*/false));
    if (auto *ff = dyn_cast<Function>(fwdMarker.getCallee()))
        ff->addFnAttr("gc-leaf-function");

    FunctionCallee slotBarrier = m.getOrInsertFunction(
        eco::kSlotToHPtrSym, FunctionType::get(as1, {i64Ty}, /*isVarArg=*/false));
    if (auto *bf = dyn_cast<Function>(slotBarrier.getCallee()))
        bf->addFnAttr("gc-leaf-function");

    FunctionCallee slowCallee = m.getOrInsertFunction(
        slowName, FunctionType::get(as1, {as1}, /*isVarArg=*/false));
    if (slowIsGcLeaf)
        if (auto *sf = dyn_cast<Function>(slowCallee.getCallee()))
            sf->addFnAttr("gc-leaf-function");

    MDBuilder mdb(ctx);
    MDNode *cellLikely = mdb.createBranchWeights(/*cell=*/1u << 20, /*chunk=*/1);

    SmallVector<CallInst *, 64> calls;
    for (User *u : marker->users())
        if (auto *ci = dyn_cast<CallInst>(u))
            calls.push_back(ci);

    for (CallInst *ci : calls) {
        Value *v = ci->getArgOperand(0);
        IRBuilder<> b(ci);
        CallInst *base = b.CreateCall(fwdMarker, {v}, "eco.listbase");
        Value *hdr = b.CreateAlignedLoad(i32Ty, base, Align(8), "eco.listhdr");
        Value *tag = b.CreateAnd(hdr, tagMask, "eco.listtag");
        Value *isCell = b.CreateICmpEQ(
            tag, ConstantInt::get(i32Ty, (uint64_t)Elm::Tag_Cons),
            "eco.iscell");

        Instruction *cellTerm = nullptr, *chunkTerm = nullptr;
        SplitBlockAndInsertIfThenElse(isCell, ci, &cellTerm, &chunkTerm,
                                      cellLikely);

        IRBuilder<> fb(cellTerm);
        Value *slotPtr = fb.CreateGEP(
            i8Ty, base, ConstantInt::get(i64Ty, (uint64_t)slotOffset),
            "eco.slotp");
        Value *slotWord =
            fb.CreateAlignedLoad(i64Ty, slotPtr, Align(8), "eco.slotw");
        CallInst *fastVal =
            fb.CreateCall(slotBarrier, {slotWord}, "eco.fastproj");
        BasicBlock *cellBB = cellTerm->getParent();

        IRBuilder<> sb(chunkTerm);
        CallInst *slowVal = sb.CreateCall(slowCallee, {v}, "eco.slowproj");
        BasicBlock *chunkBB = chunkTerm->getParent();

        IRBuilder<> pb(&*ci->getParent()->getFirstInsertionPt());
        PHINode *phi = pb.CreatePHI(as1, 2, "eco.listproj");
        phi->addIncoming(fastVal, cellBB);
        phi->addIncoming(slowVal, chunkBB);

        ci->replaceAllUsesWith(phi);
        ci->eraseFromParent();
    }

    if (!marker->use_empty())
        report_fatal_error("expandListProjMarker: surviving marker use");
    marker->eraseFromParent();
}

/// Replaces each call to the list-cursor marker `markerName` in `m` with its inline expansion.
/// `variant` says which marker it is, as the parameter's comment lists. The `EcoListCursor` pass
/// emits the markers:
///
///  __eco_list_cur_inline(node, idx)       element at position, !eco.value
///  __eco_list_cur_{i64,f64,char}_inline   unboxed element variants (char = i32)
///  __eco_list_step_node_inline(node, idx) next node (cell tail / same chunk
///                                         while the run lasts / chunk next)
///  __eco_list_step_idx_inline(node, idx)  next index (0 on node change)
///
/// Every edge only loads, so stepping through a chunk allocates nothing, unlike
/// `eco_list_tail_hybrid`. A position is normalized: `idx` is above 0 only inside a chunk, and
/// there it is below the run's length, so the cell edges take it to be 0. Must run before
/// `expandInlineDerefs` and before RS4GC.
static void expandListCursorMarker(Module &m, const char *markerName,
                                   int variant /*0=value,1=i64,2=f64,3=char(i32),
                                                 4=stepNode,5=stepIdx*/) {
    Function *marker = m.getFunction(markerName);
    if (!marker || marker->use_empty()) {
        if (marker) marker->eraseFromParent();
        return;
    }

    LLVMContext &ctx = m.getContext();
    Type *i8Ty = Type::getInt8Ty(ctx);
    // A Char is an i32 code point, and its slot word holds it zero-extended to 64 bits, so a trunc
    // recovers it.
    Type *charTy = Type::getInt32Ty(ctx);
    Type *i32Ty = Type::getInt32Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    Type *f64Ty = Type::getDoubleTy(ctx);
    PointerType *as1 = PointerType::get(ctx, 1);
    const uint64_t tagMask = (1ULL << TAG_BITS) - 1;

    FunctionCallee fwdMarker = m.getOrInsertFunction(
        "__eco_resolve_fwd", FunctionType::get(as1, {as1}, false));
    if (auto *ff = dyn_cast<Function>(fwdMarker.getCallee()))
        ff->addFnAttr("gc-leaf-function");
    FunctionCallee slotBarrier = m.getOrInsertFunction(
        eco::kSlotToHPtrSym, FunctionType::get(as1, {i64Ty}, false));
    if (auto *bf = dyn_cast<Function>(slotBarrier.getCallee()))
        bf->addFnAttr("gc-leaf-function");

    SmallVector<CallInst *, 64> calls;
    for (User *u : marker->users())
        if (auto *ci = dyn_cast<CallInst>(u))
            calls.push_back(ci);

    for (CallInst *ci : calls) {
        Value *node = ci->getArgOperand(0);
        Value *idx = ci->getArgOperand(1);
        IRBuilder<> b(ci);
        CallInst *base = b.CreateCall(fwdMarker, {node}, "eco.curbase");
        Value *hdr = b.CreateAlignedLoad(i32Ty, base, Align(8), "eco.curhdr");
        Value *tag = b.CreateAnd(hdr, tagMask, "eco.curtag");
        Value *isCell = b.CreateICmpEQ(
            tag, ConstantInt::get(i32Ty, (uint64_t)Elm::Tag_Cons),
            "eco.curiscell");

        // No branch weights: with a chunk arm marked cold, the register allocator spills around it.
        Instruction *cellTerm = nullptr, *chunkTerm = nullptr;
        SplitBlockAndInsertIfThenElse(isCell, ci, &cellTerm, &chunkTerm);

        IRBuilder<> fb(cellTerm);
        Value *cellVal = nullptr;
        if (variant <= 3) {
            Value *p = fb.CreateGEP(i8Ty, base,
                                    ConstantInt::get(i64Ty, 8), "eco.curhp");
            Value *w = fb.CreateAlignedLoad(i64Ty, p, Align(8), "eco.curhw");
            if (variant == 0)
                cellVal = fb.CreateCall(slotBarrier, {w});
            else if (variant == 1)
                cellVal = w;
            else if (variant == 2)
                cellVal = fb.CreateBitCast(w, f64Ty);
            else
                cellVal = fb.CreateTrunc(w, charTy);
        } else if (variant == 4) {
            Value *p = fb.CreateGEP(i8Ty, base,
                                    ConstantInt::get(i64Ty, 16), "eco.curtp");
            Value *w = fb.CreateAlignedLoad(i64Ty, p, Align(8), "eco.curtw");
            cellVal = fb.CreateCall(slotBarrier, {w});
        } else {
            cellVal = ConstantInt::get(i64Ty, 0);
        }
        BasicBlock *cellBB = cellTerm->getParent();

        IRBuilder<> sb(chunkTerm);
        Value *offP = sb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, 16));
        Value *off = sb.CreateZExt(
            sb.CreateAlignedLoad(i32Ty, offP, Align(8), "eco.curoff"), i64Ty);
        Value *chunkVal = nullptr;
        if (variant <= 3) {
            Value *bwP = sb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, 8));
            Value *bw = sb.CreateAlignedLoad(i64Ty, bwP, Align(8));
            Value *bp = sb.CreateCall(slotBarrier, {bw});
            Value *braw = sb.CreateCall(fwdMarker, {bp});
            Value *pos = sb.CreateAdd(off, idx, "eco.curpos");
            Value *byteOff = sb.CreateAdd(
                ConstantInt::get(i64Ty, 16),
                sb.CreateShl(pos, ConstantInt::get(i64Ty, 3)));
            Value *ep = sb.CreateGEP(i8Ty, braw, byteOff, "eco.curep");
            Value *w = sb.CreateAlignedLoad(i64Ty, ep, Align(8), "eco.curew");
            if (variant == 0)
                chunkVal = sb.CreateCall(slotBarrier, {w});
            else if (variant == 1)
                chunkVal = w;
            else if (variant == 2)
                chunkVal = sb.CreateBitCast(w, f64Ty);
            else
                chunkVal = sb.CreateTrunc(w, charTy);
        } else {
            Value *lenP =
                sb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, 20));
            Value *len = sb.CreateZExt(
                sb.CreateAlignedLoad(i32Ty, lenP, Align(4), "eco.curlen"),
                i64Ty);
            Value *bwP = sb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, 8));
            Value *bw = sb.CreateAlignedLoad(i64Ty, bwP, Align(8));
            Value *bp = sb.CreateCall(slotBarrier, {bw});
            Value *braw = sb.CreateCall(fwdMarker, {bp});
            Value *capP =
                sb.CreateGEP(i8Ty, braw, ConstantInt::get(i64Ty, 4));
            Value *cap = sb.CreateZExt(
                sb.CreateAlignedLoad(i32Ty, capP, Align(4), "eco.curcap"),
                i64Ty);
            Value *avail = sb.CreateSub(cap, off);
            Value *run = sb.CreateSelect(sb.CreateICmpULT(len, avail), len,
                                         avail, "eco.currun");
            Value *idx1 = sb.CreateAdd(idx, ConstantInt::get(i64Ty, 1));
            Value *inRun = sb.CreateICmpULT(idx1, run, "eco.curinrun");
            if (variant == 4) {
                Value *nxP =
                    sb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, 24));
                Value *nxW = sb.CreateAlignedLoad(i64Ty, nxP, Align(8));
                Value *nx = sb.CreateCall(slotBarrier, {nxW});
                chunkVal = sb.CreateSelect(inRun, node, nx, "eco.stepnode");
            } else {
                chunkVal = sb.CreateSelect(inRun, idx1,
                                           ConstantInt::get(i64Ty, 0),
                                           "eco.stepidx");
            }
        }
        BasicBlock *chunkBB = chunkTerm->getParent();

        IRBuilder<> pb(&*ci->getParent()->getFirstInsertionPt());
        Type *resTy = variant == 0 || variant == 4
                          ? (Type *)as1
                          : variant == 1 || variant == 5
                                ? i64Ty
                                : variant == 2 ? f64Ty : charTy;
        PHINode *phi = pb.CreatePHI(resTy, 2, "eco.cur");
        phi->addIncoming(cellVal, cellBB);
        phi->addIncoming(chunkVal, chunkBB);
        ci->replaceAllUsesWith(phi);
        ci->eraseFromParent();
    }

    if (!marker->use_empty())
        report_fatal_error("expandListCursorMarker: surviving marker use");
    marker->eraseFromParent();
}

/// Expands together the list-cursor markers on one position of a walk: the element reads and the
/// step pair that have the same (node, idx) operands in one function.
///
/// A group is expanded once, at a member that dominates the others, so its members share one test
/// of the node's tag and the loads of its fields. That is sound because a list is immutable: a
/// value computed at that member is the one each other member would have read, and RS4GC relocates
/// the pointers among them across any collection in between. Inside a chunk, a branch weighted to
/// stay decides whether the walk stays in the run. A select would make the next node wait for the
/// loads from the backing.
///
/// A group without a dominating member is left to `expandListCursorMarker`.
static void expandListCursorGroups(Module &m) {
    static const char *const names[6] = {"__eco_list_cur_inline", "__eco_list_cur_i64_inline",
                                         "__eco_list_cur_f64_inline", "__eco_list_cur_char_inline",
                                         "__eco_list_step_node_inline", "__eco_list_step_idx_inline"};
    using Key = std::tuple<Function *, Value *, Value *>;
    MapVector<Key, SmallVector<std::pair<CallInst *, int>, 4>> groups;
    for (int v = 0; v < 6; ++v)
        if (Function *mk = m.getFunction(names[v]))
            for (User *u : mk->users())
                if (auto *ci = dyn_cast<CallInst>(u))
                    groups[Key{ci->getFunction(), ci->getArgOperand(0), ci->getArgOperand(1)}].push_back({ci, v});
    if (groups.empty())
        return;

    // Choose the members first, from the dominator trees of the functions as they are. The block
    // splits below keep the dominance between the original instructions.
    MapVector<Function *, std::unique_ptr<DominatorTree>> dts;
    SmallVector<std::pair<CallInst *, SmallVector<std::pair<CallInst *, int>, 4>>, 32> work;
    for (auto &[key, members] : groups) {
        Function *f = std::get<0>(key);
        auto &dt = dts[f];
        if (!dt)
            dt = std::make_unique<DominatorTree>(*f);
        CallInst *lead = nullptr;
        for (auto &[c, v] : members) {
            bool all = true;
            for (auto &[o, ov] : members)
                if (o != c && !dt->dominates(c, o)) {
                    all = false;
                    break;
                }
            if (all) {
                lead = c;
                break;
            }
        }
        if (lead)
            work.push_back({lead, members});
    }

    LLVMContext &ctx = m.getContext();
    Type *i8Ty = Type::getInt8Ty(ctx);
    Type *i32Ty = Type::getInt32Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    Type *f64Ty = Type::getDoubleTy(ctx);
    PointerType *as1 = PointerType::get(ctx, 1);
    const uint64_t tagMask = (1ULL << TAG_BITS) - 1;
    FunctionCallee fwdMarker = m.getOrInsertFunction("__eco_resolve_fwd", FunctionType::get(as1, {as1}, false));
    if (auto *ff = dyn_cast<Function>(fwdMarker.getCallee()))
        ff->addFnAttr("gc-leaf-function");
    FunctionCallee slotBarrier = m.getOrInsertFunction(eco::kSlotToHPtrSym, FunctionType::get(as1, {i64Ty}, false));
    if (auto *bf = dyn_cast<Function>(slotBarrier.getCallee()))
        bf->addFnAttr("gc-leaf-function");
    MDBuilder mdb(ctx);
    MDNode *stayLikely = mdb.createBranchWeights(509, 1);
    auto resTy = [&](int v) -> Type * {
        return v == 0 || v == 4 ? (Type *)as1 : v == 1 || v == 5 ? i64Ty : v == 2 ? f64Ty : i32Ty;
    };
    auto fromWord = [&](IRBuilder<> &bb, int v, Value *w) -> Value * {
        return v == 0 ? (Value *)bb.CreateCall(slotBarrier, {w})
             : v == 1 ? w
             : v == 2 ? bb.CreateBitCast(w, f64Ty)
                      : bb.CreateTrunc(w, i32Ty);
    };

    for (auto &[lead, members] : work) {
        bool want[6] = {};
        for (auto &[c, v] : members)
            want[v] = true;
        bool wantElem = want[0] || want[1] || want[2] || want[3];
        bool wantStep = want[4] || want[5];
        Value *node = lead->getArgOperand(0);
        Value *idx = lead->getArgOperand(1);

        IRBuilder<> b(lead);
        CallInst *base = b.CreateCall(fwdMarker, {node}, "eco.curbase");
        Value *hdr = b.CreateAlignedLoad(i32Ty, base, Align(8), "eco.curhdr");
        Value *tag = b.CreateAnd(hdr, tagMask, "eco.curtag");
        Value *isCell = b.CreateICmpEQ(tag, ConstantInt::get(i32Ty, (uint64_t)Elm::Tag_Cons), "eco.curiscell");
        Instruction *cellTerm = nullptr, *chunkTerm = nullptr;
        SplitBlockAndInsertIfThenElse(isCell, lead, &cellTerm, &chunkTerm);

        Value *cellV[6] = {}, *chunkV[6] = {};
        {
            IRBuilder<> fb(cellTerm);
            if (wantElem) {
                Value *w = fb.CreateAlignedLoad(i64Ty, fb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, 8)), Align(8),
                                                "eco.curhw");
                for (int v = 0; v < 4; ++v)
                    if (want[v])
                        cellV[v] = fromWord(fb, v, w);
            }
            if (want[4]) {
                Value *w = fb.CreateAlignedLoad(i64Ty, fb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, 16)), Align(8),
                                                "eco.curtw");
                cellV[4] = fb.CreateCall(slotBarrier, {w});
            }
            cellV[5] = ConstantInt::get(i64Ty, 0);
        }
        BasicBlock *cellBB = cellTerm->getParent();
        {
            IRBuilder<> sb(chunkTerm);
            Value *off = sb.CreateZExt(
                sb.CreateAlignedLoad(i32Ty, sb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, 16)), Align(8),
                                     "eco.curoff"),
                i64Ty);
            Value *bw = sb.CreateAlignedLoad(i64Ty, sb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, 8)), Align(8));
            Value *braw = sb.CreateCall(fwdMarker, {sb.CreateCall(slotBarrier, {bw})}, "eco.curbacking");
            if (wantElem) {
                Value *pos = sb.CreateAdd(off, idx, "eco.curpos");
                Value *byteOff = sb.CreateAdd(ConstantInt::get(i64Ty, 16), sb.CreateShl(pos, ConstantInt::get(i64Ty, 3)));
                Value *w = sb.CreateAlignedLoad(i64Ty, sb.CreateGEP(i8Ty, braw, byteOff, "eco.curep"), Align(8),
                                                "eco.curew");
                for (int v = 0; v < 4; ++v)
                    if (want[v])
                        chunkV[v] = fromWord(sb, v, w);
            }
            if (wantStep) {
                Value *len = sb.CreateZExt(
                    sb.CreateAlignedLoad(i32Ty, sb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, 20)), Align(4),
                                         "eco.curlen"),
                    i64Ty);
                Value *cap = sb.CreateZExt(
                    sb.CreateAlignedLoad(i32Ty, sb.CreateGEP(i8Ty, braw, ConstantInt::get(i64Ty, 4)), Align(4),
                                         "eco.curcap"),
                    i64Ty);
                Value *avail = sb.CreateSub(cap, off);
                Value *run = sb.CreateSelect(sb.CreateICmpULT(len, avail), len, avail, "eco.currun");
                Value *idx1 = sb.CreateAdd(idx, ConstantInt::get(i64Ty, 1));
                Value *inRun = sb.CreateICmpULT(idx1, run, "eco.curinrun");
                Instruction *stayTerm = nullptr, *leaveTerm = nullptr;
                SplitBlockAndInsertIfThenElse(inRun, chunkTerm, &stayTerm, &leaveTerm, stayLikely);
                BasicBlock *stayBB = stayTerm->getParent();
                IRBuilder<> lb(leaveTerm);
                Value *nx = nullptr;
                if (want[4]) {
                    Value *nxW = lb.CreateAlignedLoad(i64Ty, lb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, 24)),
                                                      Align(8));
                    nx = lb.CreateCall(slotBarrier, {nxW});
                }
                BasicBlock *leaveBB = leaveTerm->getParent();
                IRBuilder<> jb(chunkTerm);
                if (want[4]) {
                    PHINode *p = jb.CreatePHI(as1, 2, "eco.stepnode");
                    p->addIncoming(node, stayBB);
                    p->addIncoming(nx, leaveBB);
                    chunkV[4] = p;
                }
                PHINode *q = jb.CreatePHI(i64Ty, 2, "eco.stepidx");
                q->addIncoming(idx1, stayBB);
                q->addIncoming(ConstantInt::get(i64Ty, 0), leaveBB);
                chunkV[5] = q;
            }
        }
        BasicBlock *chunkBB = chunkTerm->getParent();

        IRBuilder<> pb(&*lead->getParent()->getFirstInsertionPt());
        Value *res[6] = {};
        for (int v = 0; v < 6; ++v)
            if (want[v]) {
                PHINode *phi = pb.CreatePHI(resTy(v), 2, "eco.cur");
                phi->addIncoming(cellV[v], cellBB);
                phi->addIncoming(chunkV[v], chunkBB);
                res[v] = phi;
            }
        for (auto &[c, v] : members) {
            c->replaceAllUsesWith(res[v]);
            c->eraseFromParent();
        }
    }
}

/// Replaces each `__eco_list_cur_tag_inline(node)` marker call in `m` with the tag that
/// `eco_get_tag` would give for `node`, which is a list on a walk: `CONSTANT_TAG` for Nil, and 1
/// for a cons cell or a chunk.
///
/// The bit that marks an embedded constant decides it with no load. The `ptrtoint` is used only by
/// the bit test in the same block, so no integer copy of a heap pointer lives across a collection.
static void expandListCursorTags(Module &m) {
    Function *marker = m.getFunction("__eco_list_cur_tag_inline");
    if (!marker)
        return;
    LLVMContext &ctx = m.getContext();
    Type *i32Ty = Type::getInt32Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    SmallVector<CallInst *, 32> calls;
    for (User *u : marker->users())
        if (auto *ci = dyn_cast<CallInst>(u))
            calls.push_back(ci);
    for (CallInst *ci : calls) {
        IRBuilder<> b(ci);
        Value *bits = b.CreatePtrToInt(ci->getArgOperand(0), i64Ty, "eco.curtagbits");
        Value *ptrInd = b.CreateAnd(b.CreateLShr(bits, 2), 1);
        Value *isConst = b.CreateICmpNE(ptrInd, ConstantInt::get(i64Ty, 0), "eco.curisnil");
        Value *tag = b.CreateSelect(isConst, ConstantInt::get(i32Ty, (uint64_t)CONSTANT_TAG),
                                    ConstantInt::get(i32Ty, 1), "eco.curtagv");
        ci->replaceAllUsesWith(tag);
        ci->eraseFromParent();
    }
    if (!marker->use_empty())
        report_fatal_error("expandListCursorTags: surviving marker use");
    marker->eraseFromParent();
}

/// Expands every list-cursor marker in `m`: the tag tests, the groups on one position, then any marker left.
static void expandListCursorMarkers(Module &m) {
    expandListCursorTags(m);
    expandListCursorGroups(m);
    expandListCursorMarker(m, "__eco_list_cur_inline", 0);
    expandListCursorMarker(m, "__eco_list_cur_i64_inline", 1);
    expandListCursorMarker(m, "__eco_list_cur_f64_inline", 2);
    expandListCursorMarker(m, "__eco_list_cur_char_inline", 3);
    expandListCursorMarker(m, "__eco_list_step_node_inline", 4);
    expandListCursorMarker(m, "__eco_list_step_idx_inline", 5);
}

/// The byte offset of `Header::size` inside the 8-byte object header. For every String form this
/// word is the length in UTF-16 code units. An array keeps its length in a field after the header
/// instead, at another offset.
static constexpr uint64_t kHeaderSizeFieldOffset = offsetof(Elm::Header, size);
static_assert(kHeaderSizeFieldOffset == 4,
              "Header::size moved; expandStringLenMarkers reads it directly");

/// Returns whether value-equality markers get their inline tests: true unless `ECO_VALUE_EQ_INLINE`
/// is exactly "0", which leaves a plain call. The variable is read once per process.
static bool valueEqInlineEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_VALUE_EQ_INLINE");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Replaces each `__eco_value_eq(a, b) -> i1` marker call in `m` with the tests below, or with a
/// plain call to `Elm_Kernel_Utils_equal` when `valueEqInlineEnabled` is false:
///
///  head: %same = icmp eq ptr addrspace(1) %a, %b
///        br %same, cont, test
///  test: %aw = ptrtoint %a ; %bw = ptrtoint %b
///        %any = icmp ne (and (or %aw,%bw), 4), 0
///        %evh = Empty (0x6) on one side, heap on the
///               other (may be a zero-length String)
///        br (%any & !%evh), cont, slow
///  slow: %r  = call @Elm_Kernel_Utils_equal(%a, %b)
///        %rb = icmp eq %r, inttoptr(0x5)
///        br cont
///  cont: %res = phi i1 [true, head], [false, test], [%rb, slow]
///
/// The integers in `test` are used only in that block, so none lives across a collection.
///
/// Whether or not there are markers, the module's `Elm_Kernel_Utils_equal` declaration is stamped
/// gc-leaf when `valueEqGcLeaf` or `planVeq` is true. `planVeq` is what the MLIR plan
/// assumed about that function, so the module agrees with its plan.
///
/// Must run before RS4GC, and before the GC-free stamps are made, so that they see a call to the
/// function and not a marker. Erases the marker's declaration, and stops the process with a fatal
/// error if a use survives.
static void expandValueEqFastPath(Module &m, bool planVeq) {
    LLVMContext &ctx = m.getContext();
    Type *i1Ty = Type::getInt1Ty(ctx), *i64Ty = Type::getInt64Ty(ctx);
    PointerType *as1 = PointerType::get(ctx, 1);
    const uint64_t constBit = 1ULL << PTR_IND_BIT;                   // 0x4
    const uint64_t trueWord = constBit | (uint64_t)Elm::Const_True;  // 0x5
    const uint64_t emptyWord = constBit | (uint64_t)Elm::Const_Empty; // 0x6

    Function *marker = m.getFunction("__eco_value_eq");
    FunctionCallee eqCallee;
    if (marker)
        eqCallee = m.getOrInsertFunction(
            "Elm_Kernel_Utils_equal", FunctionType::get(as1, {as1, as1}, false));

    // This stands above the early return because a module can call `Elm_Kernel_Utils_equal` without
    // holding a marker. It adds no declaration to a module that has none.
    if (Function *eqFn = m.getFunction("Elm_Kernel_Utils_equal"))
        if (valueEqGcLeaf() || planVeq)
            eqFn->addFnAttr("gc-leaf-function");  // not memory(none) or speculatable: it reads the heap

    if (!marker) return;

    SmallVector<CallInst *, 64> calls;
    for (User *u : marker->users())
        if (auto *ci = dyn_cast<CallInst>(u)) calls.push_back(ci);

    for (CallInst *ci : calls) {
        Value *a = ci->getArgOperand(0), *b = ci->getArgOperand(1);
        IRBuilder<> b0(ci);
        if (!valueEqInlineEnabled()) {
            Value *r = b0.CreateCall(eqCallee, {a, b}, "eq.r");
            Value *tc = b0.CreateIntToPtr(ConstantInt::get(i64Ty, trueWord), as1);
            ci->replaceAllUsesWith(b0.CreateICmpEQ(r, tc, "eq.res"));
            ci->eraseFromParent();
            continue;
        }
        BasicBlock *headBB = ci->getParent();
        Function *F = headBB->getParent();
        BasicBlock *contBB = headBB->splitBasicBlock(ci, "eq.done");
        BasicBlock *testBB = BasicBlock::Create(ctx, "eq.test", F, contBB);
        BasicBlock *slowBB = BasicBlock::Create(ctx, "eq.slow", F, contBB);

        headBB->getTerminator()->eraseFromParent();
        IRBuilder<> hb(headBB);
        hb.CreateCondBr(hb.CreateICmpEQ(a, b, "eq.same"), contBB, testBB);

        IRBuilder<> tb(testBB);
        Value *aw = tb.CreatePtrToInt(a, i64Ty, "eq.aw");
        Value *bw = tb.CreatePtrToInt(b, i64Ty, "eq.bw");
        Value *any = tb.CreateICmpNE(
            tb.CreateAnd(tb.CreateOr(aw, bw), ConstantInt::get(i64Ty, constBit)),
            ConstantInt::get(i64Ty, 0), "eq.anyconst");
        // A pair of unequal words with an embedded constant among them is unequal, with one
        // exception. The Empty constant equals a heap String of length 0, so Empty against a heap
        // pointer takes the slow arm, which checks the length. The Empty test ignores bits 43 to
        // 52, where an Empty can carry an index. Such a word against a heap pointer also takes the
        // slow arm, and `Elm_Kernel_Utils_equal` decides.
        Value *zero = ConstantInt::get(i64Ty, 0);
        Value *cb = ConstantInt::get(i64Ty, constBit);
        Value *ew = ConstantInt::get(i64Ty, emptyWord);
        Value *untag = ConstantInt::get(i64Ty, ~(0x3FFULL << 43));
        Value *aHeap = tb.CreateICmpEQ(tb.CreateAnd(aw, cb), zero);
        Value *bHeap = tb.CreateICmpEQ(tb.CreateAnd(bw, cb), zero);
        Value *emptyVsHeap = tb.CreateOr(
            tb.CreateAnd(tb.CreateICmpEQ(tb.CreateAnd(aw, untag), ew), bHeap),
            tb.CreateAnd(tb.CreateICmpEQ(tb.CreateAnd(bw, untag), ew), aHeap), "eq.emptyvsheap");
        Value *decided = tb.CreateAnd(any, tb.CreateNot(emptyVsHeap), "eq.decided");
        tb.CreateCondBr(decided, contBB, slowBB);

        IRBuilder<> sb(slowBB);
        CallInst *r = sb.CreateCall(eqCallee, {a, b}, "eq.r");
        Value *tc = sb.CreateIntToPtr(ConstantInt::get(i64Ty, trueWord), as1);
        Value *rb = sb.CreateICmpEQ(r, tc, "eq.slowres");
        sb.CreateBr(contBB);

        IRBuilder<> pb(&*contBB->getFirstInsertionPt());
        PHINode *phi = pb.CreatePHI(i1Ty, 3, "eq.res");
        phi->addIncoming(ConstantInt::getTrue(ctx), headBB);
        phi->addIncoming(ConstantInt::getFalse(ctx), testBB);
        phi->addIncoming(rb, slowBB);

        ci->replaceAllUsesWith(phi);
        ci->eraseFromParent();
    }
    if (!marker->use_empty())
        report_fatal_error("expandValueEqFastPath: surviving __eco_value_eq use");
    marker->eraseFromParent();
}

/// Replaces each `__eco_string_len_inline` marker call in `m` with the length of the String
/// as an i64: 0 for any embedded constant, and otherwise the `size` word of the object's header,
/// which holds the length of every String form.
///
/// The test is of the embedded-constant bit and not of the whole Empty word. Comparing with Empty
/// alone would make the code read memory at the address that another constant's bits spell.
///
/// The marker exists because `eco.string.length` can sit inside a single-block `scf` region. Must
/// run before `expandInlineDerefs`, which expands the `__eco_resolve_fwd` it emits. Erases the
/// marker's declaration, and stops the process with a fatal error if a use survives.
static void expandStringLenMarkers(Module &m) {
    Function *marker = m.getFunction("__eco_string_len_inline");
    if (!marker || marker->use_empty()) {
        if (marker) marker->eraseFromParent();
        return;
    }

    LLVMContext &ctx = m.getContext();
    Type *i8Ty = Type::getInt8Ty(ctx);
    Type *i32Ty = Type::getInt32Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    PointerType *as1 = PointerType::get(ctx, 1);

    FunctionCallee fwdMarker = m.getOrInsertFunction(
        "__eco_resolve_fwd", FunctionType::get(as1, {as1}, /*isVarArg=*/false));
    if (auto *ff = dyn_cast<Function>(fwdMarker.getCallee()))
        ff->addFnAttr("gc-leaf-function");

    SmallVector<CallInst *, 64> calls;
    for (User *u : marker->users())
        if (auto *ci = dyn_cast<CallInst>(u))
            calls.push_back(ci);

    for (CallInst *ci : calls) {
        Value *v = ci->getArgOperand(0);
        IRBuilder<> b(ci);
        // Every use of the `ptrtoint` stays in this block, so no integer copy of the pointer lives
        // across a collection. `EcoPtrIntVerify`, which runs in builds with
        // `ECO_LOWERING_VALIDATION`, accepts these bit tests only in the block of the `ptrtoint`.
        Value *bits = b.CreatePtrToInt(v, i64Ty, "eco.strbits");
        Value *ptrInd = b.CreateAnd(b.CreateLShr(bits, PTR_IND_BIT), 1);
        Value *isConst =
            b.CreateICmpNE(ptrInd, ConstantInt::get(i64Ty, 0), "eco.strconst");

        Instruction *constTerm = nullptr, *heapTerm = nullptr;
        SplitBlockAndInsertIfThenElse(isConst, ci, &constTerm, &heapTerm);
        BasicBlock *contBB = ci->getParent();
        BasicBlock *constBB = constTerm->getParent();

        IRBuilder<> hb(heapTerm);
        CallInst *base = hb.CreateCall(fwdMarker, {v}, "eco.strbase");
        Value *szp =
            hb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, kHeaderSizeFieldOffset),
                         "eco.strszp");
        Value *sz32 = hb.CreateAlignedLoad(i32Ty, szp, Align(4), "eco.strsz");
        Value *sz64 = hb.CreateZExt(sz32, i64Ty, "eco.strlen");
        BasicBlock *heapBB = heapTerm->getParent();

        IRBuilder<> pb(&*contBB->getFirstInsertionPt());
        PHINode *phi = pb.CreatePHI(i64Ty, 2, "eco.strlen.phi");
        phi->addIncoming(ConstantInt::get(i64Ty, 0), constBB);
        phi->addIncoming(sz64, heapBB);

        ci->replaceAllUsesWith(phi);
        ci->eraseFromParent();
    }

    if (!marker->use_empty())
        report_fatal_error("expandStringLenMarkers: surviving marker use");
    marker->eraseFromParent();
}

/// The byte offset of the code units in a UTF-16 String leaf.
static constexpr uint64_t kStringCharsOffset = offsetof(Elm::ElmString, chars);
/// The byte offset of the bytes in a UTF-8 String leaf.
static constexpr uint64_t kStringUtf8BytesOffset = offsetof(Elm::ElmStringUtf8Leaf, bytes);
static_assert(kStringCharsOffset == 8 && kStringUtf8BytesOffset == 8,
              "a String leaf's units moved; expandStringDataMarkers reads them directly");
/// The byte offset of a large String's `body` word, which leads to its units.
static constexpr uint64_t kLargeStringBodyOffset = offsetof(Elm::LargeStringHeader, body);
/// The byte offset of a large Bytes' `body` word, which leads to its bytes.
static constexpr uint64_t kLargeBytesBodyOffset = offsetof(Elm::LargeByteHeader, body);
/// The byte offset of a String slice's `base` word, the String it is a part of.
static constexpr uint64_t kSliceBaseOffset = offsetof(Elm::ElmStringSlice, base);
/// The byte offset of a String slice's `offset`, where in its base it starts, in code units.
static constexpr uint64_t kSliceOffsetOffset = offsetof(Elm::ElmStringSlice, offset);
/// The byte offset of a UTF-8 view's `base` word, the String leaf or Bytes it is a part of.
static constexpr uint64_t kUtf8ViewBaseOffset = offsetof(Elm::ElmStringUtf8View, base);
/// The byte offset of a UTF-8 view's `offset`, where in its base it starts, in bytes.
static constexpr uint64_t kUtf8ViewOffsetOffset = offsetof(Elm::ElmStringUtf8View, offset);
/// The byte offset of the bytes in a `ByteBuffer`.
static constexpr uint64_t kByteBufferBytesOffset = offsetof(Elm::ByteBuffer, bytes);
static_assert(kLargeStringBodyOffset == 8 && kLargeBytesBodyOffset == 8 && kSliceBaseOffset == 8 &&
                  kSliceOffsetOffset == 16 && kUtf8ViewBaseOffset == 8 && kUtf8ViewOffsetOffset == 16 &&
                  kByteBufferBytesOffset == 8,
              "a String form's fields moved; expandStringDataMarkers reads them directly");
/// The mask of the address bits of an HPointer word, which are the address of a large body.
static constexpr uint64_t kHPointerAddrMask = (1ULL << (POINTER_BITS + 3)) - 1;
/// `kLargeExternalFlag` as a bit of a header's low 32 bits. The flag is in the `refcount` field,
/// which starts after `tag`, `color`, `pin`, `age` and `unboxed`.
static constexpr uint32_t kLargeExternalHeaderBit = Elm::kLargeExternalFlag << (TAG_BITS + 2 + 1 + 2 + 6);
static_assert(TAG_BITS + 2 + 1 + 2 + 6 == 16, "the Header layout moved; kLargeExternalHeaderBit reads refcount");

/// Emits before `ci` a test of whether the value `v` is an embedded constant, and splits the block
/// there. Returns the branch at the end of the constant arm and the one at the end of the heap arm.
/// `ci` is then at the start of the block where they join.
///
/// The uses of the `ptrtoint` stay in one block, as in `expandStringLenMarkers`.
static std::pair<Instruction *, Instruction *> splitOnStringConstant(CallInst *ci, Value *v) {
    Type *i64Ty = Type::getInt64Ty(ci->getContext());
    IRBuilder<> b(ci);
    Value *bits = b.CreatePtrToInt(v, i64Ty, "eco.strbits");
    Value *ptrInd = b.CreateAnd(b.CreateLShr(bits, PTR_IND_BIT), 1);
    Value *isConst = b.CreateICmpNE(ptrInd, ConstantInt::get(i64Ty, 0), "eco.strconst");
    Instruction *constTerm = nullptr, *heapTerm = nullptr;
    SplitBlockAndInsertIfThenElse(isConst, ci, &constTerm, &heapTerm);
    return {constTerm, heapTerm};
}

/// Returns the call instructions that use `marker`, which may include one that passes it as an
/// argument.
static SmallVector<CallInst *, 64> markerCalls(Function *marker) {
    SmallVector<CallInst *, 64> calls;
    for (User *u : marker->users())
        if (auto *ci = dyn_cast<CallInst>(u))
            calls.push_back(ci);
    return calls;
}

/// Replaces each `__eco_string_shape_inline` marker call in `m` with a number for the form of the
/// String, read from its tag:
///
///  embedded constant (the Empty constant)              -> 0
///  Tag_StringUtf8Leaf, Tag_StringUtf8View              -> 1
///  Tag_StringRope                                      -> 3
///  any other tag (Tag_String, a large String, a slice) -> 2
///
/// A 1 means a flat String of bytes, a 2 a flat one of 16-bit units, and a 3 a rope. The heap arm
/// emits a `__eco_resolve_fwd` call, so this must run before `expandInlineDerefs`. Erases the
/// marker's declaration, and stops the process with a fatal error if a use survives.
static void expandStringShapeMarkers(Module &m) {
    Function *marker = m.getFunction("__eco_string_shape_inline");
    if (!marker) return;
    LLVMContext &ctx = m.getContext();
    Type *i32Ty = Type::getInt32Ty(ctx);
    PointerType *as1 = PointerType::get(ctx, 1);
    const uint64_t tagMask = (1ULL << TAG_BITS) - 1;
    FunctionCallee fwdMarker = m.getOrInsertFunction(
        "__eco_resolve_fwd", FunctionType::get(as1, {as1}, /*isVarArg=*/false));
    if (auto *ff = dyn_cast<Function>(fwdMarker.getCallee()))
        ff->addFnAttr("gc-leaf-function");
    auto k = [&](uint64_t v) { return ConstantInt::get(i32Ty, v); };

    for (CallInst *ci : markerCalls(marker)) {
        Value *v = ci->getArgOperand(0);
        auto [constTerm, heapTerm] = splitOnStringConstant(ci, v);
        BasicBlock *contBB = ci->getParent();
        IRBuilder<> hb(heapTerm);
        CallInst *base = hb.CreateCall(fwdMarker, {v}, "eco.strbase");
        Value *tag = hb.CreateAnd(hb.CreateAlignedLoad(i32Ty, base, Align(8), "eco.strhdr"), tagMask);
        Value *isUtf8 = hb.CreateOr(hb.CreateICmpEQ(tag, k(Elm::Tag_StringUtf8Leaf)),
                                    hb.CreateICmpEQ(tag, k(Elm::Tag_StringUtf8View)));
        Value *isRope = hb.CreateICmpEQ(tag, k(Elm::Tag_StringRope));
        Value *shape = hb.CreateSelect(isRope, k(3), hb.CreateSelect(isUtf8, k(1), k(2)), "eco.strshape");
        IRBuilder<> pb(&*contBB->getFirstInsertionPt());
        PHINode *phi = pb.CreatePHI(i32Ty, 2, "eco.strshape.phi");
        phi->addIncoming(k(0), constTerm->getParent());
        phi->addIncoming(shape, heapTerm->getParent());
        ci->replaceAllUsesWith(phi);
        ci->eraseFromParent();
    }
    if (!marker->use_empty())
        report_fatal_error("expandStringShapeMarkers: surviving marker use");
    marker->eraseFromParent();
}

/// Replaces each `__eco_list_node_kind_inline` marker call in `m` with a number for the kind of the
/// list node, read from its tag: 1 for a cons cell, 2 for a chunk, and 0 for an embedded constant
/// (Nil) or any other tag.
///
/// The heap arm emits a `__eco_resolve_fwd` call, so this must run before `expandInlineDerefs`.
/// Erases the marker's declaration, and stops the process with a fatal error if a use survives.
static void expandListNodeKindMarkers(Module &m) {
    Function *marker = m.getFunction("__eco_list_node_kind_inline");
    if (!marker) return;
    LLVMContext &ctx = m.getContext();
    Type *i32Ty = Type::getInt32Ty(ctx);
    PointerType *as1 = PointerType::get(ctx, 1);
    const uint64_t tagMask = (1ULL << TAG_BITS) - 1;
    FunctionCallee fwdMarker = m.getOrInsertFunction(
        "__eco_resolve_fwd", FunctionType::get(as1, {as1}, /*isVarArg=*/false));
    if (auto *ff = dyn_cast<Function>(fwdMarker.getCallee()))
        ff->addFnAttr("gc-leaf-function");
    auto k = [&](uint64_t v) { return ConstantInt::get(i32Ty, v); };
    for (CallInst *ci : markerCalls(marker)) {
        Value *v = ci->getArgOperand(0);
        auto [constTerm, heapTerm] = splitOnStringConstant(ci, v);
        BasicBlock *contBB = ci->getParent();
        IRBuilder<> hb(heapTerm);
        CallInst *base = hb.CreateCall(fwdMarker, {v}, "eco.listbase");
        Value *tag = hb.CreateAnd(hb.CreateAlignedLoad(i32Ty, base, Align(8), "eco.listhdr"), tagMask);
        Value *kind = hb.CreateSelect(hb.CreateICmpEQ(tag, k(Elm::Tag_Cons)), k(1),
                                      hb.CreateSelect(hb.CreateICmpEQ(tag, k(Elm::Tag_ConsChunk)), k(2), k(0)),
                                      "eco.listkind");
        IRBuilder<> pb(&*contBB->getFirstInsertionPt());
        PHINode *phi = pb.CreatePHI(i32Ty, 2, "eco.listkind.phi");
        phi->addIncoming(k(0), constTerm->getParent());
        phi->addIncoming(kind, heapTerm->getParent());
        ci->replaceAllUsesWith(phi);
        ci->eraseFromParent();
    }
    if (!marker->use_empty())
        report_fatal_error("expandListNodeKindMarkers: surviving marker use");
    marker->eraseFromParent();
}

/// Returns whether a collection may run at the call `cb`, or just before it, once the passes that
/// follow in `runEcoBackend` have run. It may when `reresolveCallMayCollect` says so, and also at
/// three sorts of call whose callee is gc-leaf:
///
/// - A marker that the marker table does not call leaf (`markers::finalView`). `__eco_alloc_inline`
///   expands into an allocation with a slow path, `__eco_value_eq` into a call of
///   `Elm_Kernel_Utils_equal`, and `__eco_sat_begin` and `__eco_sat_end` bracket a closure call.
/// - A call of a function that capacity hoisting covers (CGEN_074). The function itself cannot
///   collect, but its caller reserves its room before the call, in a check whose slow path is
///   `eco_ensure_nursery_slow`.
///
/// A raw pointer into a heap object that is computed before such a call must not be used after it,
/// because RS4GC relocates only `ptr addrspace(1)` values. For a caller that is itself covered the
/// answer is more cautious than it need be.
static bool callMayReachCollection(const CallBase &cb) {
    if (reresolveCallMayCollect(cb))
        return true;
    const Function *f = cb.getCalledFunction();
    if (!f)
        return false; // Inline assembly.
    switch (markers::finalView(f->getName())) {
    case markers::Final::Leaf:
        return false;
    case markers::Final::Poison:
    case markers::Final::UnlessCovered:
    case markers::Final::ValueEq:
        return true;
    case markers::Final::FromDecl:
        break;
    }
    return f->hasFnAttribute(caphoist::kAttrCovered);
}

/// Returns an earlier call of `marker` on the same String as `at` with no call between the two
/// where a collection may run, as `callMayReachCollection` decides, or null when it finds none. It
/// walks back through unique predecessors for at most 4096 instructions, as `noGcPointSince` does.
static CallInst *earlierStringDataRead(Function *marker, CallInst *at) {
    Value *str = at->getArgOperand(0);
    BasicBlock *bb = at->getParent();
    BasicBlock::reverse_iterator it(at->getIterator());
    unsigned budget = 4096;
    while (bb && budget > 0) {
        for (auto e = bb->rend(); it != e && budget > 0; ++it, --budget) {
            auto *cb = dyn_cast<CallBase>(&*it);
            if (!cb)
                continue;
            if (cb->getCalledFunction() == marker && cb->getArgOperand(0) == str)
                return cast<CallInst>(cb);
            if (callMayReachCollection(*cb))
                return nullptr;
        }
        bb = bb->getUniquePredecessor();
        if (bb)
            it = bb->rbegin();
    }
    return nullptr;
}

/// The byte offset of `Header::size`, which for every form of Bytes is the length in bytes.
static constexpr uint64_t kHeaderSizeOffset = offsetof(Elm::Header, size);
static_assert(kHeaderSizeOffset == 4, "Header.size moved; expandByteBufferAccessors reads it directly");

/// Replaces each call of `elm_bytebuffer_len` and `elm_bytebuffer_data` in `m` with an inline read
/// of the Bytes' length or of the address of its first byte:
///
///  embedded constant (the empty Bytes) -> 0 or null, as the functions give
///  length, any heap form               -> the `size` word of the object's header
///  data, Tag_ByteBuffer                -> the address of the bytes in the object
///  data, any other form                -> the call, on an edge weighted unlikely
///
/// The address is made raw only through the `__eco_hptr_to_raw` barrier, for the reason that
/// `expandStringDataMarkers` gives.
///
/// The heap arm emits a `__eco_resolve_fwd` call, so this must run before `expandInlineDerefs`.
/// Does nothing when `ECO_INLINE_BYTES_ACCESS` is `0`.
static void expandByteBufferAccessors(Module &m) {
    if (const char *e = std::getenv("ECO_INLINE_BYTES_ACCESS"); e && StringRef(e) == "0")
        return;
    Function *lenFn = m.getFunction("elm_bytebuffer_len");
    Function *dataFn = m.getFunction("elm_bytebuffer_data");
    if ((!lenFn || lenFn->use_empty()) && (!dataFn || dataFn->use_empty()))
        return;
    LLVMContext &ctx = m.getContext();
    Type *i8Ty = Type::getInt8Ty(ctx);
    Type *i32Ty = Type::getInt32Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    PointerType *as1 = PointerType::get(ctx, 1);
    PointerType *raw = PointerType::get(ctx, 0);
    const uint64_t tagMask = (1ULL << TAG_BITS) - 1;
    FunctionCallee fwdMarker = m.getOrInsertFunction("__eco_resolve_fwd", FunctionType::get(as1, {as1}, false));
    if (auto *f = dyn_cast<Function>(fwdMarker.getCallee()))
        f->addFnAttr("gc-leaf-function");
    FunctionCallee toRaw = m.getOrInsertFunction(eco::kHPtrToRawSym, FunctionType::get(raw, {as1}, false));
    if (auto *f = dyn_cast<Function>(toRaw.getCallee())) {
        f->addFnAttr("gc-leaf-function");
        f->addFnAttr(Attribute::NoUnwind);
        f->addFnAttr(Attribute::WillReturn);
        f->setOnlyReadsMemory();
    }
    MDNode *plainLikely = MDBuilder(ctx).createBranchWeights(/*plain=*/1u << 10, /*other=*/1);

    for (Function *fn : {lenFn, dataFn}) {
        if (!fn)
            continue;
        const bool isData = fn == dataFn;
        for (CallInst *ci : markerCalls(fn)) {
            if (ci->getCalledFunction() != fn)
                continue;
            Value *v = ci->getArgOperand(0);
            auto [constTerm, heapTerm] = splitOnStringConstant(ci, v);
            BasicBlock *contBB = ci->getParent();
            BasicBlock *constBB = constTerm->getParent();
            IRBuilder<> hb(heapTerm);
            CallInst *base = hb.CreateCall(fwdMarker, {v}, "eco.bbbase");
            Value *heapVal = nullptr;
            if (!isData) {
                Value *sp = hb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, kHeaderSizeOffset));
                heapVal = hb.CreateAlignedLoad(i32Ty, sp, Align(4), "eco.bblen");
            } else {
                Value *hdr = hb.CreateAlignedLoad(i32Ty, base, Align(8), "eco.bbhdr");
                Value *plain = hb.CreateICmpEQ(hb.CreateAnd(hdr, tagMask),
                                               ConstantInt::get(i32Ty, Elm::Tag_ByteBuffer), "eco.bbplain");
                Instruction *plainTerm = nullptr, *otherTerm = nullptr;
                SplitBlockAndInsertIfThenElse(plain, heapTerm, &plainTerm, &otherTerm, plainLikely);
                IRBuilder<> pb(plainTerm);
                Value *fp = pb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, kByteBufferBytesOffset), "eco.bbbytes");
                Value *pd = pb.CreateCall(toRaw, {fp}, "eco.bbdata");
                IRBuilder<> ob(otherTerm);
                CallInst *slow = ob.CreateCall(fn, {v}, "eco.bbdata.slow");
                slow->setAttributes(ci->getAttributes());
                IRBuilder<> jb(heapTerm);
                PHINode *hp = jb.CreatePHI(raw, 2, "eco.bbdata.heap");
                hp->addIncoming(pd, plainTerm->getParent());
                hp->addIncoming(slow, otherTerm->getParent());
                heapVal = hp;
            }
            BasicBlock *heapEnd = heapTerm->getParent();
            IRBuilder<> cb(&*contBB->getFirstInsertionPt());
            PHINode *phi = cb.CreatePHI(ci->getType(), 2, isData ? "eco.bbdata.phi" : "eco.bblen.phi");
            phi->addIncoming(isData ? (Value *)ConstantPointerNull::get(raw) : (Value *)ConstantInt::get(i32Ty, 0),
                             constBB);
            phi->addIncoming(heapVal, heapEnd);
            ci->replaceAllUsesWith(phi);
            ci->eraseFromParent();
        }
    }
}

/// Replaces each `__eco_string_data_inline` marker call in `m` with a raw pointer to the first unit
/// of the String, or null for a String that has none in one place:
///
///  embedded constant (the Empty constant)  -> null
///  Tag_String, Tag_StringUtf8Leaf          -> the units in the object
///  Tag_LargeStringHeader                   -> the units in the body it leads to
///  Tag_StringSlice, Tag_StringUtf8View     -> the units of its base at its offset; null for a view without a base
///  any other tag                           -> a call of `eco_string_data`
///
/// A slice without a base, and a base with a tag that its form is not expected to have, also take
/// the call. The two layouts, here and in `eco_string_data`, must agree.
///
/// Before that, a read is replaced by an earlier read of the same String when
/// `earlierStringDataRead` finds one, and a pointer rebuilt as `data + (p - data)` is replaced by
/// `p`.
///
/// A pointer into an object goes through the `__eco_hptr_to_raw` barrier and not a plain
/// `addrspacecast`. Before RS4GC the String is the same SSA value on both sides of a collection, so
/// LLVM could reuse a cast made before one after it, where the result would point into the old
/// copy. The barrier becomes a cast after RS4GC, of the relocated pointer.
///
/// Must run before `expandInlineDerefs`. Erases the marker's declaration, and stops the process
/// with a fatal error if a use survives.
static void expandStringDataMarkers(Module &m) {
    Function *marker = m.getFunction("__eco_string_data_inline");
    if (!marker) return;
    LLVMContext &ctx = m.getContext();
    Type *i8Ty = Type::getInt8Ty(ctx);
    Type *i32Ty = Type::getInt32Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    PointerType *as1 = PointerType::get(ctx, 1);
    PointerType *raw = PointerType::get(ctx, 0);
    const uint64_t tagMask = (1ULL << TAG_BITS) - 1;
    auto leafDecl = [&](StringRef name, FunctionType *ty, bool readOnly) {
        FunctionCallee c = m.getOrInsertFunction(name, ty);
        if (auto *f = dyn_cast<Function>(c.getCallee())) {
            f->addFnAttr("gc-leaf-function");
            if (readOnly) {
                // It only reads, so LLVM may delete a dead call. It must count as reading memory: a
                // call that may collect writes memory as far as LLVM knows, so no read is reused or
                // moved across one.
                f->addFnAttr(Attribute::NoUnwind);
                f->addFnAttr(Attribute::WillReturn);
                f->setOnlyReadsMemory();
            }
        }
        return c;
    };
    FunctionCallee fwdMarker = leafDecl("__eco_resolve_fwd", FunctionType::get(as1, {as1}, false), false);
    FunctionCallee toRaw = leafDecl(eco::kHPtrToRawSym, FunctionType::get(raw, {as1}, false), true);
    FunctionCallee slowData = leafDecl("eco_string_data", FunctionType::get(raw, {as1}, false), true);
    // The default, any other form, is unlikely. The five forms are equally likely.
    MDNode *coldSwitch = MDBuilder(ctx).createBranchWeights({1, 1u << 10, 1u << 10, 1u << 10, 1u << 10, 1u << 10});
    FunctionCallee slotToHPtr = leafDecl(eco::kSlotToHPtrSym, FunctionType::get(as1, {i64Ty}, false), false);

    // A cursor rebuilt after a callback at which no collection can run then takes the data pointer
    // that its offsets were computed from, so `data + (ptr - data)` folds back to `ptr` below. The
    // earlier read is reached only through unique predecessors, so it dominates.
    for (CallInst *ci : markerCalls(marker))
        if (CallInst *prev = earlierStringDataRead(marker, ci))
            ci->replaceAllUsesWith(prev), ci->eraseFromParent();
    // A rebuilt cursor is `gep i8 data, (ptrtoint p - ptrtoint data)`, which is `p`, itself derived
    // from `data`. LLVM does not fold that, because of pointer provenance, so it is folded here,
    // and a read left with no use is deleted.
    for (CallInst *ci : markerCalls(marker)) {
        SmallVector<GetElementPtrInst *, 4> geps;
        for (User *u : ci->users())
            if (auto *g = dyn_cast<GetElementPtrInst>(u))
                if (g->getPointerOperand() == ci && g->getNumIndices() == 1 &&
                    g->getSourceElementType()->isIntegerTy(8))
                    geps.push_back(g);
        for (GetElementPtrInst *g : geps) {
            auto *sub = dyn_cast<BinaryOperator>(g->getOperand(1));
            if (!sub || sub->getOpcode() != Instruction::Sub) continue;
            auto *pi = dyn_cast<PtrToIntInst>(sub->getOperand(0));
            auto *di = dyn_cast<PtrToIntInst>(sub->getOperand(1));
            if (!pi || !di || di->getPointerOperand() != ci ||
                pi->getPointerOperand()->getType() != g->getType())
                continue;
            g->replaceAllUsesWith(pi->getPointerOperand());
            g->eraseFromParent();
        }
        // Delete the offsets that nobody uses now, from the subtractions up, and then the read
        // itself.
        SmallVector<Instruction *, 8> dead;
        for (User *u : ci->users())
            if (auto *pti = dyn_cast<PtrToIntInst>(u))
                for (User *u2 : pti->users())
                    if (auto *i = dyn_cast<Instruction>(u2))
                        if (isInstructionTriviallyDead(i)) dead.push_back(i);
        for (Instruction *i : dead)
            RecursivelyDeleteTriviallyDeadInstructions(i);
        if (ci->use_empty())
            ci->eraseFromParent();
    }

    for (CallInst *ci : markerCalls(marker)) {
        Value *v = ci->getArgOperand(0);
        auto [constTerm, heapTerm] = splitOnStringConstant(ci, v);
        BasicBlock *contBB = ci->getParent();
        BasicBlock *constBB = constTerm->getParent();

        // The heap arm is a switch on the object's tag. The arm of each form branches to `heapJoin`
        // with its data pointer.
        BasicBlock *heapBB = heapTerm->getParent();
        BasicBlock *heapJoin = SplitBlock(heapBB, heapTerm);
        heapBB->getTerminator()->eraseFromParent();
        Function *fn = heapBB->getParent();
        IRBuilder<> jb(&*heapJoin->getFirstInsertionPt());
        PHINode *heapPhi = jb.CreatePHI(raw, 8, "eco.strdata.heap");
        auto block = [&](const char *name) { return BasicBlock::Create(ctx, name, fn, heapJoin); };
        auto done = [&](IRBuilder<> &b, Value *p) {
            heapPhi->addIncoming(p, b.GetInsertBlock());
            b.CreateBr(heapJoin);
        };
        auto tagOf = [&](IRBuilder<> &b, Value *obj) {
            return b.CreateAnd(b.CreateAlignedLoad(i32Ty, obj, Align(8), "eco.strhdr"), tagMask);
        };
        // A raw pointer to the units in the object at `off`, through the barrier.
        auto inObject = [&](IRBuilder<> &b, Value *obj, uint64_t off) -> Value * {
            Value *field = b.CreateGEP(i8Ty, obj, ConstantInt::get(i64Ty, off), "eco.strunits");
            return b.CreateCall(toRaw, {field}, "eco.strdata");
        };
        // The address of a large body: the address bits of the `body` word, as a raw pointer. The
        // body has no header and does not move, so it need not be a GC pointer. The body word of an
        // external body, which `kLargeExternalFlag` marks, leads to an `ExternalBodyEntry`, whose
        // first word is the address of the payload. That word is loaded in both cases, which is
        // safe because a body is at least 8 bytes, and the flag selects.
        auto largeBody = [&](IRBuilder<> &b, Value *obj, uint64_t off) -> Value * {
            Value *wp = b.CreateGEP(i8Ty, obj, ConstantInt::get(i64Ty, off));
            Value *w = b.CreateAlignedLoad(i64Ty, wp, Align(8), "eco.strbody");
            Value *addr = b.CreateAnd(w, kHPointerAddrMask);
            Value *entryData = b.CreateAlignedLoad(i64Ty, b.CreateIntToPtr(addr, raw), Align(8), "eco.strext");
            Value *hdr = b.CreateAlignedLoad(i32Ty, obj, Align(8), "eco.strlhdr");
            Value *ext = b.CreateICmpNE(b.CreateAnd(hdr, kLargeExternalHeaderBit), ConstantInt::get(i32Ty, 0));
            return b.CreateIntToPtr(b.CreateSelect(ext, entryData, addr), raw, "eco.strdata.large");
        };
        auto u32At = [&](IRBuilder<> &b, Value *obj, uint64_t off) -> Value * {
            Value *fp = b.CreateGEP(i8Ty, obj, ConstantInt::get(i64Ty, off));
            return b.CreateZExt(b.CreateAlignedLoad(i32Ty, fp, Align(4), "eco.stroff"), i64Ty);
        };
        IRBuilder<> hb(heapBB);
        CallInst *base = hb.CreateCall(fwdMarker, {v}, "eco.strbase");
        BasicBlock *coldBB = block("eco.strdata.cold");
        {
            IRBuilder<> cb(coldBB);
            done(cb, cb.CreateCall(slowData, {v}, "eco.strdata.slow"));
        }
        // The units of a slice or UTF-8 view. The tag of its base selects how the base's units are
        // found: `bases` maps a tag to the units' offset in the object, or to 0 for a large body at
        // offset 8. Then `scale * offset` is added. Without a base the result is null if
        // `nullIsNull`, and otherwise the cold call decides.
        auto viaBase = [&](BasicBlock *bb, uint64_t baseOff, uint64_t offOff, uint64_t scale, bool nullIsNull,
                           std::initializer_list<std::pair<unsigned, uint64_t>> bases) {
            IRBuilder<> b(bb);
            Value *wp = b.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, baseOff));
            Value *w = b.CreateAlignedLoad(i64Ty, wp, Align(8), "eco.strbaseword");
            Value *off = b.CreateMul(u32At(b, base, offOff), ConstantInt::get(i64Ty, scale));
            BasicBlock *nullBB = block("eco.strbase.null");
            BasicBlock *liveBB = block("eco.strbase.live");
            b.CreateCondBr(b.CreateICmpEQ(w, ConstantInt::get(i64Ty, 0)), nullBB, liveBB);
            {
                IRBuilder<> nb(nullBB);
                if (nullIsNull) done(nb, ConstantPointerNull::get(raw));
                else nb.CreateBr(coldBB);
            }
            IRBuilder<> lb(liveBB);
            Value *bh = lb.CreateCall(slotToHPtr, {w}, "eco.strbaseobj");
            Value *bobj = lb.CreateCall(fwdMarker, {bh}, "eco.strbaseres");
            Value *btag = tagOf(lb, bobj);
            BasicBlock *addBB = block("eco.strbase.add");
            IRBuilder<> ab(addBB);
            PHINode *bp = ab.CreatePHI(raw, 4, "eco.strbasedata");
            SwitchInst *sw = lb.CreateSwitch(btag, coldBB, bases.size());
            for (auto [t, objOff] : bases) {
                BasicBlock *arm = block("eco.strbase.form");
                sw->addCase(ConstantInt::get(cast<IntegerType>(i32Ty), t), arm);
                IRBuilder<> fb(arm);
                Value *p = objOff ? inObject(fb, bobj, objOff) : largeBody(fb, bobj, 8);
                bp->addIncoming(p, arm);
                fb.CreateBr(addBB);
            }
            done(ab, ab.CreateGEP(i8Ty, bp, off, "eco.strdata.at"));
        };

        Value *tag = tagOf(hb, base);
        BasicBlock *u16BB = block("eco.str.u16"), *u8BB = block("eco.str.u8"), *largeBB = block("eco.str.large"),
                   *sliceBB = block("eco.str.slice"), *viewBB = block("eco.str.view");
        SwitchInst *sw = hb.CreateSwitch(tag, coldBB, 5);
        sw->addCase(ConstantInt::get(cast<IntegerType>(i32Ty), Elm::Tag_String), u16BB);
        sw->addCase(ConstantInt::get(cast<IntegerType>(i32Ty), Elm::Tag_StringUtf8Leaf), u8BB);
        sw->addCase(ConstantInt::get(cast<IntegerType>(i32Ty), Elm::Tag_LargeStringHeader), largeBB);
        sw->addCase(ConstantInt::get(cast<IntegerType>(i32Ty), Elm::Tag_StringSlice), sliceBB);
        sw->addCase(ConstantInt::get(cast<IntegerType>(i32Ty), Elm::Tag_StringUtf8View), viewBB);
        sw->setMetadata(LLVMContext::MD_prof, coldSwitch);
        { IRBuilder<> b(u16BB); done(b, inObject(b, base, kStringCharsOffset)); }
        { IRBuilder<> b(u8BB); done(b, inObject(b, base, kStringUtf8BytesOffset)); }
        { IRBuilder<> b(largeBB); done(b, largeBody(b, base, kLargeStringBodyOffset)); }
        viaBase(sliceBB, kSliceBaseOffset, kSliceOffsetOffset, 2, /*nullIsNull=*/false,
                {{Elm::Tag_String, kStringCharsOffset}, {Elm::Tag_LargeStringHeader, 0}});
        viaBase(viewBB, kUtf8ViewBaseOffset, kUtf8ViewOffsetOffset, 1, /*nullIsNull=*/true,
                {{Elm::Tag_StringUtf8Leaf, kStringUtf8BytesOffset}, {Elm::Tag_ByteBuffer, kByteBufferBytesOffset},
                 {Elm::Tag_LargeByteHeader, 0}});

        IRBuilder<> pb(&*contBB->getFirstInsertionPt());
        PHINode *phi = pb.CreatePHI(raw, 2, "eco.strdata.phi");
        phi->addIncoming(ConstantPointerNull::get(raw), constBB);
        phi->addIncoming(heapPhi, heapJoin);
        ci->replaceAllUsesWith(phi);
        ci->eraseFromParent();
    }
    if (!marker->use_empty())
        report_fatal_error("expandStringDataMarkers: surviving marker use");
    marker->eraseFromParent();
}

/// Replaces each `__eco_hashed_hash_inline` marker call in `m` with the i32 hash stored for a
/// `Hash.Hashed` value.
///
/// Bit 53 of the value's word says whether it is a view, that is, the word of the hashed value
/// itself with the bit added, or a wrapper object. The low 43 bits are the object's address in both
/// cases:
///
///  a wrapper                    -> the u32 at byte 8 (ElmHashed.hash)
///  a view of a Custom or Record -> the u32 at 16 + 8 * (header.size + header.unboxed)
///  a view of any other object   -> a call of `eco_hashed_view_hash`, on the cold edge
///
/// A loaded 0 means that the hash is not computed yet, and then `eco_hashed_view_hash` is called,
/// which stores it.
///
/// The marker exists because the read can sit inside a single-block `scf` region. Must run before
/// `expandInlineDerefs`. Erases the marker's declaration, and stops the process with a fatal error
/// if a use survives.
static void expandHashedHashMarkers(Module &m) {
    Function *marker = m.getFunction("__eco_hashed_hash_inline");
    if (!marker || marker->use_empty()) {
        if (marker) marker->eraseFromParent();
        return;
    }

    LLVMContext &ctx = m.getContext();
    Type *i8Ty = Type::getInt8Ty(ctx);
    Type *i32Ty = Type::getInt32Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    PointerType *as1 = PointerType::get(ctx, 1);

    FunctionCallee fwdMarker = m.getOrInsertFunction(
        "__eco_resolve_fwd", FunctionType::get(as1, {as1}, /*isVarArg=*/false));
    if (auto *ff = dyn_cast<Function>(fwdMarker.getCallee()))
        ff->addFnAttr("gc-leaf-function");
    FunctionCallee slowFn = m.getOrInsertFunction(
        "eco_hashed_view_hash", FunctionType::get(i64Ty, {as1}, /*isVarArg=*/false));
    if (auto *sf = dyn_cast<Function>(slowFn.getCallee()))
        sf->addFnAttr("gc-leaf-function");

    SmallVector<CallInst *, 64> calls;
    for (User *u : marker->users())
        if (auto *ci = dyn_cast<CallInst>(u))
            calls.push_back(ci);

    const uint64_t tagMask = (1ULL << TAG_BITS) - 1;
    for (CallInst *ci : calls) {
        Value *v = ci->getArgOperand(0);
        IRBuilder<> b(ci);
        // Every use of the `ptrtoint` stays in this block.
        Value *bits = b.CreatePtrToInt(v, i64Ty, "eco.hbits");
        Value *isView = b.CreateICmpNE(b.CreateAnd(b.CreateLShr(bits, 53), 1), ConstantInt::get(i64Ty, 0),
                                       "eco.hview");
        Value *addr = b.CreateIntrinsic(Intrinsic::ptrmask, {as1, i64Ty},
                                        {v, ConstantInt::get(i64Ty, (1ULL << 43) - 1)}, nullptr, "eco.haddr");
        CallInst *base = b.CreateCall(fwdMarker, {addr}, "eco.hbase");
        Value *header = b.CreateAlignedLoad(i64Ty, base, Align(8), "eco.hhdr");
        Value *tag = b.CreateAnd(header, tagMask);
        Value *slotted = b.CreateOr(b.CreateICmpEQ(tag, ConstantInt::get(i64Ty, Elm::Tag_Custom)),
                                    b.CreateICmpEQ(tag, ConstantInt::get(i64Ty, Elm::Tag_Record)));
        Value *slow = b.CreateAnd(isView, b.CreateNot(slotted), "eco.hslow");

        Instruction *slowTerm = nullptr, *fastTerm = nullptr;
        SplitBlockAndInsertIfThenElse(slow, ci, &slowTerm, &fastTerm,
                                      MDBuilder(ctx).createBranchWeights(1, 1000));
        BasicBlock *contBB = ci->getParent();

        IRBuilder<> sb(slowTerm);
        Value *slowHash = sb.CreateTrunc(sb.CreateCall(slowFn, {v}), i32Ty, "eco.hslowhash");
        BasicBlock *slowBB = slowTerm->getParent();

        IRBuilder<> fb(fastTerm);
        Value *words = fb.CreateAdd(fb.CreateLShr(header, 32), fb.CreateAnd(fb.CreateLShr(header, 10), 63));
        Value *viewOff = fb.CreateAdd(fb.CreateShl(words, 3), ConstantInt::get(i64Ty, 16));
        Value *off = fb.CreateSelect(isView, viewOff, ConstantInt::get(i64Ty, 8));
        Value *hp = fb.CreateGEP(i8Ty, base, off, "eco.hslotp");
        Value *fastHash = fb.CreateAlignedLoad(i32Ty, hp, Align(4), "eco.hhash");
        BasicBlock *fastBB = fastTerm->getParent();

        IRBuilder<> pb(&*contBB->getFirstInsertionPt());
        PHINode *phi = pb.CreatePHI(i32Ty, 2, "eco.hhash.phi");
        phi->addIncoming(slowHash, slowBB);
        phi->addIncoming(fastHash, fastBB);

        // The slot of a Custom or Record reads 0 until its hash is first needed, and the cold call
        // fills it. The hash of a wrapper and a filled slot are never 0.
        Value *empty = pb.CreateICmpEQ(phi, ConstantInt::get(i32Ty, 0), "eco.hempty");
        Instruction *fillTerm = SplitBlockAndInsertIfThen(empty, ci, /*Unreachable=*/false,
                                                          MDBuilder(ctx).createBranchWeights(1, 1000));
        BasicBlock *fillBB = fillTerm->getParent();
        IRBuilder<> eb(fillTerm);
        Value *filled = eb.CreateTrunc(eb.CreateCall(slowFn, {v}), i32Ty, "eco.hfilled");
        BasicBlock *readBB = phi->getParent();
        IRBuilder<> qb(&*ci->getParent()->getFirstInsertionPt());
        PHINode *result = qb.CreatePHI(i32Ty, 2, "eco.hhash.res");
        result->addIncoming(filled, fillBB);
        result->addIncoming(phi, readBB);

        ci->replaceAllUsesWith(result);
        ci->eraseFromParent();
    }

    if (!marker->use_empty())
        report_fatal_error("expandHashedHashMarkers: surviving marker use");
    marker->eraseFromParent();
}

/// Replaces each call to `eco_scratch_push_scalar` or `eco_scratch_push_boxed` in `m` with an
/// inline push onto the list scratch stack, and keeps the call as its slow path:
///
///  %st  = call ptr @eco_list_scratch_state()     ; memory(none) gc-leaf
///  %len = load i64, %st+16;  %cap = load i64, %st+24
///  len < cap ?
///      store word, (load ptr %st)[len];  store i8 kind, (load ptr %st+8)[len];
///      store len+1, %st+16                       ; published: the root scanner reads it
///    : call the push function                    ; a full stack, grown there
///
/// A boxed value's word goes through the `__eco_hptr_to_slot` barrier. Once it is stored, the
/// runtime's root scanner keeps it current. The state's address does not change within a thread.
/// Its contents are loaded again at every push, so a callback that pushes and makes the arrays grow
/// leaves nothing stale. None of this can collect.
///
/// Does nothing when `ECO_INLINE_LIST_PUSH` is `0`.
static void expandListScratchPushes(Module &m) {
    if (const char *e = std::getenv("ECO_INLINE_LIST_PUSH"); e && StringRef(e) == "0")
        return;
    Function *scalarFn = m.getFunction("eco_scratch_push_scalar");
    Function *boxedFn = m.getFunction("eco_scratch_push_boxed");
    if ((!scalarFn || scalarFn->use_empty()) && (!boxedFn || boxedFn->use_empty()))
        return;
    LLVMContext &ctx = m.getContext();
    Type *i8Ty = Type::getInt8Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    PointerType *as0 = PointerType::get(ctx, 0);
    PointerType *as1 = PointerType::get(ctx, 1);

    FunctionCallee stateCallee = m.getOrInsertFunction("eco_list_scratch_state",
                                                       FunctionType::get(as0, {}, /*isVarArg=*/false));
    if (auto *sf = dyn_cast<Function>(stateCallee.getCallee())) {
        sf->setDoesNotAccessMemory();
        sf->setDoesNotThrow();
        sf->setWillReturn();
        sf->setSpeculatable();
        sf->addFnAttr("gc-leaf-function");
    }
    FunctionCallee toSlot = m.getOrInsertFunction(eco::kHPtrToSlotSym,
                                                  FunctionType::get(i64Ty, {as1}, /*isVarArg=*/false));
    if (auto *tf = dyn_cast<Function>(toSlot.getCallee()))
        tf->addFnAttr("gc-leaf-function");
    MDNode *fastLikely = MDBuilder(ctx).createBranchWeights(/*fast=*/1u << 20, /*slow=*/1);

    for (Function *fn : {scalarFn, boxedFn}) {
        if (!fn || fn->use_empty())
            continue;
        const bool boxed = fn == boxedFn;
        SmallVector<CallInst *, 32> calls;
        for (User *u : fn->users())
            if (auto *ci = dyn_cast<CallInst>(u); ci && ci->getCalledFunction() == fn)
                calls.push_back(ci);
        for (CallInst *ci : calls) {
            IRBuilder<> b(ci);
            Value *word = boxed ? (Value *)b.CreateCall(toSlot, {ci->getArgOperand(0)}, "eco.ls.word")
                                : ci->getArgOperand(0);
            Value *kind = boxed ? (Value *)ConstantInt::get(i8Ty, 0)
                                : b.CreateTrunc(b.CreateAnd(ci->getArgOperand(1), ConstantInt::get(i64Ty, 3)), i8Ty);
            Value *st = b.CreateCall(stateCallee, {}, "eco.ls.state");
            Value *kindsP = b.CreateGEP(i8Ty, st, ConstantInt::get(i64Ty, 8), "eco.ls.kindsp");
            Value *lenP = b.CreateGEP(i8Ty, st, ConstantInt::get(i64Ty, 16), "eco.ls.lenp");
            Value *capP = b.CreateGEP(i8Ty, st, ConstantInt::get(i64Ty, 24), "eco.ls.capp");
            Value *len = b.CreateAlignedLoad(i64Ty, lenP, Align(8), "eco.ls.len");
            Value *cap = b.CreateAlignedLoad(i64Ty, capP, Align(8), "eco.ls.cap");
            Value *room = b.CreateICmpULT(len, cap, "eco.ls.room");

            Instruction *fastTerm = nullptr, *slowTerm = nullptr;
            SplitBlockAndInsertIfThenElse(room, ci, &fastTerm, &slowTerm, fastLikely);

            IRBuilder<> fb(fastTerm);
            Value *bits = fb.CreateAlignedLoad(as0, st, Align(8), "eco.ls.bits");
            Value *kinds = fb.CreateAlignedLoad(as0, kindsP, Align(8), "eco.ls.kinds");
            fb.CreateAlignedStore(word, fb.CreateGEP(i64Ty, bits, len), Align(8));
            fb.CreateAlignedStore(kind, fb.CreateGEP(i8Ty, kinds, len), Align(1));
            fb.CreateAlignedStore(fb.CreateAdd(len, ConstantInt::get(i64Ty, 1)), lenP, Align(8));

            IRBuilder<> sb(slowTerm);
            SmallVector<Value *, 2> args(ci->args());
            CallInst *slow = sb.CreateCall(fn, args);
            slow->setAttributes(ci->getAttributes());

            ci->eraseFromParent();
        }
    }
}

/// Replaces each call to `eco_string_scratch_push_cp` in `m` with an inline push onto the String
/// unit scratch, and keeps the call as its slow path:
///
///  %st  = call ptr @eco_string_scratch_state()   ; memory(none) gc-leaf
///  %len = load i64, %st+8;  %cap = load i64, %st+16
///  cp < 0x10000 && len < cap ?
///      store i16 cp, (load ptr %st)[len];  store len+1, %st+8
///    : call @eco_string_scratch_push_cp(cp)      ; a surrogate pair or a full buffer
///
/// The state's address does not change within a thread, so LLVM may move the state call out of a
/// loop. Its contents are loaded again at every push, so a callback that pushes and makes the
/// buffer grow leaves nothing stale. The scratch is not on the heap, so none of this can collect.
///
/// Does nothing when `ECO_INLINE_STRING_PUSH` is `0`.
static void expandStringScratchPushes(Module &m) {
    if (const char *e = std::getenv("ECO_INLINE_STRING_PUSH"); e && StringRef(e) == "0")
        return;
    Function *fn = m.getFunction("eco_string_scratch_push_cp");
    if (!fn || fn->use_empty())
        return;
    LLVMContext &ctx = m.getContext();
    Type *i8Ty = Type::getInt8Ty(ctx);
    Type *i16Ty = Type::getInt16Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    PointerType *as0 = PointerType::get(ctx, 0);

    FunctionCallee stateCallee = m.getOrInsertFunction("eco_string_scratch_state",
                                                       FunctionType::get(as0, {}, /*isVarArg=*/false));
    if (auto *sf = dyn_cast<Function>(stateCallee.getCallee())) {
        sf->setDoesNotAccessMemory();
        sf->setDoesNotThrow();
        sf->setWillReturn();
        sf->setSpeculatable();
        sf->addFnAttr("gc-leaf-function");
    }
    MDNode *fastLikely = MDBuilder(ctx).createBranchWeights(/*fast=*/1u << 20, /*slow=*/1);

    SmallVector<CallInst *, 32> calls;
    for (User *u : fn->users())
        if (auto *ci = dyn_cast<CallInst>(u); ci && ci->getCalledFunction() == fn)
            calls.push_back(ci);

    for (CallInst *ci : calls) {
        Value *cp = ci->getArgOperand(0);
        IRBuilder<> b(ci);
        Value *st = b.CreateCall(stateCallee, {}, "eco.ss.state");
        Value *lenP = b.CreateGEP(i8Ty, st, ConstantInt::get(i64Ty, 8), "eco.ss.lenp");
        Value *capP = b.CreateGEP(i8Ty, st, ConstantInt::get(i64Ty, 16), "eco.ss.capp");
        Value *len = b.CreateAlignedLoad(i64Ty, lenP, Align(8), "eco.ss.len");
        Value *cap = b.CreateAlignedLoad(i64Ty, capP, Align(8), "eco.ss.cap");
        Value *bmp = b.CreateICmpULT(cp, ConstantInt::get(i64Ty, 0x10000), "eco.ss.bmp");
        Value *room = b.CreateICmpULT(len, cap, "eco.ss.room");
        Value *fast = b.CreateAnd(bmp, room, "eco.ss.fast");

        Instruction *fastTerm = nullptr, *slowTerm = nullptr;
        SplitBlockAndInsertIfThenElse(fast, ci, &fastTerm, &slowTerm, fastLikely);

        IRBuilder<> fb(fastTerm);
        Value *data = fb.CreateAlignedLoad(as0, st, Align(8), "eco.ss.data");
        Value *slot = fb.CreateGEP(i16Ty, data, len, "eco.ss.slot");
        fb.CreateAlignedStore(fb.CreateTrunc(cp, i16Ty), slot, Align(2));
        fb.CreateAlignedStore(fb.CreateAdd(len, ConstantInt::get(i64Ty, 1)), lenP, Align(8));

        IRBuilder<> sb(slowTerm);
        CallInst *slow = sb.CreateCall(fn, {cp});
        slow->setAttributes(ci->getAttributes());

        ci->eraseFromParent();
    }
}

/// Expands the list head and tail projection markers in `m`. The tail function may allocate, so it
/// is not gc-leaf.
static void expandListProjMarkers(Module &m) {
    expandListProjMarker(m, "__eco_list_head_inline", /*slotOffset=*/8,
                         "eco_list_head_hybrid", /*slowIsGcLeaf=*/true);
    expandListProjMarker(m, "__eco_list_tail_inline", /*slotOffset=*/16,
                         "eco_list_tail_hybrid", /*slowIsGcLeaf=*/false);
}

/// Replaces each `__eco_get_tag_inline` marker call in `m` with inline code that gives the
/// constructor tag of a value. The answer must stay the same as that of the runtime's
/// `eco_get_tag`:
///
///  embedded constant: a Bool         -> 0 or 1
///                     a null-cons    -> the constructor index in the word
///                     any other      -> CONSTANT_TAG
///  heap object:       Tag_Custom     -> ctor, the low 16 bits of the word at +8
///                     Tag_Cons       -> 1
///                     Tag_ConsChunk  -> 1, if the module can hold chunked lists
///                     any other      -> 0
///
/// A null-cons constant usually stands for a constructor without arguments; `NULL_CONS_SHIFT` in
/// `allocator/Heap.hpp` describes the word. The upper bits of a Custom's word at +8 are its unboxed
/// bitmap, so the load is of 16 bits. The module can hold chunked lists if it uses
/// `eco_enable_list_chunks` or has the module flag `eco-list-chunks`; otherwise the test for a
/// chunk is left out.
///
/// The marker exists because `eco.get_tag` can sit inside a single-block `scf` region, where the
/// MLIR lowering cannot create blocks. The heap arm emits a `__eco_resolve_fwd` call, so this must
/// run before `expandInlineDerefs`. Erases the marker's declaration, and stops the process with a
/// fatal error if a use survives.
static void expandGetTagMarkers(Module &m) {
    Function *marker = m.getFunction("__eco_get_tag_inline");
    if (!marker || marker->use_empty()) {
        if (marker) marker->eraseFromParent();
        return;
    }

    LLVMContext &ctx = m.getContext();
    Type *u16Ty = Type::getInt16Ty(ctx);  // Custom.ctor
    Type *i32Ty = Type::getInt32Ty(ctx);
    Type *i64Ty = Type::getInt64Ty(ctx);
    Type *i8Ty = Type::getInt8Ty(ctx);
    PointerType *as1 = PointerType::get(ctx, 1);

    FunctionCallee fwdMarker = m.getOrInsertFunction(
        "__eco_resolve_fwd", FunctionType::get(as1, {as1}, /*isVarArg=*/false));
    if (auto *ff = dyn_cast<Function>(fwdMarker.getCallee()))
        ff->addFnAttr("gc-leaf-function");

    SmallVector<CallInst *, 64> calls;
    for (User *u : marker->users())
        if (auto *ci = dyn_cast<CallInst>(u))
            calls.push_back(ci);

    for (CallInst *ci : calls) {
        Value *v = ci->getArgOperand(0);
        IRBuilder<> b(ci);
        Value *bits = b.CreatePtrToInt(v, i64Ty, "eco.tagbits");
        // Every use of the `ptrtoint` stays in this block, so no integer copy of the pointer lives
        // across a collection. The later blocks use only values computed from it here.
        Value *ptrInd = b.CreateAnd(b.CreateLShr(bits, 2), 1);
        Value *constField = b.CreateAnd(bits, 3, "eco.constfield");
        // The constructor index of a null-cons constant, also computed here for that reason.
        Value *nullConsIdx = b.CreateAnd(
            b.CreateLShr(bits, NULL_CONS_SHIFT),
            ConstantInt::get(i64Ty, NULL_CONS_MAX), "eco.nullconsidx");
        Value *isConst =
            b.CreateICmpNE(ptrInd, ConstantInt::get(i64Ty, 0), "eco.isconst");

        Instruction *embTerm = nullptr, *heapTerm = nullptr;
        SplitBlockAndInsertIfThenElse(isConst, ci, &embTerm, &heapTerm);
        BasicBlock *contBB = ci->getParent();

        IRBuilder<> tb(embTerm);
        Value *isTrue = tb.CreateICmpEQ(constField, ConstantInt::get(i64Ty, 1));
        Value *isFalse = tb.CreateICmpEQ(constField, ConstantInt::get(i64Ty, 0));
        Value *isBool = tb.CreateOr(isTrue, isFalse);
        Value *isNullCons = tb.CreateICmpEQ(
            constField, ConstantInt::get(i64Ty, (uint64_t)Elm::Const_NullCons),
            "eco.isnullcons");
        Value *embTag = tb.CreateSelect(
            isNullCons, tb.CreateTrunc(nullConsIdx, i32Ty),
            tb.CreateSelect(
                isBool, tb.CreateZExt(isTrue, i32Ty),
                ConstantInt::get(i32Ty, (uint64_t)CONSTANT_TAG)),
            "eco.embtag");
        BasicBlock *embBB = embTerm->getParent();

        IRBuilder<> hb(heapTerm);
        CallInst *base = hb.CreateCall(fwdMarker, {v}, "eco.tagbase");
        Value *hdr = hb.CreateAlignedLoad(i32Ty, base, Align(8), "eco.taghdr");
        Value *tag = hb.CreateAnd(hdr, (1u << TAG_BITS) - 1, "eco.tag");
        Value *isCustom =
            hb.CreateICmpEQ(tag, ConstantInt::get(i32Ty, (uint64_t)Elm::Tag_Custom));
        Instruction *custTerm = nullptr, *otherTerm = nullptr;
        SplitBlockAndInsertIfThenElse(isCustom, heapTerm, &custTerm, &otherTerm);
        BasicBlock *heapJoinBB = heapTerm->getParent();

        IRBuilder<> cb(custTerm);
        Value *ctorPtr =
            cb.CreateGEP(i8Ty, base, ConstantInt::get(i64Ty, 8), "eco.ctorp");
        Value *ctor = cb.CreateZExt(
            cb.CreateAlignedLoad(u16Ty, ctorPtr, Align(8), "eco.ctor"), i32Ty);
        BasicBlock *custBB = custTerm->getParent();

        IRBuilder<> ob(otherTerm);
        Value *isCons =
            ob.CreateICmpEQ(tag, ConstantInt::get(i32Ty, (uint64_t)Elm::Tag_Cons));
        // A chunk is a list Cons too. The extra compare is made only in a module that can hold
        // chunks.
        {
            // In a module split in MLIR, only `main`'s partition has the call that enables chunks,
            // which is why the module flag is also read.
            Function *chunksEnable = m.getFunction("eco_enable_list_chunks");
            if ((chunksEnable && !chunksEnable->use_empty()) ||
                m.getModuleFlag("eco-list-chunks")) {
                Value *isChunk = ob.CreateICmpEQ(
                    tag,
                    ConstantInt::get(i32Ty, (uint64_t)Elm::Tag_ConsChunk));
                isCons = ob.CreateOr(isCons, isChunk, "eco.isconslike");
            }
        }
        Value *consOrZero = ob.CreateSelect(isCons, ConstantInt::get(i32Ty, 1),
                                            ConstantInt::get(i32Ty, 0));
        BasicBlock *otherBB = otherTerm->getParent();

        IRBuilder<> jb(&*heapJoinBB->getFirstInsertionPt());
        PHINode *heapTag = jb.CreatePHI(i32Ty, 2, "eco.heaptag");
        heapTag->addIncoming(ctor, custBB);
        heapTag->addIncoming(consOrZero, otherBB);

        IRBuilder<> pb(&*contBB->getFirstInsertionPt());
        PHINode *result = pb.CreatePHI(i32Ty, 2, "eco.gettag");
        result->addIncoming(embTag, embBB);
        result->addIncoming(heapTag, heapJoinBB);

        ci->replaceAllUsesWith(result);
        ci->eraseFromParent();
    }

    if (!marker->use_empty())
        report_fatal_error("expandGetTagMarkers: surviving __eco_get_tag_inline use");
    marker->eraseFromParent();
}

/// Returns whether every call in `f` is to an intrinsic or to a function with the attribute
/// `gc-leaf-function`. An indirect call counts as one that may collect.
///
/// Such a body holds no statepoint after RS4GC, so nothing can be live across one, and inlining it
/// before RS4GC is sound however the casts in it fold.
static bool bodyIsGCCallFree(const Function &f) {
    for (const BasicBlock &bb : f)
        for (const Instruction &i : bb)
            if (auto *cb = dyn_cast<CallBase>(&i)) {
                const Function *cf = cb->getCalledFunction();
                if (!cf)
                    return false; // an indirect call may collect
                if (cf->isIntrinsic())
                    continue;
                if (cf->hasFnAttribute("gc-leaf-function"))
                    continue;
                return false;
            }
    return true;
}

/// Returns whether the GC-free and capacity-hoisting analyses count the call `cb` as gc-leaf. This
/// is `llvm::callsGCLeafFunction`, except that a call that is not direct, but whose operand
/// stripped of casts is a defined function or one with a capacity-hoisting fact, counts as not
/// leaf.
///
/// `callsGCLeafFunction` reads gc-leaf off the called operand without a type check, so it counts a
/// call to a stamped generated function through another type as leaf. Hoisting must not: a GC-free
/// function may still use nursery headroom, so a call that looked transparent inside a run would
/// break the run's guarantee. RS4GC can use the plain answer, because the target cannot collect.
static bool leafForAnalysis(const CallBase *cb, const TargetLibraryInfo &TLI) {
    if (!cb->getCalledFunction())
        if (auto *f = dyn_cast<Function>(
                cb->getCalledOperand()->stripPointerCasts()))
            if (!f->isDeclaration() ||
                f->hasFnAttribute(caphoist::kAttrBudget) ||
                f->hasFnAttribute(caphoist::kAttrTop))
                return false;
    return llvm::callsGCLeafFunction(cb, TLI);
}

/// Finds the defined functions of `m` that cannot collect and, when `mode` is `Stamp`, stamps them
/// `gc-leaf-function`, so that RS4GC leaves direct calls to them alone. `Census` stamps nothing.
/// Prints a summary when `mode` is `Census` or `ECO_GCFREE_LEAF` is set, and writes lists of names
/// when `ECO_GCFREE_LEAF_DUMP` or `ECO_GCFREE_ALL_DUMP` is set. When `ECO_CAP_GCLEAF_REPORT` is set
/// it also prints how many of the `$cap` functions defined in `m` are gc-leaf.
///
/// A function is poisoned by interposable linkage, a landing pad, an invoke or callbr, or a call
/// that `leafForAnalysis` does not count as leaf and whose callee is not a defined,
/// non-interposable function of `m`. Poison spreads from callee to caller until nothing changes. A
/// cycle of functions without poison stays GC-free, which is right, since recursion without
/// allocation cannot collect.
///
/// It must run after the markers are expanded, when an allocation that can collect is visible as a
/// call to a function that is not gc-leaf, such as `eco_alloc_inline_slow`. The generated code has
/// no write barrier and no safepoint poll.
///
/// When `twinFree` is not null, the function checks the stamps of the MLIR pass instead. It adds
/// the GC-free functions to `*twinFree` and stamps and prints nothing. A call to a defined,
/// non-interposable callee is then followed before its attribute is read, so that the stamps
/// already on definitions cannot make the two agree.
static void propagateGcFreeLeafAttrs(
    Module &m, GcFreeMode mode,
    DenseSet<const Function *> *twinFree = nullptr) {
    TargetLibraryInfoImpl TLII(m.getTargetTriple());
    TargetLibraryInfo TLI(TLII);

    // The callers of each defined function, and the functions poisoned from the start.
    DenseMap<const Function *, SmallPtrSet<Function *, 8>> callers;
    SmallVector<Function *, 128> worklist;
    DenseSet<const Function *> poisoned;

    unsigned numDefined = 0;
    for (Function &f : m) {
        if (f.isDeclaration())
            continue;
        ++numDefined;
        bool poison = f.isInterposable(); // another body may be linked
        for (BasicBlock &bb : f) {
            if (poison)
                break;
            for (Instruction &i : bb) {
                if (isa<LandingPadInst>(i)) { // not expected in generated code
                    poison = true;
                    break;
                }
                auto *cb = dyn_cast<CallBase>(&i);
                if (!cb)
                    continue;
                if (!isa<CallInst>(cb)) { // invoke or callbr, not expected
                    poison = true;
                    break;
                }
                if (twinFree) {
                    Function *dc = cb->getCalledFunction();
                    if (dc && !dc->isDeclaration() && !dc->isInterposable()) {
                        callers[dc].insert(&f);
                        continue;
                    }
                }
                if (leafForAnalysis(cb, TLI))
                    continue; // RS4GC gives it no statepoint
                Function *callee = cb->getCalledFunction();
                if (callee && !callee->isDeclaration() &&
                    !callee->isInterposable()) {
                    callers[callee].insert(&f); // decided below
                    continue;
                }
                poison = true; // indirect call, or non-gc-leaf declaration
                break;
            }
        }
        if (poison) {
            poisoned.insert(&f);
            worklist.push_back(&f);
        }
    }

    while (!worklist.empty()) {
        Function *g = worklist.pop_back_val();
        auto it = callers.find(g);
        if (it == callers.end())
            continue;
        for (Function *caller : it->second)
            if (poisoned.insert(caller).second)
                worklist.push_back(caller);
    }

    if (twinFree) {
        for (Function &f : m)
            if (!f.isDeclaration() && !poisoned.count(&f))
                twinFree->insert(&f);
        return;
    }

    // `numSites` is the number of direct calls that will lose their statepoint. It is counted
    // before the stamps are set, while `callsGCLeafFunction` is still false for calls to these
    // functions.
    unsigned numFree = 0, numSites = 0;
    SmallVector<Function *, 64> freeFns;
    for (Function &f : m) {
        if (f.isDeclaration())
            continue;
        if (!poisoned.count(&f)) {
            ++numFree;
            freeFns.push_back(&f);
        }
        for (BasicBlock &bb : f)
            for (Instruction &i : bb)
                if (auto *cb = dyn_cast<CallBase>(&i))
                    if (Function *callee = cb->getCalledFunction())
                        if (!callee->isDeclaration() &&
                            !poisoned.count(callee) &&
                            !llvm::callsGCLeafFunction(cb, TLI))
                            ++numSites;
    }

    if (const char *dump = ::getenv("ECO_GCFREE_LEAF_DUMP")) {
        std::ofstream out(partitionDumpPath(dump));
        for (Function *f : freeFns)
            out << f->getName().str() << "\n";
    }
    // Every function still defined here. The prepass that inlines `$cap` functions may have deleted
    // some.
    if (const char *dump = ::getenv("ECO_GCFREE_ALL_DUMP")) {
        std::ofstream out(partitionDumpPath(dump));
        for (Function &f : m)
            if (!f.isDeclaration())
                out << f.getName().str() << "\n";
    }

    if (mode == GcFreeMode::Stamp)
        for (Function *f : freeFns)
            f->addFnAttr("gc-leaf-function");

    // An ordinary build prints nothing, because stamping is on by default.
    if (mode == GcFreeMode::Census || envNamed("ECO_GCFREE_LEAF"))
        llvm::errs() << "[gcfree] " << numFree << "/" << numDefined
                     << " functions GC-free, " << numSites
                     << " direct call sites de-statepointed (mode="
                     << (mode == GcFreeMode::Stamp ? "stamp" : "census")
                     << ")\n";

    // How many `$cap` functions that are left are stamped. Small ones that the prepass inlined and
    // deleted are not counted.
    if (envNamed("ECO_CAP_GCLEAF_REPORT")) {
        unsigned capTotal = 0, capLeaf = 0;
        for (Function &f : m) {
            if (f.isDeclaration() || !f.getName().ends_with("$cap"))
                continue;
            ++capTotal;
            if (f.hasFnAttribute("gc-leaf-function"))
                ++capLeaf;
        }
        llvm::errs() << "[cap-gcleaf] calleeGcLeaf{stamped=" << capLeaf
                     << " capClones=" << capTotal
                     << "} (population = all $cap clones; see EcoBackend note)\n";
    }
}

//---------------------------------------------------------------------
// Capacity-check hoisting.
//
// An inline allocation normally checks the nursery's remaining space itself. If the only things in a
// function that can collect are its own inline allocations, of fixed size and bounded number, and
// calls of functions of the same kind, then their total, the function's budget, can be checked once
// in advance. If the budget is not 0 and every caller is known, the function is covered: its markers
// become unchecked, and its callers make sure that its budget is free before they call it. A caller
// that is not covered itself checks once for a run, a sequence of markers and covered calls inside
// one block, at the run's head. That one check is called the ensure.
//
// A function is top when it has no known budget within the limit. Its callers reserve nothing for
// it, but markers in one run inside it can still share one check.
//
// Hoisting runs before `expandInlineAllocs`, while `__eco_alloc_inline` markers still carry their
// constant sizes.
//---------------------------------------------------------------------

/// Returns whether `f` is not null and is one of the functions that the marker table lists as using
/// nursery headroom. They are gc-leaf and still break a run's guarantee.
static bool isHeadroomBreaker(const Function *f) {
    return f && markers::isHeadroomBreaker(f->getName());
}

/// Adds to `inCycle` every block of `f` that sits inside a cycle of the control-flow graph, self
/// loops included. A marker there can run any number of times, so its bytes have no fixed budget.
static void computeBlockCycles(Function &f,
                               SmallPtrSetImpl<BasicBlock *> &inCycle) {
    for (scc_iterator<Function *> it = scc_begin(&f); !it.isAtEnd(); ++it)
        if (it.hasCycle()) // also true for a self loop
            for (BasicBlock *bb : *it)
                inCycle.insert(bb);
}

namespace {
/// Why a function is top, as counted in the summary. The values are those of `caphoist::Reason`, in
/// the same order.
enum class TopReason { None, Loop, Cycle, Budget, Other };

/// What the analysis knows about one defined function.
struct CapHoistInfo {
    /// The bytes of the function's own markers outside cycles.
    uint64_t ownBytes = 0;
    /// The function's budget. Meaningful only when `top` is false.
    uint64_t budget = 0;
    bool top = false; ///< Whether the function has no known budget within the limit.
    TopReason reason = TopReason::None;
    /// Whether the function's callers can be made to reserve its budget. With a plan, whether it is
    /// covered.
    bool eligible = false;
    bool addrTaken = false;
    /// Whether the function has non-local linkage, so that callers outside the module may exist.
    bool nonLocal = false;
    /// Whether the function calls itself directly.
    bool selfEdge = false;
    /// The direct calls that the scan recorded: the callee, and whether the call is in a cycle.
    SmallVector<std::pair<Function *, bool>, 8> callees;
    SmallVector<CallInst *, 4> markers; ///< The function's own markers outside cycles.
    /// For a covered function, the number of direct calls from functions that are not covered; 0 for
    /// any other.
    unsigned numSites = 0;
};

/// The state of one node in a walk that finds strongly connected components. Nothing in this file
/// uses it.
struct TarjanNode {
    unsigned index = 0;
    unsigned low = 0;
    bool onStack = false;
    bool visited = false;
};

/// One run: a sequence of markers and covered calls in one basic block with nothing between them
/// that breaks the guarantee.
///
/// Runs are recorded by the scan and emitted afterwards. Emitting an ensure splits the block at the
/// run's head, so a loop that emitted while it scanned would meet the moved rest of the run again
/// and never end. The pointers to instructions stay valid across the splits.
struct CapHoistRun {
    Instruction *head = nullptr; ///< The first element, before which the ensure goes. Null in an empty run.
    Instruction *tail = nullptr; ///< The last element. Null in an empty run.
    /// The bytes the ensure must reserve: the marker sizes plus the budgets of the covered calls.
    uint64_t bytes = 0;
    /// The number of elements, markers and covered calls together.
    unsigned elems = 0;
    /// The number of covered calls.
    unsigned covCalls = 0;
    SmallVector<CallInst *, 4> ownMarkers; ///< The run's markers, which expand unchecked.
    SmallVector<CallInst *, 4> covCallSites; ///< The run's covered calls.
};
} // namespace

/// What the MLIR planner (`EcoCapHoistPlan`) recorded on one function, as string attributes:
/// "eco-cap-budget"="N" or "eco-cap-top", and "eco-cap-covered". `has` is false when the function
/// carries none of them.
struct CapFact {
    bool has = false;
    bool top = false;
    bool covered = false;
    uint64_t budget = 0;
};

/// Returns the capacity-hoisting facts recorded on `f`, or an error if the budget is not a decimal
/// number, `eco-cap-top` appears with a budget or `eco-cap-covered`, or the budget of a covered
/// function is 0 or missing.
static Expected<CapFact> readCapFact(const Function &f) {
    CapFact cf;
    const AttributeList al = f.getAttributes();
    if (al.hasFnAttr(caphoist::kAttrBudget)) {
        StringRef v = al.getFnAttr(caphoist::kAttrBudget).getValueAsString();
        if (v.getAsInteger(10, cf.budget))
            return createStringError(std::errc::invalid_argument,
                                     "capacity hoisting: malformed %s on '%s'",
                                     caphoist::kAttrBudget,
                                     f.getName().str().c_str());
        cf.has = true;
    }
    if (al.hasFnAttr(caphoist::kAttrTop)) {
        cf.top = true;
        cf.has = true;
    }
    if (al.hasFnAttr(caphoist::kAttrCovered)) {
        cf.covered = true;
        cf.has = true;
    }
    if (cf.top && (cf.covered || al.hasFnAttr(caphoist::kAttrBudget)))
        return createStringError(std::errc::invalid_argument,
                                 "capacity hoisting: '%s' is both eco-cap-top "
                                 "and budgeted/covered",
                                 f.getName().str().c_str());
    if (cf.covered && cf.budget == 0)
        return createStringError(std::errc::invalid_argument,
                                 "capacity hoisting: covered '%s' has budget 0",
                                 f.getName().str().c_str());
    return cf;
}

/// Returns the string value of `m`'s module flag `key`, or nothing if the flag
/// is absent or not a string.
static std::optional<std::string> moduleFlagString(const Module &m,
                                                   StringRef key) {
    if (auto *md = dyn_cast_or_null<MDString>(m.getModuleFlag(key)))
        return md->getString().str();
    return std::nullopt;
}

/// Returns the value of `m`'s capacity-hoisting plan flag, or nothing if the MLIR planner set none.
static std::optional<std::string> capPlanFlag(const Module &m) {
    return moduleFlagString(m, caphoist::kPlanFlag);
}

/// Removes the module flag `key` from `m`, if present. The flags that this backend reads must not
/// reach the object.
static void stripModuleFlag(Module &m, StringRef key) {
    NamedMDNode *flags = m.getModuleFlagsMetadata();
    if (!flags || !m.getModuleFlag(key))
        return;
    SmallVector<MDNode *, 8> keep;
    for (MDNode *op : flags->operands()) {
        auto *k = op->getNumOperands() >= 2
                      ? dyn_cast<MDString>(op->getOperand(1))
                      : nullptr;
        if (!k || k->getString() != key)
            keep.push_back(op);
    }
    flags->clearOperands();
    for (MDNode *op : keep)
        flags->addOperand(op);
}

static void stripReachabilityStamp(Module &m) {
    stripModuleFlag(m, "eco-reach");
}

/// Removes the capacity-hoisting attributes from every function of `m`, and the plan flag. Called
/// once `expandInlineAllocs` has used the decisions. Left on, the attributes would change the
/// numbering of attribute groups in text dumps.
static void stripCapPlan(Module &m) {
    for (Function &f : m) {
        f.removeFnAttr(caphoist::kAttrBudget);
        f.removeFnAttr(caphoist::kAttrTop);
        f.removeFnAttr(caphoist::kAttrCovered);
    }
    stripModuleFlag(m, caphoist::kPlanFlag);
}

/// Returns an error naming the first declaration in `m` whose gc-leaf attribute disagrees with
/// `markers::expansionCalleeLeaf`, the marker table's answer for functions that marker expansion
/// calls.
///
/// A declaration that the table does not list is not checked, and neither is an attribute on a call
/// site. `veq` is the plan's assumption about `Elm_Kernel_Utils_equal`; when it is empty, that
/// function is not checked.
static Error checkMarkerDecls(const Module &m, std::optional<bool> veq) {
    for (const Function &f : m) {
        if (!f.isDeclaration())
            continue;
        StringRef n = f.getName();
        if (!veq && n == "Elm_Kernel_Utils_equal")
            continue;
        const int expect = markers::expansionCalleeLeaf(n, veq.value_or(false));
        if (expect < 0)
            continue;
        if ((int)f.hasFnAttribute("gc-leaf-function") != expect)
            return createStringError(
                std::errc::invalid_argument,
                "marker table disagrees with the expansion: declaration '%s' "
                "is %sgc-leaf",
                n.str().c_str(), expect ? "not " : "");
    }
    return Error::success();
}

/// Finishes GC-free stamping for a module that `EcoGcFreePropagation` stamped in MLIR: checks the
/// declarations that marker expansion calls, optionally checks the stamps against the analysis on
/// LLVM IR, reports, and removes the plan flag. `m` must carry a GC-free plan flag that parses.
///
/// Returns an error if a declaration disagrees with the marker table, or if the check of the stamps
/// finds a stamped function that can reach a collection. That check runs when
/// `gcFreeValidateEnabled` is true and `partition` is false.
static Error finishGcFreePlan(Module &m, bool partition) {
    auto gcPlan = gcfree::parseStamp(*moduleFlagString(m, gcfree::kPlanFlag));
    if (auto err = checkMarkerDecls(m, gcPlan->valueEqLeaf))
        return err;

    SmallVector<Function *, 64> stamped;
    unsigned numDefined = 0;
    for (Function &f : m) {
        if (f.isDeclaration())
            continue;
        ++numDefined;
        if (f.hasFnAttribute("gc-leaf-function"))
            stamped.push_back(&f);
    }

    // In a partition the analysis would take the stamp on a declaration of another partition's
    // function as given and leave the calls to it unchecked, so only a whole module is checked.
    if (gcFreeValidateEnabled() && !partition) {
        DenseSet<const Function *> twin;
        propagateGcFreeLeafAttrs(m, GcFreeMode::Census, &twin);
        DenseSet<const Function *> mlir(stamped.begin(), stamped.end());
        unsigned mlirOnly = 0, llvmOnly = 0;
        for (const Function *f : stamped)
            if (!twin.count(f) && ++mlirOnly <= 20)
                errs() << "[gcfree-validate] MLIR-only (UNSOUND) '"
                       << f->getName() << "'\n";
        for (const Function *f : twin)
            if (!mlir.count(f) && ++llvmOnly <= 20)
                errs() << "[gcfree-validate] LLVM-only '" << f->getName()
                       << "'\n";
        errs() << "[gcfree-validate] mlir=" << stamped.size()
               << " llvm=" << twin.size() << " mlir_only=" << mlirOnly
               << " llvm_only=" << llvmOnly << "\n";
        if (mlirOnly)
            return createStringError(
                std::errc::invalid_argument,
                "gc-free validate: %u MLIR-stamped functions can reach a GC",
                mlirOnly);
    }

    if (const char *dump = ::getenv("ECO_GCFREE_LEAF_DUMP")) {
        std::ofstream out(partitionDumpPath(dump));
        for (Function *f : stamped)
            out << f->getName().str() << "\n";
    }
    if (envNamed("ECO_GCFREE_LEAF"))
        errs() << "[gcfree] " << stamped.size() << "/" << numDefined
               << " functions GC-free (mode=stamp, source=mlir)\n";
    if (envNamed("ECO_CAP_GCLEAF_REPORT")) {
        unsigned capTotal = 0, capLeaf = 0;
        for (Function &f : m) {
            if (f.isDeclaration() || !f.getName().ends_with("$cap"))
                continue;
            ++capTotal;
            if (f.hasFnAttribute("gc-leaf-function"))
                ++capLeaf;
        }
        errs() << "[cap-gcleaf] calleeGcLeaf{stamped=" << capLeaf
               << " capClones=" << capTotal
               << "} (population = all $cap clones; see EcoBackend note)\n";
    }
    stripModuleFlag(m, gcfree::kPlanFlag);
    return Error::success();
}

/// Returns whether `ECO_CAPHOIST_VALIDATE` is set to a non-empty value other than "0". The variable
/// is read once per process.
static bool capHoistValidateEnabled() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_CAPHOIST_VALIDATE");
        return e && *e && !(e[0] == '0' && e[1] == '\0');
    }();
    return on;
}

/// Decides capacity-check hoisting for `m` and, when `mode` is `On`, applies it: inserts an ensure
/// before each run and fills `*decisions` with the markers that `expandInlineAllocs` may expand
/// unchecked. `Census` only reports. `decisions` must not be null when `mode` is `On`. `allowTls`
/// is as for `expandInlineAllocs`.
///
/// When `m` carries the MLIR planner's flag, the facts recorded on each function are used, and
/// those of covered functions and of functions with budget 0 are verified here. Otherwise the
/// decision is computed here with `caphoist::solve`. That needs the whole program, so it is an
/// error to apply a computed decision when `partition` is set. `closedWorld` must match the value
/// the plan was computed with. `ECO_CAPHOIST_VALIDATE` also compares the plan of a whole module
/// with the computed result.
///
/// Returns an error for a malformed or mismatched plan, facts without a plan, a generated definition that is already
/// gc-leaf when a decision computed here is to be applied, with a plan a declaration that disagrees with the marker
/// table (`checkMarkerDecls`) or a gc-leaf declaration without facts whose name is not trusted, facts that fail the
/// verification or the comparison, or a covered function used where no ensure stands for it. Some other internal
/// checks stop the process with a fatal error.
static Error applyCapacityHoisting(Module &m, CapHoistMode mode,
                                   CapHoistDecisions *decisions,
                                   bool allowTls, bool closedWorld,
                                   bool partition) {
    Function *markerFn = m.getFunction("__eco_alloc_inline");
    TargetLibraryInfoImpl TLII(m.getTargetTriple());
    TargetLibraryInfo TLI(TLII);
    const uint64_t K = capHoistMaxBytes();
    // With `ECO_CAPHOIST_FULL_DUMP` set, the time of each phase and a line for every function are
    // written.
    const char *spikeDump = ::getenv("ECO_CAPHOIST_FULL_DUMP");
    auto spikeT0 = std::chrono::steady_clock::now();
    auto spikeT = [&]() {
        auto now = std::chrono::steady_clock::now();
        double s = std::chrono::duration<double>(now - spikeT0).count();
        spikeT0 = now;
        return s;
    };
    double tA = 0, tBC = 0, tD = 0;
    unsigned spikeBrkBudget0 = 0;
    std::map<std::string, unsigned> spikeBrkByCallee;

    // Read the facts and the plan.
    DenseMap<const Function *, CapFact> facts;
    for (Function &f : m) {
        auto cf = readCapFact(f);
        if (!cf)
            return cf.takeError();
        if (cf->has)
            facts[&f] = *cf;
    }
    std::optional<caphoist::PlanStamp> plan;
    if (auto flag = capPlanFlag(m)) {
        plan = caphoist::parsePlanStamp(*flag);
        if (!plan)
            return createStringError(std::errc::invalid_argument,
                                     "capacity hoisting: malformed plan stamp "
                                     "'%s'", flag->c_str());
        if (plan->K != K || plan->m2 != capHoistFoldOwnMarkers() ||
            plan->closedWorld != closedWorld || mode != CapHoistMode::On)
            return createStringError(
                std::errc::invalid_argument,
                "capacity hoisting: plan stamp mismatch (stamp '%s'; backend "
                "K=%u m2=%d cw=%d mode=%s)",
                flag->c_str(), (unsigned)K, (int)capHoistFoldOwnMarkers(),
                (int)closedWorld, mode == CapHoistMode::On ? "on" : "census");
    } else if (!facts.empty()) {
        return createStringError(std::errc::invalid_argument,
                                 "capacity hoisting: eco-cap attributes "
                                 "without a plan stamp (e.g. on '%s')",
                                 facts.begin()->first->getName().str().c_str());
    }
    const bool planGiven = plan.has_value();
    // The computed decision needs the whole program, so a partition must carry the MLIR plan.
    if (partition && !planGiven && mode == CapHoistMode::On)
        return createStringError(
            std::errc::invalid_argument,
            "capacity hoisting: an EcoSplit partition without a plan stamp");
    // The comparison needs the whole program too: in a partition the callees of other partitions
    // are declarations.
    const bool validate = planGiven && capHoistValidateEnabled() && !partition;
    auto hasFacts = [&](const Function *f) {
        return planGiven && f && facts.count(f);
    };

    if (!planGiven && mode == CapHoistMode::On) {
        // The scan below tests a generated callee before gc-leaf, but the search for runs takes
        // gc-leaf to mean transparent, which is sound only while no generated definition carries
        // it. A census changes nothing, so it accepts such a module.
        for (Function &f : m)
            if (!f.isDeclaration() && f.hasFnAttribute("gc-leaf-function") &&
                !markers::isTrustedLeafDecl(f.getName()))
                return createStringError(
                    std::errc::invalid_argument,
                    "capacity hoisting: compute mode on a module whose "
                    "definition '%s' is already gc-leaf",
                    f.getName().str().c_str());
    } else if (planGiven) {
        // A gc-leaf declaration without facts must be a runtime or kernel function. A generated
        // callee whose facts were lost would be read as a transparent leaf.
        for (Function &f : m)
            if (f.isDeclaration() && !facts.count(&f) &&
                f.hasFnAttribute("gc-leaf-function") &&
                !markers::isTrustedLeafDecl(f.getName()))
                return createStringError(
                    std::errc::invalid_argument,
                    "capacity hoisting: untrusted gc-leaf declaration '%s' "
                    "without eco-cap facts",
                    f.getName().str().c_str());
        // The marker table must agree with what the expansions emitted.
        if (auto err = checkMarkerDecls(m, plan->valueEqLeaf))
            return err;
    }

    // The scan of each function. `r1` selects the order of the tests when there is a plan: a callee
    // with facts is a callee edge, whose contribution comes from the facts. It is tested before
    // `callsGCLeafFunction`, so a covered callee that is also gc-leaf is never skipped as
    // transparent.
    SmallVector<Function *, 256> defined;
    for (Function &f : m)
        if (!f.isDeclaration())
            defined.push_back(&f);
    auto runPhaseA = [&](DenseMap<Function *, CapHoistInfo> &info, bool r1) {
        for (Function *fp : defined)
            info.try_emplace(fp); // all entries first, so none moves during the scan
        for (Function *fp : defined) {
            Function &f = *fp;
            CapHoistInfo &fi = info.find(&f)->second;
            fi.addrTaken = f.hasAddressTaken();
            fi.nonLocal = !f.hasLocalLinkage();
            // A function that is not eligible may still start runs. Its own checks just cannot move
            // into callers, because some of them cannot be seen.
            fi.eligible = !f.isInterposable() && !fi.addrTaken && !fi.nonLocal;
            if (f.isInterposable()) {
                fi.top = true;
                fi.reason = TopReason::Other;
            }

            SmallPtrSet<BasicBlock *, 16> inCycle;
            computeBlockCycles(f, inCycle);

            for (BasicBlock &bb : f) {
                const bool blockInCycle = inCycle.count(&bb) != 0;
                for (Instruction &i : bb) {
                    if (isa<LandingPadInst>(i)) { // not expected in generated code
                        fi.top = true;
                        fi.reason = TopReason::Other;
                        continue;
                    }
                    auto *cb = dyn_cast<CallBase>(&i);
                    if (!cb)
                        continue;
                    if (!isa<CallInst>(cb)) { // invoke or callbr, not expected
                        fi.top = true;
                        fi.reason = TopReason::Other;
                        continue;
                    }
                    Function *callee = cb->getCalledFunction();

                    // This test must come before `callsGCLeafFunction`: `__eco_alloc_inline` is
                    // declared gc-leaf, and its expansion is what holds the statepoint.
                    if (markerFn && callee == markerFn) {
                        auto *szC = dyn_cast<ConstantInt>(cb->getArgOperand(0));
                        uint64_t sz = szC ? szC->getZExtValue() : 0;
                        if (!szC || sz == 0 || (sz & 7) != 0 || sz > 4096)
                            report_fatal_error(
                                "applyCapacityHoisting: __eco_alloc_inline "
                                "size must be a constant, 8-aligned, in "
                                "(0, 4096]");
                        if (blockInCycle) {
                            fi.top = true;
                            if (fi.reason == TopReason::None)
                                fi.reason = TopReason::Loop;
                        } else {
                            fi.ownBytes += sz;
                            fi.markers.push_back(cast<CallInst>(cb));
                        }
                        continue;
                    }
                    if (isHeadroomBreaker(callee)) {
                        fi.top = true;
                        if (fi.reason == TopReason::None)
                            fi.reason = TopReason::Other;
                        continue;
                    }
                    if (r1 && callee && facts.count(callee)) {
                        fi.callees.push_back({callee, blockInCycle});
                        if (callee == &f)
                            fi.selfEdge = true;
                        continue;
                    }
                    // Without a plan, a generated callee defined here is an edge whether or not it
                    // is stamped gc-leaf.
                    if (!r1 && callee && !callee->isDeclaration() &&
                        !callee->isInterposable() &&
                        !markers::isTrustedLeafDecl(callee->getName())) {
                        fi.callees.push_back({callee, blockInCycle});
                        if (callee == &f)
                            fi.selfEdge = true;
                        continue;
                    }
                    if (leafForAnalysis(cb, TLI))
                        continue; // transparent
                    if (callee && !callee->isDeclaration() &&
                        !callee->isInterposable()) {
                        fi.callees.push_back({callee, blockInCycle});
                        if (callee == &f)
                            fi.selfEdge = true;
                        continue;
                    }
                    fi.top = true; // indirect, or non-leaf declaration
                    if (fi.reason == TopReason::None)
                        fi.reason = TopReason::Other;
                }
            }
        }
    };

    // Turns the result of the scan into budgets with the solver that the MLIR planner shares.
    auto solveInfo = [&](DenseMap<Function *, CapHoistInfo> &info) {
        DenseMap<const Function *, uint32_t> idx;
        for (uint32_t k = 0; k < defined.size(); ++k)
            idx[defined[k]] = k;
        std::vector<caphoist::Node> nodes(defined.size());
        for (uint32_t k = 0; k < defined.size(); ++k) {
            const CapHoistInfo &fi = info.find(defined[k])->second;
            caphoist::Node &nd = nodes[k];
            nd.ownBytes = fi.ownBytes;
            nd.top = fi.top;
            nd.reason = (caphoist::Reason)fi.reason;
            nd.eligible = fi.eligible;
            nd.selfEdge = fi.selfEdge;
            for (const auto &e : fi.callees)
                nd.callees.push_back({idx.find(e.first)->second, e.second});
        }
        caphoist::solve(nodes, K);
        for (uint32_t k = 0; k < defined.size(); ++k) {
            CapHoistInfo &fi = info.find(defined[k])->second;
            fi.top = nodes[k].top;
            fi.reason = (TopReason)nodes[k].reason;
            fi.budget = nodes[k].budget;
        }
    };

    DenseMap<Function *, CapHoistInfo> info;
    DenseSet<Function *> covered;
    SmallVector<Function *, 64> coverableFns;
    unsigned exclAddr = 0, exclLinkage = 0, exclLoop = 0, exclCycle = 0,
             exclBudget = 0, exclOther = 0;

    if (validate) {
        // Compute the decision on the same module, ignoring the plan. Every definition must agree
        // with its facts.
        DenseMap<Function *, CapHoistInfo> vinfo;
        runPhaseA(vinfo, /*r1=*/false);
        solveInfo(vinfo);
        unsigned diffs = 0, compared = 0, unplanned = 0;
        for (Function *fp : defined) {
            const CapHoistInfo &vi = vinfo.find(fp)->second;
            const bool vcov = !vi.top && vi.budget > 0 && vi.eligible;
            auto it = facts.find(fp);
            if (it == facts.end()) {
                // A function that the backend itself added after planning. It is made top below, so
                // there is nothing to compare.
                ++unplanned;
                continue;
            }
            const CapFact &pf = it->second;
            ++compared;
            if (pf.has && pf.top == vi.top && pf.covered == vcov &&
                (vi.top || pf.budget == vi.budget))
                continue;
            if (++diffs <= 20)
                errs() << "[caphoist-validate] diff '" << fp->getName()
                       << "': plan " << (pf.top ? "top" : "budget=" + std::to_string(pf.budget))
                       << (pf.covered ? " covered" : "") << " vs compute "
                       << (vi.top ? "top" : "budget=" + std::to_string(vi.budget))
                       << (vcov ? " covered" : "") << "\n";
        }
        errs() << "[caphoist-validate] compared=" << compared
               << " diffs=" << diffs << " unplanned=" << unplanned << "\n";
        if (diffs)
            return createStringError(std::errc::invalid_argument,
                                     "capacity hoisting validate: %u "
                                     "plan/compute differences", diffs);
    }

    if (!planGiven) {
        runPhaseA(info, /*r1=*/false);
        if (spikeDump)
            tA = spikeT();
        solveInfo(info);
    } else {
        // Verify the facts against the scan.
        runPhaseA(info, /*r1=*/true);
        if (spikeDump)
            tA = spikeT();
        constexpr uint64_t TOP = ~uint64_t(0);
        auto contrib = [&](const Function *g) -> uint64_t {
            auto it = facts.find(g);
            if (it == facts.end())
                return TOP;
            const CapFact &gf = it->second;
            if (gf.covered)
                return gf.budget;
            if (!gf.top && gf.budget == 0)
                return 0;
            return TOP;
        };
        for (Function *fp : defined) {
            auto it = facts.find(fp);
            if (it == facts.end())
                continue; // added after planning: made top below
            const CapFact &pf = it->second;
            if (pf.top)
                continue;
            const CapHoistInfo &li = info.find(fp)->second;
            auto fail = [&](const char *rule) {
                return createStringError(
                    std::errc::invalid_argument,
                    "capacity hoisting: plan verification failed for %s "
                    "function '%s': %s",
                    pf.covered ? "covered" : "budget-0",
                    fp->getName().str().c_str(), rule);
            };
            if (!pf.covered && pf.budget > 0)
                continue; // finite but not covered: no caller reserves space for it
            if (li.top)
                return fail("non-transparent call, breaker or in-loop marker");
            uint64_t sum = li.ownBytes;
            for (const auto &e : li.callees) {
                const uint64_t c = contrib(e.first);
                if (c == TOP)
                    return fail("calls a callee whose contribution is "
                                "unbounded");
                if (e.second && c > 0)
                    return fail("calls a budgeted callee in a loop");
                sum += c;
            }
            if (pf.covered) {
                if (sum > pf.budget || (validate && sum != pf.budget))
                    return fail("own bytes plus callee budgets exceed (or, "
                                "under validate, differ from) its budget");
                // An import copy is exempt from this linkage test, because making the copy changed
                // its linkage.
                if (!fp->hasLocalLinkage() &&
                    !fp->hasAvailableExternallyLinkage())
                    return fail("covered function without local linkage");
            } else if (sum != 0) {
                return fail("allocates or calls an allocating callee");
            }
        }
        // Install the facts.
        for (Function *fp : defined) {
            CapHoistInfo &fi = info.find(fp)->second;
            auto it = facts.find(fp);
            if (it == facts.end()) {
                fi.top = true; // so it is neither covered nor taken to allocate nothing
                if (fi.reason == TopReason::None)
                    fi.reason = TopReason::Other;
                continue;
            }
            fi.top = it->second.top;
            fi.budget = it->second.top ? 0 : it->second.budget;
            fi.eligible = it->second.covered;
        }
    }
    if (spikeDump)
        tBC = spikeT();

    // Collect the covered functions, and count why the others are not.
    for (Function *fp : defined) {
        const CapHoistInfo &fi = info.find(fp)->second;
        if (fi.top) {
            switch (fi.reason) {
            case TopReason::Loop:   ++exclLoop;   break;
            case TopReason::Cycle:  ++exclCycle;  break;
            case TopReason::Budget: ++exclBudget; break;
            default:                ++exclOther;  break;
            }
            continue;
        }
        if (fi.budget == 0)
            continue; // it allocates nothing
        const bool isCov = planGiven ? facts.find(fp)->second.covered
                                     : fi.eligible;
        if (!isCov) {
            // A finite budget, but callers that cannot be made to reserve it.
            if (fi.addrTaken)
                ++exclAddr;
            else if (fi.nonLocal)
                ++exclLinkage;
            continue;
        }
        covered.insert(fp);
        coverableFns.push_back(fp);
    }
    // What a callee contributes. With a plan the answers come from the facts, so they are also
    // there for a declaration, such as a covered callee that another partition owns.
    auto calleeCovered = [&](Function *c) {
        if (!c)
            return false;
        if (planGiven) {
            auto it = facts.find(c);
            return it != facts.end() && it->second.covered;
        }
        return covered.count(c) != 0;
    };
    auto calleeBudget = [&](Function *c) -> uint64_t {
        if (planGiven)
            return facts.find(c)->second.budget;
        return info.find(c)->second.budget;
    };
    if (spikeDump) {
        std::ofstream out(partitionDumpPath(spikeDump));
        auto reasonStr = [](TopReason r) {
            switch (r) {
            case TopReason::None:   return "none";
            case TopReason::Loop:   return "loop";
            case TopReason::Cycle:  return "cycle";
            case TopReason::Budget: return "budget";
            default:                return "other";
            }
        };
        for (Function *fp : defined) {
            const CapHoistInfo &fi = info.find(fp)->second;
            out << fp->getName().str() << ";" << (fi.top ? 1 : 0) << ";"
                << reasonStr(fi.reason) << ";" << fi.budget << ";"
                << fi.ownBytes << ";" << (fi.eligible ? 1 : 0) << ";"
                << (fi.addrTaken ? 1 : 0) << ";" << (fi.nonLocal ? 0 : 1)
                << ";" << (covered.count(fp) ? 1 : 0) << "\n";
        }
    }

    // Find the runs and record them, without emitting. A covered function is not scanned, because
    // its callers reserve its space.
    const bool foldOwn = capHoistFoldOwnMarkers();
    unsigned sites = 0, runsTotal = 0, runsSingleton = 0, runsMulti = 0,
             foldedMarkers = 0;
    SmallVector<CapHoistRun, 64> runs;
    for (Function *fp : defined) {
        if (covered.count(fp))
            continue;
        for (BasicBlock &bb : *fp) {
            CapHoistRun run;
            auto flushRun = [&]() {
                if (run.elems > 0) {
                    // A run with a covered call must be emitted, because the callee's unchecked
                    // bumps depend on it. A run of only own markers is worth a check from two up.
                    if (run.covCalls >= 1 || run.elems >= 2) {
                        ++runsTotal;
                        if (run.elems == 1)
                            ++runsSingleton;
                        else
                            ++runsMulti;
                        foldedMarkers += run.ownMarkers.size();
                        runs.push_back(run);
                    }
                }
                run = CapHoistRun();
            };
            auto addElem = [&](Instruction *i, uint64_t b) {
                if (run.bytes + b > K)
                    flushRun(); // start a new run rather than exceed K
                if (run.elems == 0)
                    run.head = i;
                run.tail = i;
                run.bytes += b;
                ++run.elems;
            };
            for (Instruction &i : bb) {
                auto *cb = dyn_cast<CallBase>(&i);
                if (!cb)
                    continue;
                Function *callee = cb->getCalledFunction();
                if (markerFn && callee == markerFn) {
                    auto *szC = dyn_cast<ConstantInt>(cb->getArgOperand(0));
                    const uint64_t c = szC ? szC->getZExtValue() : 0;
                    // An own marker above K, or any when folding is off, keeps its own check, whose
                    // slow edge can collect, so it ends the run.
                    if (!foldOwn || !szC || c > K) {
                        flushRun();
                        continue;
                    }
                    addElem(&i, c);
                    run.ownMarkers.push_back(cast<CallInst>(cb));
                    continue;
                }
                if (isHeadroomBreaker(callee)) {
                    flushRun();
                    continue;
                }
                if (callee && calleeCovered(callee)) {
                    addElem(&i, calleeBudget(callee));
                    ++run.covCalls;
                    run.covCallSites.push_back(cast<CallInst>(cb));
                    ++sites;
                    if (auto it = info.find(callee); it != info.end())
                        ++it->second.numSites;
                    continue;
                }
                // A generated callee with facts that is not covered ends the run even if it is
                // gc-leaf, as one without a stamp does when the decision is computed here.
                if (hasFacts(callee)) {
                    flushRun();
                    continue;
                }
                if (leafForAnalysis(cb, TLI))
                    continue; // transparent
                if (spikeDump && callee && !callee->isDeclaration()) {
                    auto it = info.find(callee);
                    if (it != info.end() && !it->second.top &&
                        it->second.budget == 0) {
                        ++spikeBrkBudget0;
                        ++spikeBrkByCallee[callee->getName().str()];
                    }
                }
                flushRun();   // the call may collect
            }
            flushRun();
        }
    }
    if (spikeDump) {
        tD = spikeT();
        std::ofstream out(partitionDumpPath(std::string(spikeDump) + ".breakers"));
        for (auto &kv : spikeBrkByCallee)
            out << kv.first << ";" << kv.second << "\n";
    }

    // Verify the runs and emit their ensures. A budget that is too small corrupts the heap, because
    // allocations pass the limit, and the checks of GC-free stamps do not see it: a function
    // covered by mistake need not be stamped. So the calls in each run, the uses of covered
    // functions and the calls inside them are checked again here. The byte counts are not.
    unsigned emittedEnsures = 0;
    if (mode == CapHoistMode::On) {
        // Walk each run again over its block, which is not split yet, and test each call for
        // itself. This finds a call inside a run that may collect, or that is gc-leaf and still
        // uses headroom.
        for (const CapHoistRun &run : runs) {
            DenseSet<const CallInst *> owns(run.ownMarkers.begin(),
                                            run.ownMarkers.end());
            DenseSet<const CallInst *> covs(run.covCallSites.begin(),
                                            run.covCallSites.end());
            bool sawTail = false;
            for (Instruction *i = run.head; i; i = i->getNextNode()) {
                if (auto *cb = dyn_cast<CallBase>(i)) {
                    Function *callee = cb->getCalledFunction();
                    auto *ci = dyn_cast<CallInst>(cb);
                    const bool ok =
                        (markerFn && callee == markerFn && ci && owns.count(ci)) ||
                        (callee && calleeCovered(callee) && ci && covs.count(ci)) ||
                        (!isHeadroomBreaker(callee) && !hasFacts(callee) &&
                         leafForAnalysis(cb, TLI));
                    if (!ok)
                        report_fatal_error(
                            "applyCapacityHoisting: run in '" +
                            Twine(run.head->getFunction()->getName()) +
                            "' contains a call that voids its guarantee");
                }
                if (i == run.tail) {
                    sawTail = true;
                    break;
                }
            }
            // The head and the tail share a block, so a walk that misses the tail means a wrong
            // record.
            if (!sawTail)
                report_fatal_error("applyCapacityHoisting: run head/tail are "
                                   "not in the same block");
        }

        LLVMContext &ctx = m.getContext();
        Type *i64Ty = Type::getInt64Ty(ctx);
        Type *i8Ty = Type::getInt8Ty(ctx);
        PointerType *as0 = PointerType::get(ctx, 0);
        PointerType *as1 = PointerType::get(ctx, 1);

        // The same declaration and attributes as in `expandInlineAllocs`; whichever runs first adds
        // it. `emitBumpStateAddr` calls it when there is no TLS variable.
        FunctionCallee bumpStateCallee = m.getOrInsertFunction(
            "eco_bump_state", FunctionType::get(as0, {}, /*isVarArg=*/false));
        if (auto *bs = dyn_cast<Function>(bumpStateCallee.getCallee())) {
            bs->setDoesNotAccessMemory();
            bs->setDoesNotThrow();
            bs->setWillReturn();
            bs->setSpeculatable();
            bs->addFnAttr("gc-leaf-function");
        }
        GlobalVariable *bumpStateTls =
            (allowTls && bumpStateInlineEnabled()) ? getOrCreateBumpStateTls(m)
                                                   : nullptr;

        // Not gc-leaf: this call is the one statepoint of a run. It must also stay opaque to
        // LLVM, so that no load of the bump state is forwarded across it, because it can move both
        // the pointer and the limit.
        FunctionCallee ensureCallee = m.getOrInsertFunction(
            "eco_ensure_nursery_slow",
            FunctionType::get(Type::getVoidTy(ctx), {i64Ty},
                              /*isVarArg=*/false));
        if (auto *ef = dyn_cast<Function>(ensureCallee.getCallee()))
            ef->setDoesNotThrow();

        MDBuilder mdb(ctx);
        // As for an inline allocation, the slow edge is taken only when a collection is due or the
        // space has run out.
        MDNode *unlikely =
            mdb.createBranchWeights(/*miss=*/1, /*cont=*/1u << 20);

        for (const CapHoistRun &run : runs) {
            IRBuilder<> b(run.head);
            Value *state = emitBumpStateAddr(b, bumpStateTls, bumpStateCallee);
            Value *top = b.CreateAlignedLoad(as1, state, Align(8), "eco.ens.top");
            Value *endp =
                b.CreateGEP(i8Ty, state, {b.getInt64(8)}, "eco.ens.endp");
            Value *end = b.CreateAlignedLoad(as1, endp, Align(8), "eco.ens.end");
            // Not `inbounds`, as in `expandInlineAllocs`: the address may pass the end of the
            // extent before the compare rejects it.
            Value *need = b.CreateGEP(i8Ty, top,
                                      {b.getInt64((int64_t)run.bytes)},
                                      "eco.ens.need");
            Value *miss = b.CreateICmpUGT(need, end, "eco.ens.miss");

            // There is no else block, because the fast edge does nothing. The run's elements move
            // to the block that both edges reach.
            Instruction *thenTerm = SplitBlockAndInsertIfThen(
                miss, run.head, /*Unreachable=*/false, unlikely);
            IRBuilder<> tb(thenTerm);
            tb.CreateCall(ensureCallee,
                          {ConstantInt::get(i64Ty, run.bytes)});
            ++emittedEnsures;

            for (CallInst *mk : run.ownMarkers)
                decisions->uncheckedMarkers.insert(mk);
        }

        decisions->coveredFns.insert(covered.begin(), covered.end());

        // Every use of a covered function must be a direct call from another covered function,
        // whose own guarantee includes it, or a member of an emitted run.
        DenseSet<const CallInst *> runMembers;
        for (const CapHoistRun &run : runs)
            runMembers.insert(run.covCallSites.begin(), run.covCallSites.end());
        // With a plan, covered declarations are checked too. Such a callee is defined in another
        // partition, and only this partition sees the calls made here.
        SmallVector<Function *, 64> coveredUsersToCheck(covered.begin(),
                                                        covered.end());
        if (planGiven)
            for (Function &f : m)
                if (f.isDeclaration() && calleeCovered(&f))
                    coveredUsersToCheck.push_back(&f);
        for (Function *f : coveredUsersToCheck) {
            for (User *u : f->users()) {
                auto *ci = dyn_cast<CallInst>(u);
                if (!ci || ci->getCalledFunction() != f ||
                    (!covered.count(ci->getFunction()) && !runMembers.count(ci)))
                    return createStringError(
                        std::errc::invalid_argument,
                        "applyCapacityHoisting: unguaranteed use of covered "
                        "function '%s'", f->getName().str().c_str());
            }
        }

        // No covered function may hold a call that may collect or that uses headroom outside its
        // budget. A callee is acceptable when it is covered, since its budget is part of this
        // one's, or has budget 0.
        for (Function *f : covered) {
            for (BasicBlock &bb : *f) {
                for (Instruction &i : bb) {
                    auto *cb = dyn_cast<CallBase>(&i);
                    if (!cb)
                        continue;
                    Function *callee = cb->getCalledFunction();
                    if (markerFn && callee == markerFn)
                        continue;
                    if (isHeadroomBreaker(callee))
                        report_fatal_error(
                            "applyCapacityHoisting: covered function '" +
                            Twine(f->getName()) +
                            "' calls a headroom-breaking leaf");
                    if (hasFacts(callee)) {
                        const CapFact &cf = facts.find(callee)->second;
                        if (cf.covered || (!cf.top && cf.budget == 0))
                            continue;
                        return createStringError(
                            std::errc::invalid_argument,
                            "applyCapacityHoisting: covered function '%s' "
                            "calls '%s', which is neither covered nor "
                            "budget-0", f->getName().str().c_str(),
                            callee->getName().str().c_str());
                    }
                    if (callee && !callee->isDeclaration()) {
                        auto it = info.find(callee);
                        const bool gcFree = it != info.end() &&
                                            !it->second.top &&
                                            it->second.budget == 0;
                        if (covered.count(callee) || gcFree)
                            continue;
                    }
                    if (leafForAnalysis(cb, TLI))
                        continue;
                    report_fatal_error(
                        "applyCapacityHoisting: covered function '" +
                        Twine(f->getName()) +
                        "' retains a statepoint-capable call");
                }
            }
        }

        // The markers of a covered function are its caller's to reserve, never those of a run
        // inside it.
        for (CallInst *mk : decisions->uncheckedMarkers)
            if (covered.count(mk->getFunction()))
                report_fatal_error("applyCapacityHoisting: covered function "
                                   "also holds run-emitted markers");
    }

    if (spikeDump) {
        double tD2 = spikeT();
        llvm::errs() << "[caphoist-spike] tA=" << tA << " tBC=" << tBC
                     << " tD=" << tD << " tD2=" << tD2
                     << " brk_budget0=" << spikeBrkBudget0 << "\n";
    }
    // The report. It counts apart the covered functions whose one allocation is a constructor value
    // of 16 bytes: those with one 16-byte marker into which a constant header with `Tag_Custom` is
    // stored. The size alone does not tell, because other objects have it too.
    unsigned nullaryFns = 0, nullarySites = 0;
    for (Function *fp : coverableFns) {
        const CapHoistInfo &fi = info.find(fp)->second;
        if (fi.markers.size() != 1 || fi.ownBytes != 16 ||
            fi.budget != fi.ownBytes)
            continue;
        CallInst *mk = fi.markers[0];
        bool isCustom = false;
        for (User *u : mk->users())
            if (auto *st = dyn_cast<StoreInst>(u))
                if (st->getPointerOperand() == mk)
                    if (auto *hv = dyn_cast<ConstantInt>(st->getValueOperand()))
                        isCustom = (hv->getZExtValue() & 0x1F) == 7; // Tag_Custom
        if (isCustom) {
            ++nullaryFns;
            nullarySites += fi.numSites;
        }
    }

    std::vector<uint64_t> budgets;
    budgets.reserve(coverableFns.size());
    for (Function *fp : coverableFns)
        budgets.push_back(info.find(fp)->second.budget);
    std::sort(budgets.begin(), budgets.end());
    auto pct = [&](double p) -> uint64_t {
        if (budgets.empty())
            return 0;
        size_t idx = (size_t)(p * (double)(budgets.size() - 1));
        return budgets[idx];
    };

    if (const char *dump = ::getenv("ECO_ALLOC_HOIST_DUMP")) {
        std::ofstream out(partitionDumpPath(dump));
        for (Function *fp : coverableFns) {
            const CapHoistInfo &fi = info.find(fp)->second;
            out << fp->getName().str() << ";" << fi.budget << ";"
                << fi.numSites << ";coverable\n";
        }
        // Functions with a finite nonzero budget that are not eligible.
        for (Function *fp : defined) {
            const CapHoistInfo &fi = info.find(fp)->second;
            if (fi.top || fi.budget == 0 || fi.eligible)
                continue;
            out << fp->getName().str() << ";" << fi.budget << ";0;"
                << (fi.addrTaken ? "excl_addrtaken" : "excl_linkage") << "\n";
        }
    }

    std::string line;
    raw_string_ostream os(line);
    unsigned importCopies = 0;
    for (Function *fp : defined)
        importCopies += fp->hasAvailableExternallyLinkage();
    os << "[caphoist";
    if (partition)
        os << " p" << tlPartitionIndex;
    os << "] coverable=" << coverableFns.size()
       << " defined=" << defined.size() - importCopies
       << " import_copies=" << importCopies << " sites=" << sites
       << " bytes_p50=" << pct(0.50) << " bytes_p90=" << pct(0.90)
       << " bytes_max=" << (budgets.empty() ? 0 : budgets.back())
       << " runs=" << runsTotal << " singleton=" << runsSingleton
       << " multi=" << runsMulti << " folded_markers=" << foldedMarkers
       << " excl_addrtaken=" << exclAddr << " excl_linkage=" << exclLinkage
       << " excl_loop=" << exclLoop << " excl_cycle=" << exclCycle
       << " excl_budget=" << exclBudget << " excl_other=" << exclOther
       << " nullary=" << nullaryFns << " nullary_sites=" << nullarySites
       << " K=" << K
       << " mode=" << (mode == CapHoistMode::On ? "on" : "census");
    if (mode == CapHoistMode::On)
        os << " emitted=" << emittedEnsures
           << " unchecked=" << decisions->uncheckedMarkers.size()
           << " m2=" << (foldOwn ? 1 : 0);
    os << "\n";
    // An ordinary build prints nothing, because hoisting is on by default.
    if (mode == CapHoistMode::Census || envNamed("ECO_ALLOC_HOIST"))
        llvm::errs() << os.str();
    return Error::success();
}

/// Inlines small bodies of `$cap` functions into their direct callers, in the whole module, before
/// RS4GC. A `$cap` function is the fast entry point of a closure. A call that RS4GC has turned into
/// a statepoint is not inlined, so a call to a `$cap` body that may collect must be inlined before
/// RS4GC.
///
/// A defined `$cap` function without `noinline` is marked `alwaysinline` when its instruction count
/// is at most the threshold, 64 unless `ECO_CAP_INLINE_MAX_INSTS` says otherwise (0 marks nothing).
/// When `ECO_CAP_INLINE_GCFREE_ONLY` is set or slot-cast barriers are off, `bodyIsGCCallFree` must
/// also hold. When `ECO_CAP_INLINE_LIST` names a file, being listed in it replaces both the size
/// test and the `bodyIsGCCallFree` test. The marked names are added to `*marked` when it is not
/// null. If anything was marked, LLVM's AlwaysInliner runs, and then `alwaysinline` is removed from
/// every `$cap` function. A marked function with local linkage and no other use, such as a
/// closure's reference to it, can be deleted.
///
/// A body that may collect can be inlined only because of the slot-cast barriers. Without them,
/// inlining folds `ptrtoint(inttoptr(x))` pairs where a value crosses a boxed slot, and a raw i64
/// copy of a GC pointer becomes live across a statepoint of the inlined body, which RS4GC cannot
/// relocate. The barriers are opaque calls that are removed only after RS4GC.
///
/// Only a call whose type matches the callee's is inlined. A call through another type is left
/// alone, because making it match would take casts that put a raw i64 across statepoints.
static void runCapInlinePrepass(Module &m,
                                std::set<std::string> *marked = nullptr) {
    unsigned maxInsts = 64;
    if (const char *e = ::getenv("ECO_CAP_INLINE_MAX_INSTS"))
        maxInsts = (unsigned)strtoul(e, nullptr, 10);

    // `ECO_CAP_INLINE_LIST` holds one symbol per line. It is a diagnostic, for finding which body's
    // inlining breaks a program.
    std::set<std::string> onlyList;
    bool useList = false;
    if (const char *lf = ::getenv("ECO_CAP_INLINE_LIST")) {
        useList = true;
        std::ifstream in(lf);
        std::string line;
        while (std::getline(in, line))
            if (!line.empty())
                onlyList.insert(line);
    }

    bool any = false;
    for (Function &f : m) {
        if (f.isDeclaration() || !f.getName().ends_with("$cap"))
            continue;
        if (f.hasFnAttribute(Attribute::NoInline))
            continue;
        // No `inlinehint`: the AlwaysInliner below does not read one.
        static const bool gcfreeOnly =
            (::getenv("ECO_CAP_INLINE_GCFREE_ONLY") != nullptr) ||
            !slotCastBarriersEnabled();
        if (useList ? onlyList.count(f.getName().str()) != 0
                    : (maxInsts && f.getInstructionCount() <= maxInsts &&
                       (!gcfreeOnly || bodyIsGCCallFree(f)))) {
            f.addFnAttr(Attribute::AlwaysInline);
            if (marked)
                marked->insert(f.getName().str());
            any = true;
            static const bool dbg =
                (::getenv("ECO_CAP_INLINE_DEBUG") != nullptr);
            if (dbg)
                llvm::errs() << "[cap-inline] " << f.getName() << " insts="
                             << f.getInstructionCount() << "\n";
        }
    }
    if (!any)
        return;

    PassBuilder PB;
    LoopAnalysisManager LAM;
    FunctionAnalysisManager FAM;
    CGSCCAnalysisManager CGAM;
    ModuleAnalysisManager MAM;
    PB.registerModuleAnalyses(MAM);
    PB.registerCGSCCAnalyses(CGAM);
    PB.registerFunctionAnalyses(FAM);
    PB.registerLoopAnalyses(LAM);
    PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);

    ModulePassManager MPM;
    MPM.addPass(AlwaysInlinerPass());
    MPM.run(m, MAM);

    // Remove the attribute, so that no pipeline after RS4GC is told to inline a `$cap` body that may
    // hold statepoints by then. A GC-free body holds none, so the cost-model inliner may still
    // inline it there.
    for (Function &f : m) {
        if (f.isDeclaration() || !f.getName().ends_with("$cap"))
            continue;
        f.removeFnAttr(Attribute::AlwaysInline);
    }
}

/// Inlines the call of each arm that `expandSatMarkers` recorded in `pp`, and then the calls that
/// this exposes at the arm. Adds to `pp.armsInlined` the number of arms inlined.
///
/// A callee is inlined under the rules of `runCapInlinePrepass`: it is defined in the module,
/// import copies included, is not `noinline`, has at most `ECO_CAP_INLINE_MAX_INSTS` (64)
/// instructions, is called with its own type, and cannot collect if `ECO_CAP_INLINE_GCFREE_ONLY` is
/// set or the slot-cast barriers are off. `ECO_CAP_INLINE_LIST` has no effect here. No attribute is
/// set, so nothing is left for the later pipelines. Must run before RS4GC, for the reason given
/// there.
static void inlineArmCalls(Module &m, ProfilePoints &pp) {
    (void)m;
    if (pp.armCalls.empty())
        return;
    unsigned maxInsts = 64;
    if (const char *e = ::getenv("ECO_CAP_INLINE_MAX_INSTS"))
        maxInsts = (unsigned)strtoul(e, nullptr, 10);
    const bool gcfreeOnly =
        (::getenv("ECO_CAP_INLINE_GCFREE_ONLY") != nullptr) || !slotCastBarriersEnabled();
    auto inlinable = [&](CallBase *cb) {
        Function *callee = cb ? cb->getCalledFunction() : nullptr;
        return callee && !callee->isDeclaration() && !callee->hasFnAttribute(Attribute::NoInline) &&
               maxInsts && callee->getInstructionCount() <= maxInsts &&
               (!gcfreeOnly || bodyIsGCCallFree(*callee));
    };
    for (WeakVH &h : pp.armCalls) {
        auto *cb = dyn_cast_or_null<CallBase>(static_cast<Value *>(h));
        if (!inlinable(cb))
            continue;
        InlineFunctionInfo ifi;
        if (!InlineFunction(*cb, ifi).isSuccess())
            continue;
        ++pp.armsInlined;
        // These can include the call of the entry's target.
        SmallVector<CallBase *, 8> exposed(ifi.InlinedCallSites.begin(), ifi.InlinedCallSites.end());
        for (CallBase *c : exposed)
            if (inlinable(c)) {
                InlineFunctionInfo inner;
                (void)InlineFunction(*c, inner);
            }
    }
}

/// Replaces calls to functions without arguments, whose single block returns an integer or
/// floating-point constant with no side effects, by that constant. This is a diagnostic experiment.
///
/// At `level` 2 or more it also constant-folds such bodies and repeats, up to 16 rounds. Below 2 it
/// makes one round. Prints the counts to stderr.
static void spikeFoldThunks(Module &m, int level) {
    const DataLayout &DL = m.getDataLayout();
    unsigned replacedCalls = 0, foldedBodies = 0, rounds = 0;
    SmallPtrSet<Function *, 32> constantThunks;
    bool changed = true;
    while (changed && rounds < 16) {
        changed = false;
        ++rounds;
        for (Function &f : m) {
            if (f.isDeclaration() || f.arg_size() != 0)
                continue;
            Type *rt = f.getReturnType();
            if (!rt->isIntegerTy() && !rt->isFloatingPointTy())
                continue;
            if (level >= 2 && f.size() == 1) {
                SmallVector<Instruction *, 16> insts;
                for (Instruction &i : f.front())
                    insts.push_back(&i);
                for (Instruction *i : insts)
                    if (Constant *c = ConstantFoldInstruction(i, DL)) {
                        i->replaceAllUsesWith(c);
                        i->eraseFromParent();
                        changed = true;
                    }
            }
            if (f.size() != 1)
                continue;
            auto *ret = dyn_cast<ReturnInst>(f.front().getTerminator());
            Constant *cv = ret && ret->getReturnValue()
                               ? dyn_cast<Constant>(ret->getReturnValue())
                               : nullptr;
            if (!cv)
                continue;
            bool pure = true;
            for (Instruction &i : f.front())
                if (&i != ret && i.mayHaveSideEffects())
                    pure = false;
            if (!pure)
                continue;
            if (constantThunks.insert(&f).second && level >= 2)
                ++foldedBodies;
            SmallVector<CallInst *, 16> calls;
            for (Use &u : f.uses())
                if (auto *cb = dyn_cast<CallInst>(u.getUser()))
                    if (cb->getCalledOperand() == &f && cb->arg_size() == 0)
                        calls.push_back(cb);
            for (CallInst *cb : calls) {
                cb->replaceAllUsesWith(cv);
                cb->eraseFromParent();
                ++replacedCalls;
                changed = true;
            }
        }
        if (level < 2)
            break; // one round, for bodies that already are a constant
    }
    llvm::errs() << "[thunkfold-spike] level=" << level
                 << " constant_thunks=" << constantThunks.size()
                 << " folded_bodies=" << foldedBodies
                 << " replaced_calls=" << replacedCalls << " rounds=" << rounds
                 << "\n";
}

Error runEcoBackend(Module &m, const EcoBackendJob &job,
                    EcoBackendResult *result) {
    // A reachability flag that the caller did not consume must not reach the object.
    stripReachabilityStamp(m);
    // Inline assembly cannot reach the collector, so its call sites are marked gc-leaf and RS4GC
    // gives them no statepoint, which instruction selection could not lower. The front end emits no
    // inline assembly; hand-written MLIR may.
    for (Function &f : m)
        for (BasicBlock &bb : f)
            for (Instruction &inst : bb)
                if (auto *ci = dyn_cast<CallInst>(&inst); ci && ci->isInlineAsm())
                    ci->addFnAttr(Attribute::get(m.getContext(), "gc-leaf-function"));
    // The settings of the GC-free stamps, if `EcoGcFreePropagation` stamped this module.
    std::optional<gcfree::Stamp> gcPlan;
    if (auto flag = moduleFlagString(m, gcfree::kPlanFlag)) {
        gcPlan = gcfree::parseStamp(*flag);
        if (!gcPlan)
            return createStringError(std::errc::invalid_argument,
                                     "malformed gc-free plan stamp '%s'",
                                     flag->c_str());
        if (gcFreeLeafMode() != GcFreeMode::Stamp)
            return createStringError(
                std::errc::invalid_argument,
                "gc-free plan stamp without ECO_GCFREE_LEAF stamp mode");
        auto capFlag = capPlanFlag(m);
        if (gcPlan->covered && !capFlag)
            return createStringError(
                std::errc::invalid_argument,
                "gc-free plan stamp says cov=1 but the module has no "
                "capacity-hoisting plan");
        if (capFlag) {
            auto cs = caphoist::parsePlanStamp(*capFlag);
            if (cs && cs->valueEqLeaf != gcPlan->valueEqLeaf)
                return createStringError(
                    std::errc::invalid_argument,
                    "gc-free and capacity-hoisting plan stamps disagree on "
                    "value-eq leafness");
        }
    }
    bool planVeq = gcPlan && gcPlan->valueEqLeaf;
    // Whether the bump state and the root-stack cursor are read through inline TLS; see
    // `EcoBackendJob::inlineTls`.
    const bool allowTls = job.inlineTls && job.kind == BackendKind::EmitObjectFile;
    if (!gcPlan)
        if (auto capFlag = capPlanFlag(m))
            if (auto cs = caphoist::parsePlanStamp(*capFlag))
                planVeq = cs->valueEqLeaf;

    // Most of the expansions from here to `expandInlineDerefs` emit `__eco_resolve_fwd` calls, which
    // it expands.
    expandGetTagMarkers(m);
    expandListProjMarkers(m);
    expandStringScratchPushes(m);
    expandListScratchPushes(m);
    expandListCursorMarkers(m);
    // `eco_utf8_strings_enabled` reads a setting that changes only when the allocator adopts a
    // configuration. It is marked as reading no memory and as speculatable, so that LLVM can move it
    // out of loops.
    if (Function *u8f = m.getFunction("eco_utf8_strings_enabled")) {
        u8f->setDoesNotAccessMemory();
        u8f->setDoesNotThrow();
        u8f->setWillReturn();
        u8f->setSpeculatable();
        u8f->addFnAttr("gc-leaf-function");
        // Each call becomes a load of the byte that the runtime keeps in step with the setting. The
        // load is not `!invariant.load`, because tests that run in the process change the setting.
        // `ECO_INLINE_UTF8_FLAG=0` keeps the calls.
        const char *e = std::getenv("ECO_INLINE_UTF8_FLAG");
        if (!(e && StringRef(e) == "0") && !u8f->use_empty()) {
            Type *i8Ty = Type::getInt8Ty(m.getContext());
            GlobalVariable *flag = m.getGlobalVariable("eco_g_utf8_strings_enabled");
            if (!flag)
                flag = new GlobalVariable(m, i8Ty, /*isConstant=*/false, GlobalValue::ExternalLinkage, nullptr,
                                          "eco_g_utf8_strings_enabled");
            for (CallInst *ci : markerCalls(u8f)) {
                if (ci->getCalledFunction() != u8f)
                    continue;
                IRBuilder<> b(ci);
                Value *ld = b.CreateAlignedLoad(i8Ty, flag, Align(1), "eco.utf8on");
                ci->replaceAllUsesWith(ld);
                ci->eraseFromParent();
            }
        }
    }
    // Each call of `eco_ascii_unit_string` becomes a load of entry `unit & 127` of the table that
    // the runtime fills once at start-up. An entry is the word of a permanent String or of the
    // Empty constant, which no collection moves. `ECO_INLINE_ASCII_UNIT=0` keeps the calls.
    if (Function *auf = m.getFunction("eco_ascii_unit_string")) {
        auf->addFnAttr("gc-leaf-function");
        const char *e = std::getenv("ECO_INLINE_ASCII_UNIT");
        if (!(e && StringRef(e) == "0") && !auf->use_empty()) {
            Type *i64Ty = Type::getInt64Ty(m.getContext());
            ArrayType *tableTy = ArrayType::get(i64Ty, 128);
            GlobalVariable *table = m.getGlobalVariable("eco_g_ascii_unit_strings");
            if (!table)
                table = new GlobalVariable(m, tableTy, /*isConstant=*/false, GlobalValue::ExternalLinkage, nullptr,
                                           "eco_g_ascii_unit_strings");
            for (CallInst *ci : markerCalls(auf)) {
                if (ci->getCalledFunction() != auf)
                    continue;
                IRBuilder<> b(ci);
                Value *idx = b.CreateAnd(ci->getArgOperand(0), ConstantInt::get(i64Ty, 127));
                Value *slot = b.CreateInBoundsGEP(tableTy, table, {ConstantInt::get(i64Ty, 0), idx});
                Value *ld = b.CreateAlignedLoad(ci->getType(), slot, Align(8), "eco.ascii_unit");
                ci->replaceAllUsesWith(ld);
                ci->eraseFromParent();
            }
        }
    }
    expandStringLenMarkers(m);
    expandStringShapeMarkers(m);
    expandStringDataMarkers(m);
    expandByteBufferAccessors(m);
    expandListNodeKindMarkers(m);
    expandHashedHashMarkers(m);
    // This emits no `__eco_resolve_fwd`, but it must precede RS4GC and the GC-free stamps, which
    // must see a call of `Elm_Kernel_Utils_equal` and not a marker.
    expandValueEqFastPath(m, planVeq);
    // These functions, which mark, push to, read and pop the scratch stacks, never collect, so they
    // get no statepoint. `eco_scratch_finish` allocates and is not among them.
    for (const char *leaf : {"eco_scratch_mark", "eco_scratch_push_boxed",
                             "eco_scratch_push_scalar", "eco_string_scratch_mark",
                             "eco_string_scratch_push_cp", "eco_string_scratch_push_unit",
                             "eco_string_leaves_mark", "eco_string_leaves_push", "eco_string_leaf_at",
                             "eco_string_leaves_pop"}) {
        if (Function *lf = m.getFunction(leaf))
            lf->addFnAttr("gc-leaf-function");
    }
    // A re-resolve marker becomes its previous base or a resolve marker, so this comes before
    // `expandInlineDerefs`, and both come after every expansion that emits their markers.
    expandReresolveMarkers(m);
    expandInlineDerefs(m);

    // Capacity-check hoisting comes after the expansions above, so that the calls they make are
    // visible, and before `expandInlineAllocs`, while the `__eco_alloc_inline` markers still carry
    // their constant sizes. A `__eco_alloc_inline_dyn` marker is still unexpanded here; it is not
    // declared gc-leaf, so it counts as a call that may collect. A census runs whatever the GC-free
    // mode. The result is applied only when GC-free functions are stamped.
    CapHoistDecisions capHoist;
    if (capHoistMode() != CapHoistMode::Off) {
        if (capHoistMode() == CapHoistMode::On &&
            gcFreeLeafMode() != GcFreeMode::Stamp) {
            // Both are on by default, so this happens when GC-free stamping was switched off. Say
            // so only if the user also asked for hoisting by name.
            if (envNamed("ECO_ALLOC_HOIST"))
                llvm::errs()
                    << "[caphoist] inactive: capacity hoisting requires "
                       "ECO_GCFREE_LEAF (stamp mode); it is currently off\n";
        } else {
            MaybeScope s(job.stats, "  capacity-hoist analysis (serial)");
            if (auto err = applyCapacityHoisting(
                    m, capHoistMode(), &capHoist,
                    /*allowTls=*/allowTls,
                    /*closedWorld=*/job.capClosedWorld,
                    /*partition=*/job.partition != nullptr))
                return err;
        }
    }

    // Expand the allocation markers, with the unchecked form where hoisting allows it. This comes
    // before the prepass that inlines `$cap` functions, so that `bodyIsGCCallFree` sees the slow
    // call of an allocation.
    expandInlineAllocs(m, &capHoist, /*allowTls=*/allowTls);
    expandInlineAllocsDyn(m, /*allowTls=*/allowTls);
    expandScopes(m, allowTls);
    stripCapPlan(m);

    // Register the argument arrays on the shadow root stack inline. This creates no `addrspace(1)`
    // value, so RS4GC does not see it.
    expandRootRangeOps(m, /*allowTls=*/allowTls);

    // This must come before RS4GC, which covers the `ptr addrspace(1)` arguments that the fast edge
    // passes to the call.
    expandSatMarkers(m, job.lazyUnit ? job.lazyUnit->profilePoints : nullptr);

    // Functions that another partition refers to become external and hidden before the prepass, so
    // that the AlwaysInliner cannot delete an inlined internal `$cap` body that is still needed
    // elsewhere.
    if (job.partition) {
        for (const std::string &name : job.partition->exports)
            if (Function *f = m.getFunction(name))
                if (f->hasLocalLinkage()) {
                    f->setLinkage(GlobalValue::ExternalLinkage);
                    f->setVisibility(GlobalValue::HiddenVisibility);
                }
    }

    std::set<std::string> capMarked; // The names the prepass marked.

    // Inline small `$cap` bodies, before RS4GC wherever that runs.
    if (job.optLevel != CodeGenOptLevel::None) {
        MaybeScope s(job.stats, job.partition
                                    ? "  $cap inline prepass (sum over workers)"
                                    : "  $cap inline prepass (serial)");
        runCapInlinePrepass(m, job.partition ? &capMarked : nullptr);
        // The entries of the feedback arms are inlined at the arms only.
        if (job.lazyUnit && job.lazyUnit->profilePoints)
            inlineArmCalls(m, *job.lazyUnit->profilePoints);
    }

    // Export the late functions that survived the prepass, and report the deleted ones and any
    // marked import copy that is left.
    if (job.partition) {
        for (Function &f : m)
            if (!f.isDeclaration() && f.hasAvailableExternallyLinkage() &&
                capMarked.count(f.getName().str()))
                job.partition->markedSurvivors.push_back(f.getName().str());
        for (const std::string &name : job.partition->exportsLate) {
            Function *f = m.getFunction(name);
            if (f && !f->isDeclaration()) {
                if (f->hasLocalLinkage()) {
                    f->setLinkage(GlobalValue::ExternalLinkage);
                    f->setVisibility(GlobalValue::HiddenVisibility);
                }
            } else {
                job.partition->deletedLate.push_back(name);
            }
        }
    }

    // An import copy exists only to be inlined. One that is left becomes a declaration again, also
    // at -O0, because a statepointed copy must never reach the inliner after RS4GC. A copy stamped
    // GC-free gets no statepoint, so it stays for the optimizer's inliner, except that a `$cap`
    // copy stays only under `Cgu` with `keepLeafCapCopies`.
    const bool keepCap = job.partition &&
                         job.parallelOpt == ParallelOpt::Cgu &&
                         keepLeafCapCopies();
    for (Function &f : m)
        if (!f.isDeclaration() && f.hasAvailableExternallyLinkage() &&
            !(isLeafImportCopy(f) &&
              (keepCap || !f.getName().ends_with("$cap")))) {
            f.deleteBody();
            f.setLinkage(GlobalValue::ExternalLinkage);
        }

    // Stamp or check the GC-free functions. This comes after the markers are expanded and `$cap`
    // bodies are inlined, so that an allocation that can collect shows as a call that is not
    // gc-leaf. The attributes travel with the functions to wherever RS4GC runs. In a partition a
    // callee of another partition without a stamp is a declaration that may collect, which is safe
    // and gives fewer stamps.
    if (gcFreeLeafMode() != GcFreeMode::Off) {
        MaybeScope s(job.stats, "  gc-free leaf propagation (serial)");
        if (gcPlan) {
            // The stamps come from MLIR. The analysis on LLVM IR runs only to check them.
            if (auto err = finishGcFreePlan(m, job.partition != nullptr))
                return err;
        } else {
            propagateGcFreeLeafAttrs(m, gcFreeLeafMode());
            if (gcFreeLeafMode() == GcFreeMode::Stamp)
                if (auto err = checkMarkerDecls(m, std::nullopt))
                    return err;
        }
    }

    // The expansion of the tag markers has used this flag, and it must not reach the object.
    stripModuleFlag(m, "eco-list-chunks");

    // Every local symbol becomes external and hidden, so that references between partitions link.
    if (job.partition) {
        for (GlobalValue &gv : m.global_values())
            if (!gv.hasName())
                return createStringError(
                    std::errc::invalid_argument,
                    "EcoSplit partition holds an unnamed global (its "
                    "externalized name would collide across partitions)");
        externalizeAllLocals(m);
    }
    // No import copy may reach RS4GC except one stamped GC-free.
    for (Function &f : m)
        if (f.hasAvailableExternallyLinkage() && !isLeafImportCopy(f))
            return createStringError(
                std::errc::invalid_argument,
                "available_externally function '%s' reached RS4GC",
                f.getName().str().c_str());

    RS4GCOptions rs4gcOpts;
    rs4gcOpts.preDumpPath = job.preRS4GCDumpPath;
    rs4gcOpts.postDumpPath = job.postRS4GCDumpPath;
    rs4gcOpts.addFramePointerAttr = job.needsFramePointerAttr;

    // The experiment that runs RS4GC after optimization, further down. It is never combined with a
    // parallel tier, whose workers would then optimize IR without statepoints and have no RS4GC
    // after it.
    const bool deferRS4GC =
        job.rs4gcAfterOpt && job.kind == BackendKind::EmitObjectFile &&
        job.parallelOpt == ParallelOpt::None;

    // Under a parallel tier RS4GC runs in each partition's worker, before its optimization. It
    // works function by function, and the split preserves the `gc-leaf-function` attributes that it
    // reads, so the result is the same as for the whole module.
    // Diagnostic RS4GC IR dumps force the whole-module path so --dump-*-rs4gc-ir
    // keeps meaning "the module", not "one partition".
    const bool parallelOptEnabled =
        job.kind == BackendKind::EmitObjectFile &&
        job.parallelOpt != ParallelOpt::None &&
        job.optLevel != CodeGenOptLevel::None && job.splitEligible;
    const bool wantRS4GCDumps =
        !job.preRS4GCDumpPath.empty() || !job.postRS4GCDumpPath.empty();
    const bool rs4gcInWorkers =
        (parallelOptEnabled || job.partition != nullptr) && !wantRS4GCDumps;

    if (!deferRS4GC && !rs4gcInWorkers) {
        MaybeScope s(job.stats, "  RS4GC + frame-pointers (serial)");
        runRS4GCAndMaybeFramePointers(m, rs4gcOpts);
    }

    switch (job.kind) {
    case BackendKind::DumpLLVMText:
        // Optimizing and printing are left to the caller.
        return Error::success();

    case BackendKind::EmitObjectFile: {
        // `ECO_SPIKE_THUNK_FOLD` runs the diagnostic experiment `spikeFoldThunks` at the level it
        // gives.
        if (const char *e = ::getenv("ECO_SPIKE_THUNK_FOLD"))
            spikeFoldThunks(m, std::atoi(e));
        // Under a parallel tier each partition is optimized by its worker instead.
        if (!parallelOptEnabled && job.optLevel != CodeGenOptLevel::None &&
            job.tm) {
            MaybeScope s(job.stats, "  whole-module opt (serial)");
            if (auto err = runEcoModuleOpt(m, job.tm, job.optLevel))
                return err;
        }
        // The deferred RS4GC: after optimization, before emission.
        if (deferRS4GC)
            runRS4GCAndMaybeFramePointers(m, rs4gcOpts);

        unsigned numParts =
            choosePartitionCount(m, job.splitCodegen, job.splitEligible);
        // Under a parallel tier the workers optimize. Otherwise they only emit.
        const ParallelOpt perPart =
            parallelOptEnabled ? job.parallelOpt : ParallelOpt::None;

        // Split the module and emit the parts on several threads. `EcoBackendResult` says what the
        // caller must do with the files.
        if (numParts > 1) {
            if (job.objectFilePath.empty())
                return createStringError(std::errc::invalid_argument,
                    "EmitObjectFile split requires a base objectFilePath");
            std::vector<std::string> paths;
            std::vector<std::string> owned;
            paths.reserve(numParts);
            // The caller's path is part 0, and the rest are temporary files.
            paths.push_back(job.objectFilePath);
            for (unsigned i = 1; i < numParts; ++i) {
                SmallString<256> p;
                if (auto ec = sys::fs::createTemporaryFile("eco-part", "o", p)) {
                    for (auto &f : owned)
                        sys::fs::remove(f);
                    return createStringError(ec,
                        "Could not create temp object file for partition");
                }
                paths.emplace_back(p.str());
                owned.emplace_back(p.str());
            }
            if (auto err = emitObjectFilesSplit(
                    m, numParts, paths, job.optLevel, perPart, job.stats,
                    rs4gcInWorkers ? &rs4gcOpts : nullptr)) {
                for (auto &f : owned)
                    sys::fs::remove(f);
                return err;
            }
            if (result) {
                result->objectFiles = std::move(paths);
                result->ownedTempFiles = std::move(owned);
            }
            return Error::success();
        }

        // A single object. The work that a parallel tier leaves to its workers is done here when
        // the module is not split, or when this call is itself a worker for one partition.
        LoweringStats *workerStats = job.partition ? job.stats : nullptr;
        // Read before RS4GC, before the optimizer, before emission and after it. The optimizer also
        // reads the flag, between its passes.
        auto cancelled = [&] {
            return job.cancel && job.cancel->load(std::memory_order_relaxed);
        };
        auto stopCancelled = [&]() -> Error {
            if (job.objectBuffer)
                job.objectBuffer->clear();
            return make_error<LoweringCancelled>();
        };
        if (cancelled())
            return stopCancelled();
        if (rs4gcInWorkers) {
            MaybeScope s(workerStats, "  partition RS4GC (sum over workers)");
            runRS4GCAndMaybeFramePointers(m, rs4gcOpts);
        }
        if (job.partition)
            collectGcLeafReport(m, job.partition->gcReport);
        if (cancelled())
            return stopCancelled();
        if (perPart != ParallelOpt::None) {
            MaybeScope s(workerStats, "  partition opt (sum over workers)");
            if (auto err = optimizePartitionModule(
                    m, job.tm, perPart, job.optLevel, job.cancel))
                return err;
        }
        if (job.lazyUnit) {
            if (auto err = renameLazyUnitBodies(m, *job.lazyUnit))
                return err;
            applyLazyCallForms(m);
            addUnitCounters(m, *job.lazyUnit);
            addProfileCounters(m, *job.lazyUnit);
            job.lazyUnit->externalNames = collectExternalNames(m);
        }
        if (cancelled())
            return stopCancelled();
        if (!job.objectFilePath.empty() || job.objectBuffer) {
            if (!job.tm)
                return createStringError(std::errc::invalid_argument,
                    "EmitObjectFile requires a TargetMachine");
            MaybeScope s(workerStats, "  partition emit (sum over workers)");
            if (job.objectBuffer) {
                raw_svector_ostream dest(*job.objectBuffer);
                if (auto err = emitObjectTo(m, *job.tm, dest))
                    return err;
            } else if (auto err = emitObjectFile(m, *job.tm, job.objectFilePath)) {
                return err;
            }
        }
        // The optimizer may have skipped passes once the flag was set, so a cancelled job must not
        // return success.
        if (cancelled())
            return stopCancelled();
        if (result)
            result->objectFiles = {job.objectFilePath};
        return Error::success();
    }

    }

    llvm_unreachable("Unknown BackendKind");
}

} // namespace eco

void eco::printOptPassTimes(llvm::raw_ostream &os) {
    if (!optPassTimesEnabled())
        return;
    auto &g = optPassTimesGlobal();
    std::lock_guard<std::mutex> lock(g.mu);
    std::vector<std::pair<std::string, std::pair<double, uint64_t>>> rows;
    double sum = 0;
    for (auto &kv : g.total) {
        rows.push_back({kv.first().str(), kv.second});
        sum += kv.second.first;
    }
    std::sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) {
        return a.second.first > b.second.first;
    });
    os << "\n=== LLVM opt pass times (exclusive, summed over workers) ===\n";
    for (auto &r : rows) {
        if (r.second.first < 0.05)
            break;
        os << llvm::format("  %-60s %9.2f s  %5.1f%%  %9llu\n", r.first.c_str(),
                           r.second.first, 100.0 * r.second.first / sum,
                           (unsigned long long)r.second.second);
    }
    os << llvm::format("  %-60s %9.2f s\n", static_cast<const char *>("total"), sum);
}

