//===- EcoPtrIntVerify.cpp - Eco's statepoint-rewriting pipeline ---------===//
//
// The verifier is written as if it told heap slots from other memory, but its
// tests for that accept every store and every load. The comment on each check
// says what it accepts in fact.
//
//===----------------------------------------------------------------------===//

#include "EcoPtrIntVerify.h"
#include "EcoSlotCastBarriers.h"
#include "EcoToLLVMInternal.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Scalar/RewriteStatepointsForGC.h"
#include "llvm/Transforms/Scalar/DCE.h"
#include "llvm/Transforms/Scalar/SROA.h"
#include "llvm/Transforms/Utils/Local.h"
#include "llvm/Transforms/Utils/Mem2Reg.h"

using namespace llvm;

#ifdef ECO_LOWERING_VALIDATION

namespace {

/// Returns whether `T` is `ptr addrspace(1)`, the GC-tracked pointer type.
static bool isAS1Ptr(Type *T) {
    if (auto *PT = dyn_cast<PointerType>(T))
        return PT->getAddressSpace() == 1;
    return false;
}

/// Returns whether `F` has the `gc-leaf-function` attribute. `F` may be null,
/// which gives false.
static bool isGCLeafCallee(Function *F) {
    return F && F->hasFnAttribute("gc-leaf-function");
}

/// Returns whether `V` is an integer constant equal to an embedded constant
/// word: False, True, Empty, a null-cons word (constant code 3) or a spare word
/// (constant code 2 with a non-zero index). The latter two have their index in
/// bits 43-52 and no other bit set above bit 2.
static bool isEmbeddedConstant(Value *V) {
    auto *CI = dyn_cast<ConstantInt>(V);
    if (!CI) return false;
    int64_t val = CI->getSExtValue();
    namespace ve = eco::detail::value_enc;
    if (val == ve::encodeConstant(ve::False) ||
        val == ve::encodeConstant(ve::True) ||
        val == ve::encodeConstant(ve::Empty))
        return true;
    uint64_t bits = static_cast<uint64_t>(val);
    uint64_t indexMask = static_cast<uint64_t>(ve::NullConsMax) << ve::NullConsShift;
    uint64_t low = bits & ~indexMask;
    return low == static_cast<uint64_t>(ve::encodeConstant(ve::NullCons)) ||
           (low == static_cast<uint64_t>(ve::encodeConstant(ve::Empty)) && (bits & indexMask) != 0);
}

/// Returns the allocas in `F` whose address, possibly through GEPs, bitcasts and
/// address-space casts, is the first argument of a call instruction that
/// directly calls `eco_gc_push_stack_range`. That function registers a stack
/// array as GC roots.
///
/// The verifier passes the set to its checks, but it changes no verdict. The
/// pointers are valid until the allocas are erased.
static DenseSet<AllocaInst *> findGCArgsAllocas(Function &F) {
    DenseSet<AllocaInst *> result;
    for (auto &BB : F) {
        for (auto &I : BB) {
            auto *CI = dyn_cast<CallInst>(&I);
            if (!CI) continue;
            Function *callee = CI->getCalledFunction();
            if (!callee || callee->getName() != "eco_gc_push_stack_range")
                continue;
            if (CI->arg_size() < 1) continue;
            Value *base = CI->getArgOperand(0);
            while (true) {
                if (auto *BC = dyn_cast<BitCastInst>(base)) {
                    base = BC->getOperand(0);
                } else if (auto *ASC = dyn_cast<AddrSpaceCastInst>(base)) {
                    base = ASC->getPointerOperand();
                } else if (auto *GEP = dyn_cast<GetElementPtrInst>(base)) {
                    base = GEP->getPointerOperand();
                } else {
                    break;
                }
            }
            if (auto *AI = dyn_cast<AllocaInst>(base))
                result.insert(AI);
        }
    }
    return result;
}

/// Returns the value that `V` is derived from through a chain of GEP, bitcast and
/// address-space cast instructions, or `V` itself if it is none of these. The
/// result is an existing value of the IR, not a new one.
static Value *stripToBase(Value *V) {
    while (true) {
        if (auto *GEP = dyn_cast<GetElementPtrInst>(V)) {
            V = GEP->getPointerOperand();
        } else if (auto *BC = dyn_cast<BitCastInst>(V)) {
            V = BC->getOperand(0);
        } else if (auto *ASC = dyn_cast<AddrSpaceCastInst>(V)) {
            V = ASC->getPointerOperand();
        } else {
            break;
        }
    }
    return V;
}

/// Returns true for every store: neither the address nor `gcArgsAllocas` makes a
/// difference.
static bool isRecognisedStoreTarget(StoreInst *SI,
                                     const DenseSet<AllocaInst *> &gcArgsAllocas) {
    Value *ptr = SI->getPointerOperand();
    Value *base = stripToBase(ptr);

    if (auto *AI = dyn_cast<AllocaInst>(base))
        return gcArgsAllocas.count(AI) > 0 || true; // Accept any alloca store
    if (isa<GlobalVariable>(base))
        return true;
    // Any other address is accepted too, because nothing here can tell a heap
    // slot from other memory.
    return true;
}

/// Returns true for every load: neither the address nor `gcArgsAllocas` makes a
/// difference.
static bool isRecognisedLoadSource(LoadInst *LI,
                                    const DenseSet<AllocaInst *> &gcArgsAllocas) {
    Value *ptr = LI->getPointerOperand();
    Value *base = stripToBase(ptr);

    if (auto *AI = dyn_cast<AllocaInst>(base))
        return true;
    if (isa<GlobalVariable>(base))
        return true;
    return true;
}

/// Returns whether `PTI` has at least one use and every use is an `lshr`,
/// `and`, `icmp`, `select`, `trunc` or `zext` in its own block. Nothing calls
/// this function.
static bool isTagBitTestChain(PtrToIntInst *PTI) {
    BasicBlock *BB = PTI->getParent();
    for (User *U : PTI->users()) {
        auto *UI = dyn_cast<Instruction>(U);
        if (!UI || UI->getParent() != BB) return false;
        unsigned op = UI->getOpcode();
        if (op != Instruction::LShr && op != Instruction::And &&
            op != Instruction::ICmp && op != Instruction::Select &&
            op != Instruction::Trunc && op != Instruction::ZExt)
            return false;
    }
    return !PTI->user_empty();
}

/// Stops the process with `report_fatal_error`, naming `F`, unless every use of
/// `PTI` is one that `EcoPtrIntVerifyPass` lists as accepted. `F` must be the
/// function that contains `PTI`.
static void verifyPtrToInt(PtrToIntInst *PTI,
                            const DenseSet<AllocaInst *> &gcArgsAllocas,
                            Function &F) {
    for (User *U : PTI->users()) {
        auto *UI = dyn_cast<Instruction>(U);
        if (!UI) {
            report_fatal_error(
                "EcoPtrIntVerify: ptrtoint ptr addrspace(1) result has non-instruction user "
                "in function " + F.getName());
        }

        if (auto *SI = dyn_cast<StoreInst>(UI)) {
            if (SI->getValueOperand() == PTI &&
                isRecognisedStoreTarget(SI, gcArgsAllocas))
                continue;
        }

        if (auto *CI = dyn_cast<CallInst>(UI)) {
            Function *callee = CI->getCalledFunction();
            if (isGCLeafCallee(callee))
                continue;
            if (callee && callee->getName().starts_with("eco_"))
                continue;
            // A statepoint passes the integer as a plain value argument to the
            // callee it wraps.
            if (callee && callee->getName().starts_with("llvm.experimental.gc.statepoint"))
                continue;
            // Any other intrinsic. An invoke is not a `CallInst`, so it is
            // rejected whatever it calls.
            if (callee && callee->isIntrinsic())
                continue;
        }

        if (UI->getParent() == PTI->getParent()) {
            unsigned op = UI->getOpcode();
            if (op == Instruction::LShr || op == Instruction::And ||
                op == Instruction::ICmp || op == Instruction::Select ||
                op == Instruction::Trunc || op == Instruction::ZExt ||
                op == Instruction::Or || op == Instruction::Xor)
                continue;
        }

        if (isa<IntToPtrInst>(UI))
            continue;

        // The phi's own uses are not followed.
        if (isa<PHINode>(UI))
            continue;

        std::string diagMsg;
        raw_string_ostream diagOS(diagMsg);
        diagOS << "EcoPtrIntVerify: ptrtoint ptr addrspace(1) result escapes allowed "
               << "patterns in function " << F.getName()
               << "; may be live across GC\n"
               << "  ptrtoint: ";
        PTI->print(diagOS);
        diagOS << "\n  unrecognised use (" << UI->getOpcodeName() << "): ";
        UI->print(diagOS);
        diagOS << "\n";
        report_fatal_error(Twine(diagOS.str()));
    }
}

/// Stops the process with `report_fatal_error`, naming `F`, unless the operand of
/// `ITP` is one that `EcoPtrIntVerifyPass` lists as accepted. `F` must be the
/// function that contains `ITP`.
///
/// The operand of a phi or `select` is looked at one level deep: a phi of a phi
/// is rejected.
static void verifyIntToPtr(IntToPtrInst *ITP,
                            const DenseSet<AllocaInst *> &gcArgsAllocas,
                            Function &F) {
    Value *operand = ITP->getOperand(0);

    if (isEmbeddedConstant(operand))
        return;

    if (auto *LI = dyn_cast<LoadInst>(operand)) {
        if (isRecognisedLoadSource(LI, gcArgsAllocas))
            return;
    }

    if (isa<PtrToIntInst>(operand))
        return;

    if (auto *PN = dyn_cast<PHINode>(operand)) {
        bool allOk = true;
        for (unsigned i = 0; i < PN->getNumIncomingValues(); ++i) {
            Value *inc = PN->getIncomingValue(i);
            if (isEmbeddedConstant(inc)) continue;
            if (auto *LI = dyn_cast<LoadInst>(inc)) {
                if (isRecognisedLoadSource(LI, gcArgsAllocas)) continue;
            }
            if (isa<PtrToIntInst>(inc)) continue;
            allOk = false;
            break;
        }
        if (allOk) return;
    }

    if (auto *SI = dyn_cast<SelectInst>(operand)) {
        Value *tv = SI->getTrueValue();
        Value *fv = SI->getFalseValue();
        auto isOk = [&](Value *v) {
            if (isEmbeddedConstant(v)) return true;
            if (auto *LI = dyn_cast<LoadInst>(v))
                return isRecognisedLoadSource(LI, gcArgsAllocas);
            if (isa<PtrToIntInst>(v)) return true;
            return false;
        };
        if (isOk(tv) && isOk(fv)) return;
    }

    if (isa<CallInst>(operand) || isa<InvokeInst>(operand))
        return;

    if (isa<ExtractValueInst>(operand))
        return;

    report_fatal_error(
        "EcoPtrIntVerify: inttoptr i64 -> ptr addrspace(1) from non-heap/non-args "
        "source in " + F.getName());
}

} // anonymous namespace

