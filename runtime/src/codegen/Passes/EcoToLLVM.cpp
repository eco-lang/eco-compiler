//===- EcoToLLVM.cpp - Eco dialect to LLVM dialect lowering ---------------===//
//
// The `eco-to-llvm` pass turns a module of `func.func` functions and Eco ops into the LLVM dialect. The patterns that
// rewrite the ops live in the other EcoToLLVM* files and are declared in EcoToLLVMInternal.h. This file decides what
// runs in which order, and which parts run in parallel.
//
// The order follows from one fact. Most of the work is converting function bodies, which are independent of each
// other, but converting a body may need a module-level symbol: a runtime declaration, the global of a string literal,
// a closure wrapper or its descriptor, or an eval layout, which describes the arguments of a closure call. Threads
// must not add symbols to the module at the same time. So these symbols are made before any body is converted, and
// `EcoRuntime`, the state the patterns share, is then frozen, which means that patterns may only look symbols up.
// A new body pattern that needs a symbol must therefore have it made in step 4 below. The steps are:
//
//   1. A check rejects aggregates that hold a GC pointer at a function or block boundary. It changes nothing.
//   2. Preparation, while the functions are still `func.func`s. It records each function's original type and the
//      attributes that later steps need, may add a call to `@main` that turns chunked lists on, takes the type of
//      the program's flags from `@main`, and lowers type descriptors and allocation groups.
//   3. Stage 0 converts function signatures and the module-level `eco.global` and `eco.type_table` ops. A kernel
//      function, which is implemented in C++, becomes an external declaration. Any other function becomes a shell:
//      an `llvm.func` whose body, if any, holds the original ops.
//   4. Pre-materialization makes the module-level symbols that the bodies need, then freezes the `EcoRuntime`.
//   5. Stage 2 converts the bodies, in chunks that may run in parallel.
//   6. An epilogue, which may create symbols again. It sorts the eval layouts and sets the garbage collector `eco-gc`
//      on each function definition that has none. It adds the code by which top-level constants keep their values,
//      and, unless they are switched off, fast paths for reading them and string literals. It installs shadow root
//      frames, which hold pointer parameters in memory that the collector updates. It adds `__eco_init_globals`,
//      which gets no garbage collector, if there is anything for it to register, and `__eco_program_info` if there
//      is a `@main`. Last, it erases the external function declarations that nothing refers to.
//
// The names Stage 0 and Stage 2 are those that the code and its timing report use. There is no Stage 1.
//
// Some scf, cf and arith ops are left, and the epilogue adds more scf ops. The pass from
// `createEcoTailConversionsPass` lowers them.
//
// Three environment variables are read each time the pass runs. `ECO_ECO2LLVM_PARALLEL=0` makes Stage 0 and Stage 2
// serial. `ECO_PREMAT_PARALLEL=0` makes pre-materialization build each symbol where it is requested, on one thread;
// the scan for the ops that need symbols is not affected. `ECO_ECO2LLVM_STATS`, set to any value, prints the time
// spent in the steps after the first to stderr. Nothing runs in parallel when the MLIR context has multithreading
// disabled.
//
//===----------------------------------------------------------------------===//

#include "EcoToLLVMInternal.h"
#include "EcoSymbolGraph.h"
#include "EcoSymbolScan.h"
#include "EcoDeferredBodies.h"
#include "EcoParallel.h"
#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"

#include "mlir/Conversion/LLVMCommon/ConversionTarget.h"
#include "llvm/ADT/BitVector.h"
#include "mlir/Conversion/FuncToLLVM/ConvertFuncToLLVM.h"
#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlow.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/Func/Transforms/FuncConversions.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/Dialect/SCF/Transforms/Patterns.h"
#include "mlir/Conversion/SCFToControlFlow/SCFToControlFlow.h"
#include "mlir/Pass/Pass.h"
#include "mlir/Transforms/DialectConversion.h"
#include "mlir/IR/Threading.h"

#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>

using namespace mlir;
using namespace eco;
using namespace eco::detail;

//===----------------------------------------------------------------------===//
// Type Conversion Patterns for arith and scf
//===----------------------------------------------------------------------===//

namespace {

/// The pattern that rebuilds an `arith.select` with its result type and operands converted. Stage 2 applies it to a
/// select with an `!eco.value` operand or result.
struct SelectOpTypeConversion : public OpConversionPattern<arith::SelectOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(arith::SelectOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        Type resultType = getTypeConverter()->convertType(op.getResult().getType());
        if (!resultType)
            return failure();

        rewriter.replaceOpWithNewOp<arith::SelectOp>(
            op, resultType, adaptor.getCondition(),
            adaptor.getTrueValue(), adaptor.getFalseValue());
        return success();
    }
};

/// The pattern that rebuilds an `scf.index_switch` with its result types converted, and moves the case and default
/// regions into the new op. It does not match a switch whose result types need no conversion.
struct IndexSwitchOpTypeConversion : public OpConversionPattern<scf::IndexSwitchOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(scf::IndexSwitchOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        SmallVector<Type> convertedTypes;
        if (failed(getTypeConverter()->convertTypes(op.getResultTypes(), convertedTypes)))
            return failure();

        if (convertedTypes == SmallVector<Type>(op.getResultTypes().begin(), op.getResultTypes().end()))
            return failure();

        auto loc = op.getLoc();

        // The original selector, not the adaptor's: `scf.index_switch` needs an `index` operand.
        auto newOp = scf::IndexSwitchOp::create(rewriter,
            loc, convertedTypes, op.getArg(), op.getCases(), op.getCases().size());

        for (auto [oldRegion, newRegion] : llvm::zip(op.getCaseRegions(), newOp.getCaseRegions())) {
            rewriter.inlineRegionBefore(oldRegion, newRegion, newRegion.end());
        }

        rewriter.inlineRegionBefore(op.getDefaultRegion(), newOp.getDefaultRegion(),
                                    newOp.getDefaultRegion().end());

        rewriter.replaceOp(op, newOp.getResults());
        return success();
    }
};