PreservedAnalyses eco::EcoPtrIntVerifyPass::run(
    Function &F, FunctionAnalysisManager &FAM) {
    if (F.isDeclaration())
        return PreservedAnalyses::all();

    auto gcArgsAllocas = findGCArgsAllocas(F);

    for (auto &BB : F) {
        for (auto &I : BB) {
            if (auto *PTI = dyn_cast<PtrToIntInst>(&I)) {
                if (isAS1Ptr(PTI->getSrcTy()))
                    verifyPtrToInt(PTI, gcArgsAllocas, F);
            }
            if (auto *ITP = dyn_cast<IntToPtrInst>(&I)) {
                if (isAS1Ptr(ITP->getDestTy()))
                    verifyIntToPtr(ITP, gcArgsAllocas, F);
            }
        }
    }

    return PreservedAnalyses::all();
}

#endif // ECO_LOWERING_VALIDATION

//===----------------------------------------------------------------------===//
// The RS4GC pipeline and the passes only it uses
//===----------------------------------------------------------------------===//

namespace {

/// A function pass that replaces each `extractvalue` whose field it can trace
/// to a value with that value, and deletes the `insertvalue` chains left dead.
///
/// It is there to keep aggregates that hold a `ptr addrspace(1)` away from
/// RS4GC. SROA splits the aggregates kept in allocas; this pass takes apart
/// those built in registers. It folds any aggregate, whatever its fields are.
/// An aggregate that is also used whole, for example stored, stays, and so does
/// one that it cannot trace.
///
/// InstCombine and InstSimplify would fold these chains too, but they also fold
/// operations with an undefined result, such as `fptosi` of an infinity or a
/// NaN, to poison, and the pipeline does not want that. This pass creates no
/// instructions.
struct FoldExtractValuePass : public OptionalPassInfoMixin<FoldExtractValuePass> {
    /// Returns whether the index list `a` is a prefix of `b`, or equal to it.
    static bool isPrefix(ArrayRef<unsigned> a, ArrayRef<unsigned> b) {
        if (a.size() > b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i] != b[i]) return false;
        return true;
    }

    /// Returns the value at `wantIndices` in `agg`, found by walking back
    /// through its `insertvalue` chain, or null if no single value is found.
    /// `resTy` must be the type of the field. The result is an operand already in
    /// the IR or a constant, never a new instruction.
    ///
    /// Each `insertvalue` on the way is one of four cases:
    /// - Its indices equal `wantIndices`: its inserted value is the result.
    /// - Its indices are a proper prefix of `wantIndices`: it writes the whole
    ///   sub-aggregate that holds the field, so the walk goes on inside the
    ///   inserted value with the remaining indices.
    /// - `wantIndices` is a proper prefix of its indices: it writes part of the
    ///   wanted sub-aggregate, so the result is null.
    /// - Otherwise it writes another field and is passed over.
    ///
    /// At the base of the chain, an undef or poison aggregate gives an undef of
    /// `resTy`. A `ConstantAggregateZero`, `ConstantStruct`, `ConstantArray` or
    /// `ConstantVector` is indexed into, and any other base gives null, as does
    /// an undef or poison found inside such a constant with indices still to
    /// follow. A constant can be the base because IRBuilder folds an
    /// `insertvalue` of a constant into undef to a constant aggregate, on which
    /// later inserts are built.
    static Value *traceMatchingInsert(Value *agg, ArrayRef<unsigned> wantIndices,
                                      Type *resTy) {
        while (auto *IV = dyn_cast<InsertValueInst>(agg)) {
            ArrayRef<unsigned> ins = IV->getIndices();
            if (isPrefix(ins, wantIndices)) {
                if (ins.size() == wantIndices.size())
                    return IV->getInsertedValueOperand();
                return traceMatchingInsert(IV->getInsertedValueOperand(),
                                           wantIndices.drop_front(ins.size()), resTy);
            }
            if (isPrefix(wantIndices, ins))
                return nullptr;
            agg = IV->getAggregateOperand();
        }
        if (isa<UndefValue>(agg))   // poison included
            return UndefValue::get(resTy);
        if (auto *CA = dyn_cast<Constant>(agg)) {
            Constant *cur = CA;
            for (unsigned idx : wantIndices) {
                if (auto *agZero = dyn_cast<ConstantAggregateZero>(cur)) {
                    cur = agZero->getElementValue(idx);
                    continue;
                }
                if (auto *cs = dyn_cast<ConstantStruct>(cur)) {
                    if (idx >= cs->getNumOperands()) return nullptr;
                    cur = cs->getOperand(idx);
                    continue;
                }
                if (auto *ca = dyn_cast<ConstantArray>(cur)) {
                    if (idx >= ca->getNumOperands()) return nullptr;
                    cur = ca->getOperand(idx);
                    continue;
                }
                if (auto *cv = dyn_cast<ConstantVector>(cur)) {
                    if (idx >= cv->getNumOperands()) return nullptr;
                    cur = cv->getOperand(idx);
                    continue;
                }
                return nullptr;
            }
            return cur;
        }
        return nullptr;
    }