/// The pattern that rebuilds an `scf.yield` with its operands converted. It matches only a yield inside an
/// `scf.index_switch`, at any depth.
struct YieldOpTypeConversion : public OpConversionPattern<scf::YieldOp> {
    using OpConversionPattern::OpConversionPattern;

    LogicalResult
    matchAndRewrite(scf::YieldOp op, OpAdaptor adaptor,
                    ConversionPatternRewriter &rewriter) const override {
        if (!op->getParentOfType<scf::IndexSwitchOp>())
            return failure();

        rewriter.replaceOpWithNewOp<scf::YieldOp>(op, adaptor.getOperands());
        return success();
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Pass Definition
//===----------------------------------------------------------------------===//

void eco::detail::collectPreMatDemand(MLIRContext *ctx,
                                      llvm::ArrayRef<LLVM::LLVMFuncOp> funcs,
                                      std::vector<PreMatDemand> &out) {
    out.assign(funcs.size(), PreMatDemand{});
    eco::forEachChunk(ctx, funcs.size(), [&](size_t lo, size_t hi) {
        for (size_t i = lo; i < hi; ++i) {
            PreMatDemand &d = out[i];
            LLVM::LLVMFuncOp func = funcs[i];
            // One post-order walk fills all three lists, so each list is in post-order.
            func.walk([&](Operation *op) {
                if (isa<StringLiteralOp>(op))
                    d.literals.push_back(op);
                else if (isa<CaseOp>(op))
                    d.cases.push_back(op);
                else if (isa<PapExtendOp, CallOp, PapCreateOp,
                             PapCreateGroupOp, AllocateClosureOp,
                             MakeClosureOp>(op))
                    d.closure.push_back(op);
            });
        }
    });
}

namespace {

/// Returns whether `t` is a value aggregate (a tuple, record, custom value, cons or closure environment held as an SSA
/// value, not on the heap) that contains an `!eco.value`, directly or in a nested aggregate.
bool aggregateHoldsGCPointer(Type t) {
    auto anyHolds = [](ArrayRef<Type> fields) {
        return llvm::any_of(fields, [](Type f) {
            return isa<eco::ValueType>(f) || aggregateHoldsGCPointer(f);
        });
    };
    if (auto t2 = dyn_cast<eco::Tuple2Type>(t)) return anyHolds({t2.getFirst(), t2.getSecond()});
    if (auto t3 = dyn_cast<eco::Tuple3Type>(t))
        return anyHolds({t3.getFirst(), t3.getSecond(), t3.getThird()});
    if (auto r = dyn_cast<eco::RecordType>(t)) return anyHolds(r.getFields());
    if (auto c = dyn_cast<eco::CustomType>(t)) return anyHolds(c.getFields());
    if (auto c = dyn_cast<eco::ConsType>(t)) return anyHolds({c.getHead(), c.getTail()});
    if (auto e = dyn_cast<eco::ClosureEnvType>(t)) return anyHolds(e.getCaptures());
    return false;
}

/// Reports an error at each place in `module` where a value aggregate that contains an `!eco.value` crosses a function
/// or block boundary, and returns failure if there is one. The places are the arguments and results of a `func.func`,
/// block arguments, and the results of an op with regions, such as `scf.if`, `scf.while` or `eco.case`.
///
/// Such an aggregate becomes an LLVM struct that holds a `ptr addrspace(1)`. RS4GC, the LLVM pass that lets the
/// collector update the pointers live in compiled code, does not relocate a pointer inside a struct, so a
/// collection that moves the object while the struct is live leaves the pointer stale. Where an aggregate is built
/// and taken apart inside one function, `FoldExtractValuePass` normally removes it before RS4GC runs. It cannot do
/// so across a boundary, and without this check the program could be miscompiled silently.
LogicalResult checkAggregateBoundaries(ModuleOp module) {
    bool bad = false;
    auto report = [&](Location loc, StringRef where, Type t) {
        emitError(loc) << where << " has type " << t
                       << ": an aggregate holding a GC pointer as a function argument or result, or as a block "
                          "argument or region result, is not supported yet (RS4GC cannot relocate a pointer "
                          "inside a struct; see plans/aggregate-boundary-scalarization.md)";
        bad = true;
    };
    module.walk([&](Operation *op) {
        if (auto f = dyn_cast<func::FuncOp>(op)) {
            for (auto [i, t] : llvm::enumerate(f.getFunctionType().getInputs()))
                if (aggregateHoldsGCPointer(t))
                    report(f.getLoc(), ("argument " + Twine(i) + " of @" + f.getSymName()).str(), t);
            for (auto [i, t] : llvm::enumerate(f.getFunctionType().getResults()))
                if (aggregateHoldsGCPointer(t))
                    report(f.getLoc(), ("result " + Twine(i) + " of @" + f.getSymName()).str(), t);
        }
        if (op->getNumRegions() == 0) return;
        for (Value r : op->getResults())
            if (aggregateHoldsGCPointer(r.getType()))
                report(op->getLoc(), ("a result of '" + op->getName().getStringRef() + "'").str(), r.getType());
        for (Region &region : op->getRegions())
            for (Block &block : region) {
                // A function's entry-block arguments are its arguments, reported above.
                if (isa<func::FuncOp>(op) && &block == &region.front()) continue;
                for (BlockArgument a : block.getArguments())
                    if (aggregateHoldsGCPointer(a.getType()))
                        report(a.getLoc(), "a block argument", a.getType());
            }
    });
    return failure(bad);
}

/// Runs the jobs of `bodies` and builds the ops of `topLog`, in parallel, and puts the ops at the start of the module in log
/// order. `runtime` must not refer to either vector any more, and is not frozen afterwards.
void buildLoggedArtifacts(EcoRuntime &runtime, std::vector<std::function<void()>> &bodies,
                          std::vector<EcoRuntime::TopLevelEntry> &topLog) {
    if (bodies.empty() && topLog.empty())
        return;
    MLIRContext *ctx = runtime.ctx;
    ModuleOp module = runtime.module;
    std::vector<Operation *> made(topLog.size());
    runtime.freeze();
    const size_t nb = bodies.size();
    eco::forEachChunk(ctx, nb + topLog.size(),
                      [&](size_t lo, size_t hi) {
        for (size_t i = lo; i < hi; ++i) {
            if (i < nb) {
                bodies[i]();
                continue;
            }
            auto &e = topLog[i - nb];
            made[i - nb] = e.op ? e.op : e.make();
        }
    });
    runtime.frozen = false;
    Block *top = module.getBody();
    for (size_t i = 0; i < topLog.size(); ++i) {
        top->push_front(made[i]);
        if (topLog[i].cache)
            runtime.cacheSymbol(made[i]);
    }
    runtime.pendingSymbols.clear();
}

/// Moves the eval layouts of `module`, sorted by name, in front of the first other top-level op, so that the output does not
/// depend on the order in which they were found to be needed. They are referred to only by name.
void sortEvalLayoutsFirst(ModuleOp module) {
    SmallVector<LLVM::GlobalOp> layouts;
    Operation *anchor = nullptr;
    for (Operation &op : *module.getBody()) {
        auto g = dyn_cast<LLVM::GlobalOp>(&op);
        if (g && g.getSymName().starts_with("__eco_eval_layout_"))
            layouts.push_back(g);
        else if (!anchor)
            anchor = &op;
    }
    if (anchor && !layouts.empty()) {
        llvm::sort(layouts, [](LLVM::GlobalOp a, LLVM::GlobalOp b) {
            return a.getSymName() < b.getSymName();
        });
        for (LLVM::GlobalOp g : layouts)
            g->moveBefore(anchor);
    }
}

/// Erases the external functions of `module` that no op refers to. They include the runtime functions that
/// pre-materialization declared and nothing uses.
void eraseUnusedDeclarations(ModuleOp module) {
    MLIRContext *ctx = module.getContext();
    // Each chunk of top-level ops marks the candidates that its ops refer to in a bit vector of its own, so
    // the chunks can be walked in parallel. The walk enters nested symbol tables, so uses there count too.
    // `forEachSymbolRef` is used because it builds no attribute dictionary for each op.
    llvm::DenseMap<StringAttr, unsigned> cand;
    SmallVector<LLVM::LLVMFuncOp> candFns;
    for (LLVM::LLVMFuncOp fn : module.getOps<LLVM::LLVMFuncOp>())
        if (fn.isExternal()) {
            cand.try_emplace(fn.getSymNameAttr(), candFns.size());
            candFns.push_back(fn);
        }
    SmallVector<Operation *> tops;
    for (Operation &op : *module.getBody())
        tops.push_back(&op);
    const size_t nChunks = std::max<size_t>(
        1, std::min<size_t>(tops.size(), 8 * ctx->getNumThreads()));
    SmallVector<llvm::BitVector> chunkUsed(
        nChunks, llvm::BitVector(candFns.size()));
    auto scan = [&](size_t c) {
        size_t lo = tops.size() * c / nChunks;
        size_t hi = tops.size() * (c + 1) / nChunks;
        auto &used = chunkUsed[c];
        for (size_t i = lo; i < hi; ++i)
            tops[i]->walk([&](Operation *o) {
                eco::symgraph::forEachSymbolRef(
                    o, [&](SymbolRefAttr ref, bool) {
                        auto it = cand.find(ref.getRootReference());
                        if (it != cand.end())
                            used.set(it->second);
                    });
            });
    };
    if (ctx->isMultithreadingEnabled())
        mlir::parallelFor(ctx, 0, nChunks, scan);
    else
        for (size_t c = 0; c < nChunks; ++c)
            scan(c);
    llvm::BitVector used(candFns.size());
    for (auto &cu : chunkUsed)
        used |= cu;
    SmallVector<LLVM::LLVMFuncOp> deadDecls;
    for (size_t i = 0; i < candFns.size(); ++i)
        if (!used.test(i))
            deadDecls.push_back(candFns[i]);
    for (LLVM::LLVMFuncOp fn : deadDecls)
        fn.erase();
}

/// The `eco-to-llvm` module pass. The file comment describes its steps, and `eco::createEcoToLLVMPass` its contract.
struct EcoToLLVMPass : public PassWrapper<EcoToLLVMPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoToLLVMPass)

    explicit EcoToLLVMPass(eco::PartProducts *part = nullptr) : part(part) {}

    /// Where to describe what is left to `linkProgramParts`, or null when the module is a whole program. Not owned.
    eco::PartProducts *part;

    StringRef getArgument() const override { return "eco-to-llvm"; }

    StringRef getDescription() const override {
        return "Lower Eco dialect to LLVM dialect";
    }

    void getDependentDialects(DialectRegistry &registry) const override {
        registry.insert<LLVM::LLVMDialect, func::FuncDialect>();
    }

    /// Runs the steps in the order the file comment gives, and signals pass failure at the first that fails.
    void runOnOperation() override {
        ModuleOp module = getOperation();
        auto *ctx = &getContext();

        // This comes first, so that a module it rejects is left unchanged.
        if (failed(checkAggregateBoundaries(module))) {
            signalPassFailure();
            return;
        }

        // With `ECO_ECO2LLVM_STATS` set, each call of `ecoStageReport` prints the time since the previous call, or
        // since this point, and restarts the clock.
        const bool ecoStatsEnabled = ::getenv("ECO_ECO2LLVM_STATS") != nullptr;
        auto ecoStageClock = std::chrono::steady_clock::now();
        auto ecoStageReport = [&](const char *stageName) {
            if (!ecoStatsEnabled) return;
            auto now = std::chrono::steady_clock::now();
            double ms = std::chrono::duration<double, std::milli>(
                            now - ecoStageClock).count();
            llvm::errs() << "[eco-to-llvm] " << stageName << ": " << ms
                         << " ms\n";
            ecoStageClock = now;
        };


        // The converter for the part of Stage 0 that is not divided into shards and for the planning of closure
        // artifacts. A converter's caches change as it converts, so each shard of Stage 0, and each call of
        // `convertChunk`, makes its own.
        EcoTypeConverter typeConverter(ctx);

        // Nothing reads `cfCtx`; `convertChunk` makes the `EcoCFContext` that the patterns use.
        EcoRuntime runtime(module);
        runtime.part = part;
        EcoCFContext cfCtx;
        cfCtx.clear();

        // The compiler puts `eco.ordinary_maybes`, a text with the reason, on the `@main` of a program that holds every
        // `Maybe` in the ordinary form (`Compiler.Config.ordinaryMaybes`). The C++ kernels build and read some of them
        // in the nullable form only (KernelMaybe.hpp), so such a program would run with wrong values. The JVM back end
        // takes it, since its kernels use the ordinary form.
        if (auto mainFn = module.lookupSymbol<func::FuncOp>("main")) {
            if (auto reason = mainFn->getAttrOfType<StringAttr>("eco.ordinary_maybes")) {
                mainFn.emitError("this program cannot be compiled to native code: ")
                    << reason.getValue() << ", and the native kernels cannot read its Maybe values";
                signalPassFailure();
                return;
            }
        }

        // The attribute on the module or on any function (below) turns chunked lists on. A list may then start with
        // a chunk view, which the lowerings of list head and tail must handle.
        runtime.listChunks = module->hasAttr("eco.list_chunks");

        // The closure patterns need the original types, and treat a function without one as one that was not a
        // `func.func` in the input. The names in the two sets point into attribute storage, which belongs to the
        // context, so they stay valid when the `func.func`s are erased.
        llvm::DenseSet<llvm::StringRef> shadowRootFuncs;
        llvm::DenseSet<llvm::StringRef> cafMemoFuncs;
        for (func::FuncOp funcOp : module.getOps<func::FuncOp>()) {
            runtime.origFuncTypes[funcOp.getSymName()] = funcOp.getFunctionType();
            if (funcOp->hasAttr("eco.shadow_roots"))
                shadowRootFuncs.insert(funcOp.getSymName());
            if (funcOp->hasAttr("eco.caf_memo"))
                cafMemoFuncs.insert(funcOp.getSymName());
            if (funcOp->hasAttr("eco.list_chunks"))
                runtime.listChunks = true;
        }

        // With chunked lists on, `@main`, if it has a body, starts with a call of `eco_enable_list_chunks`, which
        // lets the runtime build chunked lists. The call is an `llvm.call`, so no conversion touches it.
        if (runtime.listChunks) {
            if (auto mainFn = module.lookupSymbol<func::FuncOp>("main")) {
                if (!mainFn.getBody().empty()) {
                    OpBuilder eb(ctx);
                    eb.setInsertionPointToStart(&mainFn.getBody().front());
                    auto enableFn = runtime.getOrCreateFunc(
                        eb, "eco_enable_list_chunks",
                        LLVM::LLVMFunctionType::get(
                            LLVM::LLVMVoidType::get(ctx), {}),
                        /*gcLeaf=*/true);
                    LLVM::CallOp::create(eb, mainFn.getLoc(), enableFn,
                                            ValueRange{});
                }
            }
        }

        // `eco.flags_type` on `@main` says which type of flags the program takes from its host. It is read here
        // because Stage 0 erases the `func.func`, and `createProgramInfo` writes it into `__eco_program_info`. It is
        // a type id, or, in a module with type descriptors, the symbol of the type's descriptor.
        bool hasMain = false;
        uint32_t programFlagsType = 0xFFFFFFFFu;
        std::string programFlagsDesc;
        if (auto mainFn = module.lookupSymbol<func::FuncOp>("main")) {
            hasMain = true;
            if (auto ft = mainFn->getAttrOfType<IntegerAttr>("eco.flags_type"))
                programFlagsType = static_cast<uint32_t>(ft.getValue().getZExtValue());
            if (auto fs = mainFn->getAttrOfType<FlatSymbolRefAttr>("eco.flags_type"))
                programFlagsDesc = fs.getValue().str();
        }
        // The Eco dialect's verifier requires the symbol to name an `eco.type_desc`, and `lowerTypeDescs` is about to
        // turn those into LLVM globals. The verifier accepts the attribute on any op, so every function is searched.
        for (func::FuncOp f : module.getOps<func::FuncOp>())
            if (f->getAttrOfType<FlatSymbolRefAttr>("eco.flags_type"))
                f->removeAttr("eco.flags_type");
        const bool hasTypeDescs = !module.getOps<eco::TypeDescOp>().empty();
        if (hasTypeDescs && programFlagsType != 0xFFFFFFFFu) {
            module.emitError("eco.flags_type is an integer type id in a module with type descriptors; it must be "
                             "the flags type's descriptor symbol (CGEN_101, CGEN_114)");
            signalPassFailure();
            return;
        }

        // Descriptors are lowered here because that adds globals to the module, which must not happen while Stage 2
        // converts bodies in parallel. Ops in the bodies refer to those globals by name.
        if (failed(lowerTypeDescs(module, part))) {
            signalPassFailure();
            return;
        }

        // This walks `func.func`s, so it must run before Stage 0. It leaves other allocations to the Stage 2 patterns.
        lowerAllocGroups(module, runtime);
        ecoStageReport("1. pre-scan + lowerAllocGroups");

        //===--------------------------------------------------------------===//
        // Stage 0: function signatures and module-level globals.
        //===--------------------------------------------------------------===//
        // Only `func.func`, `eco.global` and `eco.type_table` are converted here. Every other op stays legal until
        // Stage 2, `func.call` and `func.return` included, so the IR in between is not valid: a `func.return` may
        // stand in an `llvm.func`. No verifier runs inside the pass.
        {
            auto buildSigTarget = [&](ConversionTarget &sigTarget) {
                sigTarget.addLegalDialect<LLVM::LLVMDialect>();
                sigTarget.addLegalOp<ModuleOp>();
                sigTarget.addLegalOp<UnrealizedConversionCastOp>();
                // The dialects found in bodies stay legal, so that only the functions around them are converted.
                sigTarget.addLegalDialect<EcoDialect>();
                sigTarget.addLegalDialect<scf::SCFDialect>();
                sigTarget.addLegalDialect<arith::ArithDialect>();
                sigTarget.addLegalDialect<cf::ControlFlowDialect>();
                // `func.call` and `func.return` use values that Eco ops make, so they are converted with those ops.
                sigTarget.addLegalDialect<func::FuncDialect>();
                sigTarget.addIllegalOp<func::FuncOp>();
                // The patterns of these two change the module's top-level ops, so a sharded run converts them serially.
                sigTarget.addIllegalOp<eco::GlobalOp>();
                sigTarget.addIllegalOp<eco::TypeTableOp>();
            };
            auto buildSigPatterns = [&](EcoTypeConverter &tc,
                                        RewritePatternSet &sigPatterns) {
                // Kernel functions, and functions with several results. These patterns have a higher benefit
                // than the standard one added next, so they are tried first.
                populateEcoFuncPatterns(tc, sigPatterns, runtime);
                // The standard pattern for all other functions.
                populateFuncToLLVMFuncOpConversionPattern(tc, sigPatterns);
                // Only the patterns for `eco.global` and `eco.type_table` act here. This set also holds those for
                // `eco.type_id` and for loads and stores of globals, which are legal in this stage.
                populateEcoGlobalPatterns(tc, sigPatterns);
            };

            const char *parEnv0 = ::getenv("ECO_ECO2LLVM_PARALLEL");
            const bool shardStage0 =
                ctx->isMultithreadingEnabled() &&
                !(parEnv0 && parEnv0[0] == '0' && parEnv0[1] == '\0');

            ConversionTarget sigTarget(*ctx);
            buildSigTarget(sigTarget);
            RewritePatternSet sigPatterns(ctx);
            buildSigPatterns(typeConverter, sigPatterns);
            FrozenRewritePatternSet sigFrozen(std::move(sigPatterns));

            if (!shardStage0) {
                if (failed(applyFullConversion(module, sigTarget, sigFrozen))) {
                    signalPassFailure();
                    return;
                }
            } else {
                // The conversion driver visits every op of every body, although only the functions change, so the
                // module is divided for it.
                //  1. The kernel functions, whose pattern uses the symbol cache, and `eco.global` and
                //     `eco.type_table`, whose patterns use the module, are converted in place, serially.
                //  2. Runs of consecutive top-level ops are moved into modules of their own, the shards, which are
                //     converted in parallel. The patterns for the functions that are left need nothing from the rest
                //     of the module.
                //  3. The ops are moved back in their original order, even if a shard failed.
                SmallVector<Operation *> serialOps;
                for (Operation &op : *module.getBody()) {
                    if (auto f = dyn_cast<func::FuncOp>(op)) {
                        if (f->hasAttr("is_kernel"))
                            serialOps.push_back(&op);
                    } else if (isa<eco::GlobalOp, eco::TypeTableOp>(op)) {
                        serialOps.push_back(&op);
                    }
                }
                if (!serialOps.empty() &&
                    failed(applyFullConversion(serialOps, sigTarget,
                                               sigFrozen))) {
                    signalPassFailure();
                    return;
                }

                auto &topOps = module.getBody()->getOperations();
                const size_t nTop = topOps.size();
                const size_t nShards = std::max<size_t>(
                    1, std::min<size_t>(8 * ctx->getNumThreads(), nTop / 64));
                SmallVector<OwningOpRef<ModuleOp>> shards;
                shards.reserve(nShards);
                for (size_t k = 0; k < nShards; ++k) {
                    size_t len = nTop * (k + 1) / nShards - nTop * k / nShards;
                    OwningOpRef<ModuleOp> shard = ModuleOp::create(module.getLoc());
                    auto first = topOps.begin();
                    auto last = std::next(first, len);
                    shard->getBody()->getOperations().splice(
                        shard->getBody()->end(), topOps, first, last);
                    shards.push_back(std::move(shard));
                }
                std::atomic<bool> shardFailed{false};
                mlir::parallelFor(ctx, 0, nShards, [&](size_t k) {
                    EcoTypeConverter tc(ctx);
                    ConversionTarget target(*ctx);
                    buildSigTarget(target);
                    RewritePatternSet patterns(ctx);
                    buildSigPatterns(tc, patterns);
                    if (failed(applyFullConversion(*shards[k], target,
                                                   std::move(patterns))))
                        shardFailed = true;
                });
                for (auto &shard : shards)
                    topOps.splice(topOps.end(),
                                  shard->getBody()->getOperations());
                if (shardFailed) {
                    signalPassFailure();
                    return;
                }
            }
        }

        // Lookups made so far may have filled the cache with `func.func`s that Stage 0 erased. The next lookup fills
        // it again from the converted module.
        runtime.symCache.clear();

        ecoStageReport("2. stage0 signature + module conversion");

        // Pre-materialization. `bodyFuncs` is filled first, so that Stage 2 does not visit the functions made here,
        // which need no conversion.
        SmallVector<LLVM::LLVMFuncOp> bodyFuncs;
        for (LLVM::LLVMFuncOp func : module.getOps<LLVM::LLVMFuncOp>())
            bodyFuncs.push_back(func);
        {
            OpBuilder preBuilder(ctx);
            // This declares every runtime function that has a `getOrCreateX` member in `EcoRuntime`. The end of the
            // pass erases those that are not used.
            runtime.materializeAllRuntimeDecls(preBuilder);
            ecoStageReport("2b.0 runtime decls");
            // The ops that need symbols are found in parallel. What to make for them is decided serially, in the
            // order of `demand`, so that the output does not depend on thread timing.
            std::vector<PreMatDemand> demand;
            collectPreMatDemand(ctx, bodyFuncs, demand);
            ecoStageReport("2b.1 demand collection");
            // With `deferBodies`, the serial part decides which symbols to make, their names and their order, and
            // leaves most of the building for later. String-literal globals are inserted at once, and the jobs that
            // fill them go to `bodies`. Most other ops are logged in `topLog`, either already built or as a job
            // that builds them detached. The jobs then run in parallel, with `runtime` frozen so that one that
            // tries to create a symbol fails an assertion. Inserting the logged ops at the start of the module in
            // log order gives them the order that building each at once would have given.
            std::vector<std::function<void()>> bodies;
            std::vector<EcoRuntime::TopLevelEntry> topLog;
            const char *defEnv = ::getenv("ECO_PREMAT_PARALLEL");
            const bool deferBodies =
                ctx->isMultithreadingEnabled() &&
                !(defEnv && defEnv[0] == '0' && defEnv[1] == '\0');
            if (deferBodies) {
                runtime.deferredBodies = &bodies;
                runtime.topLog = &topLog;
            }
            preMaterializeStringLiterals(preBuilder, runtime, demand);
            ecoStageReport("2b.2 string literals");
            preMaterializeStringCases(preBuilder, runtime, demand);
            ecoStageReport("2b.3 string cases");
            preMaterializeClosureArtifacts(preBuilder, runtime, &typeConverter,
                                           demand);
            ecoStageReport("2b.4 closure artifacts (plan)");
            runtime.deferredBodies = nullptr;
            runtime.topLog = nullptr;
            buildLoggedArtifacts(runtime, bodies, topLog);
            ecoStageReport("2b.5 artifacts built (parallel) + inserted");
        }
        // From here until the epilogue, creating a symbol that pre-materialization missed fails an assertion. In a
        // build without assertions it could be a data race.
        runtime.freeze();
        ecoStageReport("2b. pre-materialization");

        //===--------------------------------------------------------------===//
        // Stage 2: per-function body conversion.
        //===--------------------------------------------------------------===//
        // `convertChunk` converts the functions of `chunk` one after another and stops at the first failure. It may
        // run on several threads at once. The calls share `runtime`, which is frozen. The converter and the
        // `EcoCFContext` change during a conversion, so each call makes its own. It also makes its own target, which
        // refers to the converter, and its own patterns, which refer to both. Functions of a chunk share the
        // `EcoCFContext`, which is safe because they are converted in turn.
        auto convertChunk =
            [&](llvm::ArrayRef<LLVM::LLVMFuncOp> chunk) -> LogicalResult {
            EcoTypeConverter tc(ctx);
            EcoCFContext cf;
            cf.clear();

            ConversionTarget bodyTarget(*ctx);
            bodyTarget.addLegalDialect<LLVM::LLVMDialect>();
            bodyTarget.addLegalDialect<cf::ControlFlowDialect>();
            bodyTarget.addLegalOp<ModuleOp>();
            bodyTarget.addLegalOp<UnrealizedConversionCastOp>();
            bodyTarget.addDynamicallyLegalDialect<arith::ArithDialect>(
                [](Operation *op) {
                    for (auto operand : op->getOperands())
                        if (isa<eco::ValueType>(operand.getType())) return false;
                    for (auto result : op->getResults())
                        if (isa<eco::ValueType>(result.getType())) return false;
                    return true;
                });
            bodyTarget.addDynamicallyLegalDialect<cf::ControlFlowDialect>(
                [](Operation *op) {
                    for (auto operand : op->getOperands())
                        if (isa<eco::ValueType>(operand.getType())) return false;
                    for (auto result : op->getResults())
                        if (isa<eco::ValueType>(result.getType())) return false;
                    if (auto branchOp = dyn_cast<BranchOpInterface>(op)) {
                        for (auto sIdx : llvm::seq<unsigned>(0, op->getNumSuccessors())) {
                            Block *successor = op->getSuccessor(sIdx);
                            for (auto arg : successor->getArguments())
                                if (isa<eco::ValueType>(arg.getType())) return false;
                        }
                    }
                    return true;
                });
            bodyTarget.addIllegalOp<func::FuncOp>();
            bodyTarget.addIllegalOp<func::CallOp>();
            bodyTarget.addIllegalOp<func::ReturnOp>();
            bodyTarget.addIllegalDialect<EcoDialect>();
            bodyTarget.addDynamicallyLegalOp<CaseOp>([](CaseOp op) {
                if (op->getParentOfType<scf::IfOp>() ||
                    op->getParentOfType<scf::IndexSwitchOp>() ||
                    op->getParentOfType<scf::WhileOp>())
                    return true;
                return false;
            });
            bodyTarget.addDynamicallyLegalOp<ReturnOp>([](ReturnOp op) {
                if (auto caseOp = op->getParentOfType<CaseOp>()) {
                    if (caseOp->getParentOfType<scf::IfOp>() ||
                        caseOp->getParentOfType<scf::IndexSwitchOp>() ||
                        caseOp->getParentOfType<scf::WhileOp>())
                        return true;
                }
                return false;
            });

            RewritePatternSet bodyPatterns(ctx);
            populateFuncToLLVMConversionPatterns(tc, bodyPatterns);
            populateCallOpTypeConversionPattern(bodyPatterns, tc);
            populateBranchOpInterfaceTypeConversionPattern(bodyPatterns, tc);
            scf::populateSCFStructuralTypeConversionsAndLegality(tc, bodyPatterns,
                                                                 bodyTarget);
            bodyTarget.addIllegalDialect<scf::SCFDialect>();
            bodyTarget.addDynamicallyLegalOp<scf::IndexSwitchOp>(
                [](scf::IndexSwitchOp op) {
                    for (Type t : op.getResultTypes())
                        if (isa<eco::ValueType>(t)) return false;
                    return true;
                });
            // A yield of an `!eco.value` or a span cursor must be rewritten. A loop can carry a cursor, which the
            // structural conversion turns into an LLVM struct.
            bodyTarget.addDynamicallyLegalOp<scf::YieldOp>([](scf::YieldOp op) {
                for (Value operand : op.getOperands())
                    if (isa<eco::ValueType, eco::SpanCursorType>(operand.getType())) return false;
                return true;
            });
            populateSCFToControlFlowConversionPatterns(bodyPatterns);
            bodyPatterns.add<SelectOpTypeConversion>(tc, ctx);
            bodyPatterns.add<IndexSwitchOpTypeConversion>(tc, ctx);
            bodyPatterns.add<YieldOpTypeConversion>(tc, ctx);
            populateEcoTypePatterns(tc, bodyPatterns, runtime);
            populateEcoHeapPatterns(tc, bodyPatterns, runtime);
            populateEcoClosurePatterns(tc, bodyPatterns, runtime);
            populateEcoValueAggPatterns(tc, bodyPatterns, runtime);
            populateEcoControlFlowPatterns(tc, bodyPatterns, runtime, cf);
            populateEcoArithPatterns(tc, bodyPatterns);
            populateEcoArithPatternsWithRuntime(tc, bodyPatterns, runtime);
            populateEcoGlobalPatterns(tc, bodyPatterns);
            populateEcoErrorDebugPatterns(tc, bodyPatterns, runtime);
            FrozenRewritePatternSet bodyFrozen(std::move(bodyPatterns));

            for (LLVM::LLVMFuncOp func : chunk)
                if (failed(applyFullConversion(func, bodyTarget, bodyFrozen)))
                    return failure();
            return success();
        };

        const char *parEnv = ::getenv("ECO_ECO2LLVM_PARALLEL");
        const bool forceSerial = parEnv && parEnv[0] == '0' && parEnv[1] == '\0';
        const bool runParallel = ctx->isMultithreadingEnabled() && !forceSerial;
        if (!runParallel) {
            if (failed(convertChunk(bodyFuncs))) {
                signalPassFailure();
                return;
            }
        } else {
            // At most 8 chunks per thread, with equal numbers of functions to within one. Function sizes vary, so a
            // thread whose chunks are cheap can take more of them.
            unsigned numChunks =
                std::max(1u, 8 * ctx->getThreadPool().getMaxConcurrency());
            numChunks = std::min<unsigned>(numChunks, (unsigned)bodyFuncs.size());
            SmallVector<llvm::ArrayRef<LLVM::LLVMFuncOp>> chunks;
            if (numChunks <= 1) {
                chunks.push_back(llvm::ArrayRef<LLVM::LLVMFuncOp>(bodyFuncs));
            } else {
                size_t base = bodyFuncs.size() / numChunks;
                size_t rem = bodyFuncs.size() % numChunks;
                size_t offset = 0;
                for (unsigned i = 0; i < numChunks; ++i) {
                    size_t len = base + (i < rem ? 1u : 0u);
                    chunks.push_back(
                        llvm::ArrayRef<LLVM::LLVMFuncOp>(bodyFuncs)
                            .slice(offset, len));
                    offset += len;
                }
            }
            if (failed(failableParallelForEach(ctx, chunks, convertChunk))) {
                signalPassFailure();
                return;
            }
        }
        ecoStageReport("3. stage2 per-function body conversion");

        // The epilogue creates symbols, on this thread.
        runtime.frozen = false;

        sortEvalLayoutsFirst(module);

        // The function definitions are processed in parallel below, and that work must not add to the module. So
        // the symbols it needs that do not exist yet are made first: the slots of string literals and the
        // declarations of the runtime functions that fill them, the declaration of `eco_caf_promote`, and the
        // initialized flags of scalar CAFs. A CAF is a constant defined at top level, compiled to a function
        // without parameters that keeps its value in a slot; a scalar one is an unboxed Int, Float or Char.
        llvm::StringSet<> strLitSlots;
        materializeStringLiteralSlots(module, strLitSlots);

        SmallVector<LLVM::LLVMFuncOp> epiFuncs;
        for (LLVM::LLVMFuncOp func : module.getOps<LLVM::LLVMFuncOp>())
            if (!func.isExternal())
                epiFuncs.push_back(func);
        auto wantsCafGuard = [&](LLVM::LLVMFuncOp func) {
            return !cafMemoFuncs.empty() &&
                   cafMemoFuncs.contains(func.getSymName()) &&
                   !shadowRootFuncs.contains(func.getSymName());
        };
        // Only the guard of a CAF that returns a pointer calls `eco_caf_promote`.
        for (LLVM::LLVMFuncOp func : epiFuncs)
            if (wantsCafGuard(func) && !isScalarCafType(func.getFunctionType().getReturnType())) {
                declareCafPromote(module, func.getLoc());
                break;
            }
        materializeScalarCafFlags(module, cafMemoFuncs);
        std::atomic<bool> epiFailed{false};
        auto epilogue = [&](LLVM::LLVMFuncOp func) {
            if (!func.getGarbageCollector())
                func.setGarbageCollector("eco-gc");
            // A CAF marked `eco.shadow_roots` gets no guard, so its body runs at each call.
            if (wantsCafGuard(func)) {
                bool promoteDeclared = true; // declared above
                if (failed(installCafMemoGuard(func, promoteDeclared))) {
                    epiFailed = true;
                    return;
                }
            }
            // With this on, a call of a CAF is made only if the CAF's slot is 0 or, for a scalar CAF, its flag is.
            if (!cafMemoFuncs.empty() && cafCallerFastEnabled()) {
                rewriteCafCallSitesFast(func, cafMemoFuncs);
            }
            // A use of a string literal that has a slot reads the slot, and calls the runtime only if the slot is 0.
            rewriteStringLiteralCallSitesFast(func, strLitSlots);
        };
        eco::forEachChunk(ctx, epiFuncs.size(), [&](size_t lo, size_t hi) {
            for (size_t i = lo; i < hi; ++i)
                epilogue(epiFuncs[i]);
        });
        // The runtime functions that the frames call were declared by `materializeAllRuntimeDecls`, so this adds no
        // declaration.
        if (!shadowRootFuncs.empty()) {
            for (LLVM::LLVMFuncOp func : epiFuncs) {
                if (!shadowRootFuncs.contains(func.getSymName()))
                    continue;
                OpBuilder builder(func.getContext());
                auto frame = installShadowRootPrologue(func, builder, runtime);
                if (frame.basePtr) {
                    for (auto &entry : frame.slotForArg)
                        rewriteUsesViaShadowSlot(frame, entry.first, builder);
                    emitShadowRootEpilogues(frame, func, builder, runtime);
                }
            }
        }
        if (epiFailed) {
            signalPassFailure();
            return;
        }

        ecoStageReport("4. GC-strategy + shadow-root walks");

        if (part) {
            part->hasMain = hasMain;
            part->flagsType = programFlagsType;
            part->flagsDesc = programFlagsDesc;
        } else {
            createGlobalRootInitFunction(module, runtime);
            if (hasMain) createProgramInfo(module, programFlagsType, programFlagsDesc);
        }

        eraseUnusedDeclarations(module);
        // This also covers `createProgramInfo` and the erasure above.
        ecoStageReport("5. createGlobalRootInitFunction");
    }
};

} // namespace