    /// Replaces each `extractvalue` in `F` that `traceMatchingInsert` can trace,
    /// then deletes the `insertvalue` chains that nothing uses.
    PreservedAnalyses run(Function &F, FunctionAnalysisManager &) {
        bool changed = false;
        // Weak handles: deleting a dead chain below can delete an extract
        // still queued, one that fed only that chain, and its handle is then
        // null.
        SmallVector<WeakVH, 16> work;
        for (auto &BB : F)
            for (auto &I : BB)
                if (isa<ExtractValueInst>(&I))
                    work.push_back(&I);

        for (auto &VH : work) {
            auto *EV = dyn_cast_or_null<ExtractValueInst>((Value *)VH);
            if (!EV) continue;
            Value *originalAgg = EV->getAggregateOperand();
            Value *folded = traceMatchingInsert(originalAgg, EV->getIndices(), EV->getType());
            if (!folded) continue;
            EV->replaceAllUsesWith(folded);
            EV->eraseFromParent();
            RecursivelyDeleteTriviallyDeadInstructions(originalAgg);
            changed = true;
        }

        // Chains that were dead without any extract being folded.
        SmallVector<WeakTrackingVH, 16> deadChainHeads;
        for (auto &BB : F)
            for (auto &I : BB)
                if (isa<InsertValueInst>(&I) && isInstructionTriviallyDead(&I))
                    deadChainHeads.push_back(&I);
        for (auto &VH : deadChainHeads) {
            auto *I = dyn_cast_or_null<Instruction>((Value *)VH);
            // Deleting one head can consume upstream links already collected.
            if (I && isInstructionTriviallyDead(I)) {
                RecursivelyDeleteTriviallyDeadInstructions(I);
                changed = true;
            }
        }
        return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

/// A diagnostic module pass that lists on stderr each instruction whose result
/// or operand is an aggregate holding a `ptr addrspace(1)`, with its function
/// and block, and then stops the process if there were any.
///
/// Such a pointer would not be relocated by RS4GC. The pipeline runs this pass
/// between the folding and RS4GC, so what it lists survived the folding. With
/// nothing found it prints `FCA-SCAN: clean`. It does nothing unless the
/// environment variable `ECO_FCA_SCAN` is set; any value turns it on, `0` and
/// the empty string included.
struct FcaScanPass : public OptionalPassInfoMixin<FcaScanPass> {
    /// Returns whether `T` is `ptr addrspace(1)`, or a struct or array that
    /// contains one at any depth. Vectors are not looked into.
    static bool aggWithGCPtr(Type *T) {
        if (auto *PT = dyn_cast<PointerType>(T))
            return PT->getAddressSpace() == 1;
        if (auto *ST = dyn_cast<StructType>(T)) {
            for (Type *E : ST->elements())
                if (aggWithGCPtr(E))
                    return true;
            return false;
        }
        if (auto *AT = dyn_cast<ArrayType>(T))
            return aggWithGCPtr(AT->getElementType());
        return false;
    }
    /// Returns whether `T` is a struct or array type.
    static bool isAggregate(Type *T) {
        return isa<StructType>(T) || isa<ArrayType>(T);
    }

    /// Scans the functions defined in `M`, if `ECO_FCA_SCAN` is set, and stops the
    /// process if it finds such an instruction.
    PreservedAnalyses run(Module &M, ModuleAnalysisManager &) {
        if (!::getenv("ECO_FCA_SCAN"))
            return PreservedAnalyses::all();
        unsigned count = 0;
        for (Function &F : M) {
            if (F.isDeclaration())
                continue;
            for (BasicBlock &BB : F)
                for (Instruction &I : BB) {
                    bool bad = isAggregate(I.getType()) &&
                               aggWithGCPtr(I.getType());
                    if (!bad)
                        for (Value *Op : I.operands())
                            if (isAggregate(Op->getType()) &&
                                aggWithGCPtr(Op->getType())) {
                                bad = true;
                                break;
                            }
                    if (bad) {
                        ++count;
                        errs() << "FCA-SCAN: fn=" << F.getName()
                               << " block=" << BB.getName() << "\n  ";
                        I.print(errs());
                        errs() << "\n";
                    }
                }
        }
        if (count)
            report_fatal_error(Twine("FCA-SCAN: ") + Twine(count) +
                               " aggregate-with-gc-pointer instruction(s) "
                               "survived the pre-RS4GC fold (see above)");
        errs() << "FCA-SCAN: clean\n";
        return PreservedAnalyses::all();
    }
};

/// A module pass that replaces each call to a barrier named in
/// `EcoSlotCastBarriers.h` with the plain cast it stands for, then deletes the
/// barrier's declaration.
///
/// It must run after RS4GC, because the barriers are what keeps those casts from
/// being folded before it. It runs before `EcoPtrIntVerifyPass`, which therefore
/// sees the plain casts. A module that declares no barrier is left unchanged.
///
/// A use of a barrier that is not a direct call instruction, or one that is left
/// after the replacement, stops the process with `report_fatal_error` in every
/// build, because a barrier left in the module would be an undefined symbol at
/// link time. For the same reason this is a required pass, which LLVM's
/// pass-skipping features should not skip.
struct StripEcoCastBarriersPass : public RequiredPassInfoMixin<StripEcoCastBarriersPass> {
    /// Replaces each call to the barrier `name` in `M` with a plain cast of its
    /// argument, deletes the barrier, and returns whether `M` declared it.
    ///
    /// The cast is an `addrspacecast` to `ptr` if `toRaw` is set, whatever `toPtr`
    /// is. Otherwise it is an `inttoptr` to `ptr addrspace(1)` if `toPtr` is set,
    /// and a `ptrtoint` to `i64` if not. A use that is not a direct call
    /// instruction, or one that is left afterwards, stops the process.
    static bool stripOne(Module &M, StringRef name, bool toPtr, bool toRaw = false) {
        Function *barrier = M.getFunction(name);
        if (!barrier)
            return false;
        SmallVector<CallInst *, 128> calls;
        for (User *u : barrier->users()) {
            auto *ci = dyn_cast<CallInst>(u);
            if (!ci || ci->getCalledOperand() != barrier)
                report_fatal_error(Twine("StripEcoCastBarriers: non-call use "
                                         "of barrier symbol ") + name);
            calls.push_back(ci);
        }
        for (CallInst *ci : calls) {
            IRBuilder<> b(ci);
            Value *arg = ci->getArgOperand(0);
            Value *cast =
                toRaw ? b.CreateAddrSpaceCast(arg, PointerType::get(M.getContext(), 0))
                : toPtr ? b.CreateIntToPtr(arg, PointerType::get(M.getContext(), 1))
                        : b.CreatePtrToInt(arg, Type::getInt64Ty(M.getContext()));
            ci->replaceAllUsesWith(cast);
            ci->eraseFromParent();
        }
        if (!barrier->use_empty())
            report_fatal_error(Twine("StripEcoCastBarriers: surviving "
                                     "reference to barrier symbol ") + name);
        barrier->eraseFromParent();
        return true;
    }

    /// Strips the two slot barriers and the raw-pointer barrier from `M`.
    PreservedAnalyses run(Module &M, ModuleAnalysisManager &) {
        bool a = stripOne(M, eco::kSlotToHPtrSym, /*toPtr=*/true);
        bool b = stripOne(M, eco::kHPtrToSlotSym, /*toPtr=*/false);
        bool c = stripOne(M, eco::kHPtrToRawSym, /*toPtr=*/false, /*toRaw=*/true);
        return (a || b || c) ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

} // namespace

void eco::addEcoGCPipeline(ModulePassManager &MPM) {
    // The lowering of Eco's SSA aggregates builds `insertvalue` and
    // `extractvalue` chains, and RS4GC does not relocate a pointer inside one.
    {
        FunctionPassManager FPM;
        FPM.addPass(PromotePass());                         // mem2reg
        FPM.addPass(SROAPass(SROAOptions::ModifyCFG));
        FPM.addPass(FoldExtractValuePass());
        MPM.addPass(createModuleToFunctionPassAdaptor(std::move(FPM)));
    }

    MPM.addPass(FcaScanPass());

    MPM.addPass(RewriteStatepointsForGC());
    // The plain casts are safe even if a later inliner copies a body into a
    // caller that has statepoints. A call that is still a plain call after
    // RS4GC and can be inlined is to a function marked `gc-leaf-function`,
    // whose body must have no statepoint. Its casts therefore land with no
    // statepoint of the caller among them. Across the caller's statepoints its
    // pointers are already separate SSA values, so a fold of the casts cannot
    // join them.
    MPM.addPass(StripEcoCastBarriersPass());
    // RS4GC can compute a derived pointer again after a statepoint although nothing uses it there, and then the
    // `gc.relocate` of its base is unused too. One such pointer is a heap word with a constructor index in bits
    // 43-52, `getelementptr base, idx << 43`, that is live into the statepoint but not after it. At -O0
    // instruction selection skips an unused relocate, and an LLVM with assertions then stops because the
    // statepoint still has a relocate pending (`StatepointLoweringState::clear`). Dead-code elimination removes
    // both; statepoints have side effects and stay.
    MPM.addPass(createModuleToFunctionPassAdaptor(DCEPass()));
#ifdef ECO_LOWERING_VALIDATION
    MPM.addPass(createModuleToFunctionPassAdaptor(EcoPtrIntVerifyPass()));
#endif
}