//===----------------------------------------------------------------------===//
// Pass Registration
//===----------------------------------------------------------------------===//

std::unique_ptr<Pass> eco::createEcoToLLVMPass(PartProducts *part) {
    return std::make_unique<EcoToLLVMPass>(part);
}

LogicalResult eco::linkProgramParts(ModuleOp module, ArrayRef<PartProducts> parts, symscan::ProgramScan &scan) {
    MLIRContext *ctx = module.getContext();
    OpBuilder builder(ctx);

    // The parts' tables are each in key order. Sorting them together, stably, gives the order of the whole program.
    std::vector<const PartProducts::TypeDesc *> descs;
    for (const PartProducts &p : parts)
        for (const PartProducts::TypeDesc &d : p.typeDescs)
            descs.push_back(&d);
    if (!descs.empty()) {
        llvm::stable_sort(descs, [](const auto *a, const auto *b) { return a->key < b->key; });
        std::vector<std::string> names;
        for (const PartProducts::TypeDesc *d : descs)
            names.push_back(d->name);
        Operation *last = module.lookupSymbol(names.back());
        if (!last)
            return module.emitError("no type descriptor ") << names.back();
        builder.setInsertionPointAfter(last);
        createTypeRoots(builder, module.lookupSymbol(names.front())->getLoc(), names);
    }

    EcoRuntime runtime(module);
    runtime.scan = &scan;
    for (const PartProducts &p : parts) {
        for (const auto &c : p.leastCaptured) {
            auto [it, inserted] = runtime.minCaptured.try_emplace(c.getKey(), c.getValue());
            if (!inserted)
                it->second = std::min(it->second, c.getValue());
        }
    }
    std::vector<const PartProducts::Descriptor *> evalDescs;
    llvm::StringMap<const PartProducts::Descriptor *> byName;
    for (const PartProducts &p : parts)
        for (const PartProducts::Descriptor &d : p.descriptors) {
            auto [it, inserted] = byName.try_emplace(d.name, &d);
            if (inserted)
                evalDescs.push_back(&d);
            else if (!(*it->second == d))
                return module.emitError("two parts of the program disagree about ") << d.name;
        }
    {
        std::vector<std::function<void()>> bodies;
        std::vector<EcoRuntime::TopLevelEntry> topLog;
        runtime.ensureSymCache();
        runtime.deferredBodies = &bodies;
        runtime.topLog = &topLog;
        remakeEvalDescs(builder, runtime, evalDescs);
        runtime.deferredBodies = nullptr;
        runtime.topLog = nullptr;
        buildLoggedArtifacts(runtime, bodies, topLog);
    }
    for (LLVM::LLVMFuncOp f : module.getOps<LLVM::LLVMFuncOp>())
        if (!f.isExternal() && !f.getGarbageCollector())
            f.setGarbageCollector("eco-gc");
    sortEvalLayoutsFirst(module);

    createGlobalRootInitFunction(module, runtime);
    for (const PartProducts &p : parts)
        if (p.hasMain)
            createProgramInfo(module, p.flagsType, p.flagsDesc);

    // The descriptors were made again, so the scans from the parts are of others.
    for (const PartProducts::Descriptor *d : evalDescs)
        scan.symbols.erase(StringAttr::get(ctx, d->name));
    symscan::completeScan(module, scan);

    // As `eraseUnusedDeclarations` does, but from the scans.
    llvm::DenseSet<StringAttr> used;
    auto use = [&](const symscan::SymbolScan &s) {
        for (const symscan::Ref &r : s.refs)
            used.insert(s.names[r.name]);
    };
    for (auto &s : scan.symbols)
        use(s.second);
    for (const symscan::SymbolScan &s : scan.others)
        use(s);
    for (LLVM::LLVMFuncOp f : llvm::make_early_inc_range(module.getOps<LLVM::LLVMFuncOp>()))
        if (!scan.defines(f.getSymNameAttr()) && !used.contains(f.getSymNameAttr())) {
            if (scan.bodies)
                scan.bodies->forget(f);
            f.erase();
        }
    return success();
}

std::unique_ptr<TypeConverter> eco::createEcoToLLVMTypeConverter(MLIRContext *ctx) {
    return std::make_unique<EcoTypeConverter>(ctx);
}

void eco::registerEcoPasses() {
    PassRegistration<EcoToLLVMPass>();
}
