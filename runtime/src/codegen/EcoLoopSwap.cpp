//===- EcoLoopSwap.cpp - Loop swapping: the loop plan, sites and entries --===//
//
// See EcoLoopSwap.h. CGEN_109, HEAP_107;
// plans/eco-run-tiering-08x5-loop-swapping.md.
//
//===----------------------------------------------------------------------===//

#include "EcoLoopSwap.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/xxhash.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/Local.h"
#include "llvm/Transforms/Utils/SSAUpdater.h"

#include <algorithm>
#include <functional>

using namespace llvm;

namespace eco {

namespace {

// The call-site attribute that marks a swap call for `checkLoopSwapSites`.
constexpr char kSwapSiteAttr[] = "eco-swap-site";

// Returns null when `v`, a `ptr addrspace(1)`, is a base pointer as RS4GC
// will count it once the backend's marker expansions ran, else what makes it
// a derived one. A base is an argument, a constant, the result of a load, of
// an `inttoptr` or of a call, or a phi or select of bases. Of the marker
// calls (`__eco_*`, expanded into open code before RS4GC) only the slot cast
// and the inline allocations give a base; `__eco_resolve_fwd` and
// `__eco_reresolve_fwd` become one of their operands; any other marker is
// taken as derived. A `getelementptr` (a tagged word, CGEN_092, or a field
// address) is derived: loaded from the transfer area it would look like a
// base to RS4GC in the loop entry.
const char *derivedPointerReason(const Value *v, SmallPtrSetImpl<const Value *> &seen) {
    if (!seen.insert(v).second)
        return nullptr;
    if (isa<Argument>(v) || isa<Constant>(v) || isa<LoadInst>(v) || isa<IntToPtrInst>(v))
        return nullptr;
    if (const auto *cb = dyn_cast<CallBase>(v)) {
        const Function *callee = cb->getCalledFunction();
        if (!callee || !callee->getName().starts_with("__eco_"))
            return nullptr;
        const StringRef n = callee->getName();
        // A slot's word, a fresh object, a list element or tail (each a
        // loaded slot or the result of a runtime call).
        if (n == "__eco_slot_to_hptr" || n == "__eco_alloc_inline" || n == "__eco_alloc_inline_dyn" ||
            n == "__eco_list_cur_inline" || n == "__eco_list_head_inline" ||
            n == "__eco_list_tail_inline")
            return nullptr;
        // The object itself; a cursor's node after a step is its node or a
        // loaded slot.
        if (n == "__eco_resolve_fwd" || n == "__eco_list_step_node_inline")
            return derivedPointerReason(cb->getArgOperand(0), seen);
        if (n == "__eco_reresolve_fwd") {
            if (const char *why = derivedPointerReason(cb->getArgOperand(0), seen))
                return why;
            return derivedPointerReason(cb->getArgOperand(1), seen);
        }
        return "derived GC pointer live-in (marker)";
    }
    if (const auto *phi = dyn_cast<PHINode>(v)) {
        for (const Value *in : phi->incoming_values())
            if (const char *why = derivedPointerReason(in, seen))
                return why;
        return nullptr;
    }
    if (const auto *sel = dyn_cast<SelectInst>(v)) {
        if (const char *why = derivedPointerReason(sel->getTrueValue(), seen))
            return why;
        return derivedPointerReason(sel->getFalseValue(), seen);
    }
    if (isa<GetElementPtrInst>(v))
        return "derived GC pointer live-in (getelementptr)";
    if (const auto *i = dyn_cast<Instruction>(v)) {
        static std::string kinds[Instruction::OtherOpsEnd + 1];
        std::string &k = kinds[std::min<unsigned>(i->getOpcode(), Instruction::OtherOpsEnd)];
        if (k.empty())
            k = std::string("derived GC pointer live-in (") + i->getOpcodeName() + ")";
        return k.c_str();
    }
    return "derived GC pointer live-in (other)";
}

// Returns whether `v`, a raw `ptr`, is the address of stack memory of its own
// function: an alloca, or a `getelementptr`, cast, phi or select over one.
bool isStackAddress(const Value *v, SmallPtrSetImpl<const Value *> &seen) {
    if (!seen.insert(v).second)
        return false;
    if (isa<AllocaInst>(v))
        return true;
    if (const auto *gep = dyn_cast<GetElementPtrInst>(v))
        return isStackAddress(gep->getPointerOperand(), seen);
    if (const auto *cast = dyn_cast<CastInst>(v))
        return isStackAddress(cast->getOperand(0), seen);
    if (const auto *phi = dyn_cast<PHINode>(v)) {
        for (const Value *in : phi->incoming_values())
            if (isStackAddress(in, seen))
                return true;
        return false;
    }
    if (const auto *sel = dyn_cast<SelectInst>(v))
        return isStackAddress(sel->getTrueValue(), seen) || isStackAddress(sel->getFalseValue(), seen);
    return false;
}

// Returns why a value of type `t` cannot travel through the transfer area, or
// null when it can: an integer of at most 64 bits, a float or double, or a
// pointer of address space 0 or 1.
const char *liveInTypeRefusal(const Type *t) {
    if (const auto *it = dyn_cast<IntegerType>(t))
        return it->getBitWidth() <= 64 ? nullptr : "live-in wider than 64 bits";
    if (t->isFloatTy() || t->isDoubleTy())
        return nullptr;
    if (const auto *pt = dyn_cast<PointerType>(t))
        return pt->getAddressSpace() <= 1 ? nullptr : "live-in pointer of another address space";
    if (t->isStructTy())
        return "live-in of struct type";
    return "live-in of array, vector or other type";
}

// Why no loop of `f` can be given a guaranteed tail call of `f`'s own type,
// or null.
const char *functionRefusal(const Function &f) {
    if (f.hasFnAttribute(Attribute::Naked))
        return "naked function";
    if (f.isVarArg())
        return "variadic function";
    for (const Argument &a : f.args())
        if (a.hasInAllocaAttr() || a.hasPreallocatedAttr() || a.hasByValAttr() ||
            a.hasSwiftErrorAttr())
            return "inalloca, preallocated, byval or swifterror parameter";
    for (const BasicBlock &bb : f) {
        if (bb.isEHPad() || isa<InvokeInst>(bb.getTerminator()) ||
            isa<CallBrInst>(bb.getTerminator()) || isa<IndirectBrInst>(bb.getTerminator()))
            return "exception handling or indirect branch";
        for (const Instruction &i : bb) {
            if (const auto *ai = dyn_cast<AllocaInst>(&i))
                if (&bb != &f.getEntryBlock() || !ai->isStaticAlloca())
                    return "dynamic alloca";
            if (const auto *ci = dyn_cast<CallInst>(&i)) {
                if (ci->isMustTailCall())
                    return "musttail call";
                // A root range over the frame (`eco_gc_push_stack_range`)
                // that is not removed in the block that registers it would
                // still be registered, over a frame that is gone, after a
                // swap anywhere in the function (HEAP_107).
                const Function *callee = ci->getCalledFunction();
                if (callee && callee->getName() == "eco_gc_push_stack_range") {
                    bool closed = false;
                    for (const Instruction *n = ci->getNextNode(); n && !closed; n = n->getNextNode())
                        if (const auto *next = dyn_cast<CallInst>(n))
                            if (const Function *nf = next->getCalledFunction())
                                closed = nf->getName() == "eco_gc_restore_stack_range_point";
                    if (!closed)
                        return "root range registered across blocks";
                }
            }
        }
    }
    return nullptr;
}

// Whether every use of the alloca `ai`, through `getelementptr`s and casts,
// is in the one block `*where` (set from the first use) and is a load, a
// store into it, or a call argument. The address is never stored, returned,
// or merged by a phi or select.
bool usesInOneBlock(const Value *v, const BasicBlock *&where) {
    for (const User *u : v->users()) {
        const auto *i = dyn_cast<Instruction>(u);
        if (!i)
            return false;
        if (!where)
            where = i->getParent();
        if (i->getParent() != where)
            return false;
        if (isa<GetElementPtrInst>(i) || isa<CastInst>(i)) {
            if (isa<PtrToIntInst>(i) || !usesInOneBlock(i, where))
                return false;
        } else if (const auto *st = dyn_cast<StoreInst>(i)) {
            if (st->getValueOperand() == v)
                return false;
        } else if (!isa<LoadInst>(i) && !isa<CallInst>(i)) {
            return false;
        }
    }
    return true;
}

// Whether each registration of the stack memory at `v` as a GC root range
// (`eco_gc_push_stack_range`) is followed, in its own block, by the call that
// removes it (`eco_gc_restore_stack_range_point`): no range over the frame is
// registered at a block boundary, so none is when the frame ends in a swap.
bool rootRangesClosed(const Value *v) {
    for (const User *u : v->users()) {
        if (isa<GetElementPtrInst>(u) || isa<CastInst>(u)) {
            if (!rootRangesClosed(u))
                return false;
            continue;
        }
        const auto *ci = dyn_cast<CallInst>(u);
        const Function *callee = ci ? ci->getCalledFunction() : nullptr;
        if (!callee || callee->getName() != "eco_gc_push_stack_range")
            continue;
        bool closed = false;
        for (const Instruction *i = ci->getNextNode(); i && !closed; i = i->getNextNode())
            if (const auto *next = dyn_cast<CallInst>(i))
                if (const Function *f = next->getCalledFunction())
                    closed = f->getName() == "eco_gc_restore_stack_range_point";
        if (!closed)
            return false;
    }
    return true;
}

} // namespace

std::string loopEntryName(unsigned k, StringRef function) {
    return (Twine(kLoopEntryPrefix) + Twine(k) + "." + function).str();
}

StringRef loopEntryFunction(StringRef name) {
    if (!name.consume_front(kLoopEntryPrefix))
        return StringRef();
    const size_t dot = name.find('.');
    if (dot == StringRef::npos || dot == 0 ||
        name.take_front(dot).find_first_not_of("0123456789") != StringRef::npos)
        return StringRef();
    return name.drop_front(dot + 1);
}

LoopSwapPlan planLoopSwaps(Function &f) {
    LoopSwapPlan plan;
    if (f.isDeclaration())
        return plan;
    DominatorTree dt(f);
    LoopInfo li(dt);
    const SmallVector<Loop *, 4> loops = li.getLoopsInPreorder();
    plan.found = (unsigned)loops.size();
    if (loops.empty())
        return plan;
    const char *whole = functionRefusal(f);

    // Block and instruction numbers, in function order.
    DenseMap<const BasicBlock *, unsigned> blockIndex;
    DenseMap<const Instruction *, unsigned> instIndex;
    unsigned blocks = 0, insts = 0;
    for (const BasicBlock &bb : f) {
        blockIndex[&bb] = blocks++;
        for (const Instruction &i : bb)
            instIndex[&i] = insts++;
    }
    std::vector<AllocaInst *> allocas;
    for (Instruction &i : f.getEntryBlock())
        if (auto *ai = dyn_cast<AllocaInst>(&i))
            allocas.push_back(ai);

    std::string text;
    raw_string_ostream os(text);
    for (unsigned k = 0; k < loops.size(); ++k) {
        Loop *loop = loops[k];
        auto refuse = [&](const char *why) {
            plan.refused.push_back({k, loop->getLoopDepth(), why});
        };
        if (whole) {
            refuse(whole);
            continue;
        }
        LoopSwapLoop out;
        out.number = k;
        out.header = loop->getHeader();
        loop->getLoopLatches(out.latches);
        BasicBlock *header = out.header;
        // Each back edge is the one edge of a plain branch from its latch.
        bool plainLatches = !out.latches.empty();
        for (BasicBlock *latch : out.latches) {
            Instruction *br = latch->getTerminator();
            unsigned edges = 0;
            if (isa<UncondBrInst>(br) || isa<CondBrInst>(br))
                for (unsigned s = 0; s < br->getNumSuccessors(); ++s)
                    edges += br->getSuccessor(s) == header;
            plainLatches = plainLatches && edges == 1;
        }
        if (!plainLatches) {
            refuse("a back edge that is not one edge of a branch");
            continue;
        }
        // The part of the function reachable from the header.
        SmallPtrSet<const BasicBlock *, 32> reach;
        SmallVector<BasicBlock *, 32> work{header};
        reach.insert(header);
        while (!work.empty()) {
            BasicBlock *bb = work.pop_back_val();
            for (BasicBlock *s : successors(bb))
                if (reach.insert(s).second)
                    work.push_back(s);
        }
        // Stack memory: an alloca with a use in that part must have all its
        // uses in one block (its contents are then dead at the header).
        const char *why = nullptr;
        for (AllocaInst *ai : allocas) {
            bool used = false;
            SmallVector<const Value *, 8> chain{ai};
            SmallPtrSet<const Value *, 8> seen;
            while (!chain.empty() && !used) {
                const Value *v = chain.pop_back_val();
                for (const User *u : v->users()) {
                    const auto *i = dyn_cast<Instruction>(u);
                    if (!i)
                        continue;
                    if (reach.contains(i->getParent()))
                        used = true;
                    if ((isa<GetElementPtrInst>(i) || isa<CastInst>(i) || isa<PHINode>(i) ||
                         isa<SelectInst>(i)) &&
                        seen.insert(i).second)
                        chain.push_back(i);
                }
            }
            if (!used)
                continue;
            const BasicBlock *where = nullptr;
            if (!usesInOneBlock(ai, where)) {
                why = "stack memory used across blocks";
                break;
            }
            if (!rootRangesClosed(ai)) {
                why = "stack root range open across blocks";
                break;
            }
            out.localAllocas.push_back(ai);
        }
        if (why) {
            refuse(why);
            continue;
        }
        // The live-ins: the header's phis, then arguments, then instructions.
        for (PHINode &phi : header->phis())
            out.liveIns.push_back({&phi, true, false, -1});
        SmallPtrSet<const Value *, 32> taken;
        std::vector<Argument *> args;
        std::vector<Instruction *> defs;
        auto operand = [&](Value *v) {
            if (auto *a = dyn_cast<Argument>(v)) {
                if (taken.insert(a).second)
                    args.push_back(a);
            } else if (auto *d = dyn_cast<Instruction>(v)) {
                BasicBlock *db = d->getParent();
                if (db == header || isa<AllocaInst>(d))
                    return;
                // Defined before the header on every path: outside the part
                // reachable from it, or in an enclosing loop.
                if ((!reach.contains(db) || dt.properlyDominates(db, header)) &&
                    taken.insert(d).second)
                    defs.push_back(d);
            }
        };
        for (BasicBlock &bb : f) {
            if (!reach.contains(&bb))
                continue;
            for (Instruction &i : bb) {
                if (auto *phi = dyn_cast<PHINode>(&i)) {
                    for (unsigned n = 0; n < phi->getNumIncomingValues(); ++n)
                        if (reach.contains(phi->getIncomingBlock(n)))
                            operand(phi->getIncomingValue(n));
                } else {
                    for (Value *op : i.operands())
                        operand(op);
                }
            }
        }
        std::sort(args.begin(), args.end(),
                  [](const Argument *a, const Argument *b) { return a->getArgNo() < b->getArgNo(); });
        std::sort(defs.begin(), defs.end(), [&](const Instruction *a, const Instruction *b) {
            return instIndex.lookup(a) < instIndex.lookup(b);
        });
        for (Argument *a : args)
            out.liveIns.push_back({a, false, false, -1});
        for (Instruction *d : defs)
            out.liveIns.push_back({d, false, reach.contains(d->getParent()), -1});
        int slots = 0;
        for (LoopSwapLiveIn &in : out.liveIns) {
            Type *t = in.value->getType();
            if ((why = liveInTypeRefusal(t)))
                break;
            if (auto *pt = dyn_cast<PointerType>(t)) {
                SmallPtrSet<const Value *, 8> seen;
                // A header phi travels as its value on the back edge.
                bool ok = true;
                if (pt->getAddressSpace() == 1) {
                    why = derivedPointerReason(in.value, seen);
                    ok = !why;
                } else if (isStackAddress(in.value, seen)) {
                    ok = false;
                    why = "stack address live-in";
                }
                if (!ok)
                    break;
            }
            if (!isa<Argument>(in.value))
                in.slot = slots++;
        }
        if (!why && slots > (int)kSwapAreaWords)
            why = "more live-ins than the transfer area holds";
        if (!why && plan.loops.size() >= kSwapMaxLoops)
            why = "more loops than kSwapMaxLoops";
        if (why) {
            refuse(why);
            continue;
        }
        // The text of this loop: its own line, kept for its site digest.
        raw_string_ostream ls(out.line);
        ls << "loop " << f.getName() << " ";
        f.getFunctionType()->print(ls);
        ls << " k=" << k << " header=" << blockIndex.lookup(header) << " latches=";
        for (BasicBlock *latch : out.latches)
            ls << blockIndex.lookup(latch) << ",";
        ls << " allocas=" << out.localAllocas.size() << " live=";
        for (const LoopSwapLiveIn &in : out.liveIns) {
            if (auto *a = dyn_cast<Argument>(in.value))
                ls << "a" << a->getArgNo();
            else
                ls << (in.headerPhi ? "p" : "i") << instIndex.lookup(cast<Instruction>(in.value));
            ls << ":";
            in.value->getType()->print(ls);
            ls << ",";
        }
        ls << "\n";
        ls.flush();
        os << out.line;
        plan.loops.push_back(std::move(out));
    }
    if (!plan.loops.empty()) {
        raw_string_ostream fs(plan.functionLine);
        fs << "function " << f.getName() << " blocks=" << blocks << " insts=" << insts << "\n";
        fs.flush();
        os << plan.functionLine;
        plan.text = std::move(os.str());
    }
    return plan;
}

namespace {

// Returns the external, hidden, dso_local declaration `name` of type `type`.
GlobalVariable *swapGlobal(Module &m, StringRef name, Type *type) {
    GlobalVariable *g = m.getGlobalVariable(name, /*AllowInternal=*/true);
    if (!g) {
        g = new GlobalVariable(m, type, /*isConstant=*/false, GlobalValue::ExternalLinkage, nullptr,
                               name);
        g->setVisibility(GlobalValue::HiddenVisibility);
        g->setDSOLocal(true);
        g->setAlignment(Align(8));
    }
    return g;
}

// The address of word `slot` of the transfer area.
Value *areaSlot(IRBuilder<> &b, GlobalVariable *area, int slot) {
    return slot == 0 ? static_cast<Value *>(area)
                     : b.CreateConstInBoundsGEP1_64(b.getInt64Ty(), area, (uint64_t)slot);
}

std::string digestOf(StringRef text) {
    return utohexstr(xxh3_64bits(text), /*LowerCase=*/true, /*Width=*/16);
}

} // namespace

namespace {

// The transfer of a swap site, from its live-in stores on (CGEN_109; shared
// by the eager and the lazy sites, CGEN_110): one more transfer of the unit
// (`transfers`, the unit's transfers word), the loop's live-ins into the
// transfer area, then the guaranteed tail call of the function's own type
// through the entry address `entryOf` loads, and the return.
void emitSwapTransfer(IRBuilder<> &b, Function *f, const LoopSwapLoop &loop,
                      const std::vector<Value *> &values, GlobalVariable *area, Value *transfers,
                      const std::function<Value *(IRBuilder<> &)> &entryOf) {
    LLVMContext &ctx = f->getContext();
    Type *i64 = Type::getInt64Ty(ctx);
    b.CreateAlignedStore(
        b.CreateAdd(b.CreateAlignedLoad(i64, transfers, Align(8)), ConstantInt::get(i64, 1)),
        transfers, Align(8));
    std::vector<Value *> args;
    for (Argument &a : f->args())
        args.push_back(PoisonValue::get(a.getType()));
    for (size_t v = 0; v < values.size(); ++v) {
        const LoopSwapLiveIn &in = loop.liveIns[v];
        if (in.slot >= 0)
            b.CreateAlignedStore(values[v], areaSlot(b, area, in.slot), Align(8));
        else
            args[cast<Argument>(in.value)->getArgNo()] = in.value;
    }
    Value *entry = entryOf(b);
    CallInst *call = b.CreateCall(f->getFunctionType(), entry, args);
    call->setCallingConv(f->getCallingConv());
    call->setTailCallKind(CallInst::TCK_MustTail);
    // The attributes a guaranteed tail call must share with its caller, per
    // parameter.
    static const Attribute::AttrKind kAbi[] = {Attribute::StructRet, Attribute::InReg,
                                               Attribute::ByRef, Attribute::SwiftSelf,
                                               Attribute::SwiftAsync};
    for (const Argument &a : f->args())
        for (Attribute::AttrKind kind : kAbi)
            if (a.hasAttribute(kind))
                call->addParamAttr(a.getArgNo(), a.getAttribute(kind));
    call->addFnAttr(Attribute::get(ctx, "gc-leaf-function"));
    call->addFnAttr(Attribute::get(ctx, kSwapSiteAttr));
    if (f->getReturnType()->isVoidTy())
        b.CreateRetVoid();
    else
        b.CreateRet(call);
}

// The values of the header's phis on the back edge from `latch` (the other
// live-ins as they are), before the edge moves.
std::vector<Value *> backEdgeValues(const LoopSwapLoop &loop, BasicBlock *latch) {
    std::vector<Value *> values;
    for (const LoopSwapLiveIn &in : loop.liveIns)
        values.push_back(in.headerPhi ? cast<PHINode>(in.value)->getIncomingValueForBlock(latch)
                                      : in.value);
    return values;
}

// The clone of `f` that continues loop `loop` from its header, named `name`:
// its entry block loads the loop's live-ins from `area` (CGEN_109).
Function *cloneLoopEntry(Function *f, const LoopSwapLoop &loop, GlobalVariable *area,
                         const std::string &name) {
    LLVMContext &ctx = f->getContext();
    ValueToValueMapTy map;
    Function *c = CloneFunction(f, map);
    // The linkage stays the function's: the backend exports an entry where
    // it exports the unit's functions (a function capacity hoisting covers
    // must be local until then, CGEN_074).
    c->setName(name);
    c->setComdat(nullptr);
    BasicBlock *header = cast<BasicBlock>(map[loop.header]);
    BasicBlock *oldEntry = &c->getEntryBlock();
    BasicBlock *entry = BasicBlock::Create(ctx, "eco.swap.entry", c, oldEntry);
    IRBuilder<> b(entry);
    // A fresh alloca for each one the part after the header uses (its
    // contents are not live across the header).
    for (AllocaInst *ai : loop.localAllocas)
        cast<AllocaInst>(map[ai])->moveBefore(*entry, entry->end());
    SmallPtrSet<Argument *, 8> usedArgs;
    std::vector<std::pair<Instruction *, Value *>> inner;   // enclosing-loop definitions
    for (const LoopSwapLiveIn &in : loop.liveIns) {
        Value *mine = map[in.value];
        if (in.slot < 0) {
            usedArgs.insert(cast<Argument>(mine));
            continue;
        }
        Value *loaded = b.CreateAlignedLoad(in.value->getType(), areaSlot(b, area, in.slot),
                                            Align(8), "eco.swap.in");
        if (in.headerPhi) {
            cast<PHINode>(mine)->addIncoming(loaded, entry);
        } else if (in.enclosing) {
            inner.emplace_back(cast<Instruction>(mine), loaded);
        } else {
            cast<Instruction>(mine)->replaceAllUsesWith(loaded);
        }
    }
    b.CreateBr(header);
    // A definition in an enclosing loop reaches its uses from two places now:
    // from the entry block (the loaded value) and from its own block, later.
    for (auto &[def, loaded] : inner) {
        SSAUpdater updater;
        updater.Initialize(def->getType(), def->getName());
        updater.AddAvailableValue(def->getParent(), def);
        updater.AddAvailableValue(entry, loaded);
        SmallVector<Use *, 16> uses;
        for (Use &u : def->uses())
            uses.push_back(&u);
        for (Use *u : uses) {
            auto *user = cast<Instruction>(u->getUser());
            if (!isa<PHINode>(user) && user->getParent() == def->getParent())
                continue;   // after the definition in its own block
            updater.RewriteUse(*u);
        }
    }
    removeUnreachableBlocks(*c);
    // A parameter the entry never reads arrives as poison.
    for (Argument &a : c->args())
        if (!usedArgs.contains(&a)) {
            static const Attribute::AttrKind kValue[] = {
                Attribute::NoUndef, Attribute::NonNull, Attribute::Dereferenceable,
                Attribute::DereferenceableOrNull, Attribute::Alignment, Attribute::Range};
            for (Attribute::AttrKind kind : kValue)
                if (kind != Attribute::Alignment || !a.hasStructRetAttr())
                    a.removeAttr(kind);
        }
    return c;
}

} // namespace

std::string loopSiteDigest(const LoopSwapPlan &plan, const LoopSwapLoop &loop) {
    return digestOf(loop.line + plan.functionLine);
}

LoopSwapFacts addLoopSwapSites(Module &m, ArrayRef<std::string> owned) {
    LoopSwapFacts facts;
    if (owned.empty())
        return facts;
    LLVMContext &ctx = m.getContext();
    Type *i64 = Type::getInt64Ty(ctx);
    PointerType *ptrTy = PointerType::get(ctx, 0);
    std::string text;
    GlobalVariable *word = nullptr, *area = nullptr;
    MDNode *never = MDBuilder(ctx).createBranchWeights(/*armed=*/1, /*not=*/1u << 20);
    for (const std::string &n : owned) {
        Function *f = m.getFunction(n);
        if (!f || f->isDeclaration())
            continue;
        LoopSwapPlan plan = planLoopSwaps(*f);
        text += plan.text;
        for (const LoopSwapLoop &loop : plan.loops) {
            if (!word) {
                word = swapGlobal(m, std::string(kSwapWordPrefix) + owned[0], ArrayType::get(i64, 2));
                area = swapGlobal(m, kSwapAreaName, ArrayType::get(i64, kSwapAreaWords));
            }
            const uint64_t site = facts.entries.size();
            facts.entries.push_back(loopEntryName(loop.number, n));
            for (BasicBlock *latch : loop.latches) {
                BasicBlock *check = BasicBlock::Create(ctx, "eco.swap.check", f, latch->getNextNode());
                BasicBlock *swap = BasicBlock::Create(ctx, "eco.swap", f);
                const std::vector<Value *> values = backEdgeValues(loop, latch);
                latch->getTerminator()->replaceSuccessorWith(loop.header, check);
                for (PHINode &phi : loop.header->phis())
                    phi.replaceIncomingBlockWith(latch, check);
                {
                    IRBuilder<> b(check);
                    LoadInst *w = b.CreateAlignedLoad(ptrTy, word, Align(8), "eco.swap.word");
                    w->setVolatile(true);
                    b.CreateCondBr(b.CreateIsNotNull(w, "eco.swap.armed"), swap, loop.header, never);
                }
                IRBuilder<> b(swap);
                emitSwapTransfer(b, f, loop, values, area, b.CreateConstInBoundsGEP1_64(i64, word, 1),
                                 [&](IRBuilder<> &b) -> Value * {
                                     // The word again: the check's value need not live on.
                                     LoadInst *table =
                                         b.CreateAlignedLoad(ptrTy, word, Align(8), "eco.swap.table");
                                     table->setVolatile(true);
                                     return b.CreateAlignedLoad(
                                         ptrTy, site ? b.CreateConstInBoundsGEP1_64(ptrTy, table, site) : table,
                                         Align(8), "eco.swap.entry");
                                 });
            }
        }
    }
    if (!facts.entries.empty())
        facts.digest = digestOf(text);
    return facts;
}

LoopSwapFacts addLazyLoopSwapSites(Module &m, ArrayRef<std::string> owned) {
    LoopSwapFacts facts;
    if (owned.empty())
        return facts;
    LLVMContext &ctx = m.getContext();
    Type *i64 = Type::getInt64Ty(ctx);
    PointerType *ptrTy = PointerType::get(ctx, 0);
    // The plans first: the region's type has the unit's site count.
    std::vector<std::pair<Function *, LoopSwapPlan>> plans;
    std::string text;
    size_t sites = 0;
    for (const std::string &n : owned) {
        Function *f = m.getFunction(n);
        if (!f || f->isDeclaration())
            continue;
        LoopSwapPlan plan = planLoopSwaps(*f);
        if (plan.loops.empty())
            continue;
        text += plan.text;
        sites += plan.loops.size();
        plans.emplace_back(f, std::move(plan));
    }
    if (sites == 0)
        return facts;
    GlobalVariable *region =
        swapGlobal(m, std::string(kSwapWordPrefix) + owned[0], ArrayType::get(i64, 1 + sites));
    GlobalVariable *area = swapGlobal(m, kSwapAreaName, ArrayType::get(i64, kSwapAreaWords));
    GlobalVariable *requests = swapGlobal(m, kSwapRequestsName, i64);
    GlobalVariable *wait = swapGlobal(m, kSwapWaitName, i64);
    MDNode *never = MDBuilder(ctx).createBranchWeights(/*set=*/1, /*not=*/1u << 20);
    Constant *zero = ConstantInt::get(i64, 0), *one = ConstantInt::get(i64, 1);
    for (auto &entry : plans) {
        Function *f = entry.first;
        const LoopSwapPlan &plan = entry.second;
        for (const LoopSwapLoop &loop : plan.loops) {
            const uint64_t site = facts.entries.size();
            facts.entries.push_back(loopEntryName(loop.number, f->getName()));
            facts.siteDigests.push_back(loopSiteDigest(plan, loop));
            Constant *word = ConstantExpr::getInBoundsGetElementPtr(
                region->getValueType(), region,
                ArrayRef<Constant *>{zero, ConstantInt::get(i64, 1 + site)});
            Constant *transfers = ConstantExpr::getInBoundsGetElementPtr(
                region->getValueType(), region, ArrayRef<Constant *>{zero, zero});
            const std::string k = "." + std::to_string(site);
            for (BasicBlock *latch : loop.latches) {
                auto block = [&](const char *what, BasicBlock *before = nullptr) {
                    return BasicBlock::Create(ctx, std::string("eco.swap.") + what + k, f, before);
                };
                BasicBlock *check = block("check", latch->getNextNode());
                BasicBlock *swap = block("cold"), *state = block("state"), *nv = block("never"),
                           *count = block("count"), *dec = block("dec"), *request = block("request"),
                           *spin = block("spin"), *resume = block("resume"), *go = block("go");
                const std::vector<Value *> values = backEdgeValues(loop, latch);
                latch->getTerminator()->replaceSuccessorWith(loop.header, check);
                // The header's two new predecessors in place of the latch.
                for (PHINode &phi : loop.header->phis()) {
                    Value *v = phi.getIncomingValueForBlock(latch);
                    phi.replaceIncomingBlockWith(latch, check);
                    phi.addIncoming(v, resume);
                }
                auto loadWord = [&](IRBuilder<> &b, const char *name) {
                    LoadInst *w = b.CreateAlignedLoad(i64, word, Align(8), name);
                    w->setVolatile(true);
                    return w;
                };
                auto storeWord = [&](IRBuilder<> &b, Value *v) {
                    b.CreateAlignedStore(v, word, Align(8))->setVolatile(true);
                };
                {   // The hot path: one load, one compare, one branch.
                    IRBuilder<> b(check);
                    b.CreateCondBr(b.CreateICmpNE(loadWord(b, "eco.swap.word"), zero, "eco.swap.set"),
                                   swap, loop.header, never);
                }
                IRBuilder<> b(swap);
                Value *e = loadWord(b, "eco.swap.e");
                b.CreateCondBr(b.CreateICmpUGE(e, ConstantInt::get(i64, kLoopWordLimit)), go, state);
                b.SetInsertPoint(state);
                b.CreateCondBr(b.CreateICmpEQ(e, ConstantInt::get(i64, kLoopWordNever)), nv, count);
                b.SetInsertPoint(nv);   // wait mode only: the request ended without an entry
                storeWord(b, zero);
                b.CreateBr(resume);
                // A countdown step. A word read as 0 here (no writer makes
                // that possible) takes no step: 0 - 1 would read as an address.
                b.SetInsertPoint(count);
                b.CreateCondBr(b.CreateICmpEQ(e, zero), resume, dec);
                b.SetInsertPoint(dec);
                Value *c = b.CreateSub(e, one, "eco.swap.c");
                storeWord(b, c);
                b.CreateCondBr(b.CreateICmpEQ(c, zero), request, resume);
                b.SetInsertPoint(request);   // the request: one more on the page-wide word
                b.CreateAlignedStore(b.CreateAdd(b.CreateAlignedLoad(i64, requests, Align(8)), one),
                                     requests, Align(8));
                LoadInst *w = b.CreateAlignedLoad(i64, wait, Align(8), "eco.swap.wait");
                w->setVolatile(true);
                b.CreateCondBr(b.CreateICmpNE(w, zero), spin, resume);
                b.SetInsertPoint(spin);   // wait mode only: until armed or never
                b.CreateCondBr(b.CreateICmpEQ(loadWord(b, "eco.swap.s"), zero), spin, swap);
                b.SetInsertPoint(resume);
                b.CreateBr(loop.header);
                b.SetInsertPoint(go);
                emitSwapTransfer(b, f, loop, values, area, transfers, [&](IRBuilder<> &b) -> Value * {
                    // The word again, as the entry's address.
                    LoadInst *entry = b.CreateAlignedLoad(ptrTy, word, Align(8), "eco.swap.entry");
                    entry->setVolatile(true);
                    return entry;
                });
            }
        }
    }
    facts.digest = digestOf(text);
    return facts;
}

LoopSwapFacts addLoopEntries(Module &m, ArrayRef<std::string> owned) {
    LoopSwapFacts facts;
    LLVMContext &ctx = m.getContext();
    Type *i64 = Type::getInt64Ty(ctx);
    std::string text;
    GlobalVariable *area = nullptr;
    for (const std::string &n : owned) {
        Function *f = m.getFunction(n);
        if (!f || f->isDeclaration())
            continue;
        LoopSwapPlan plan = planLoopSwaps(*f);
        text += plan.text;
        for (const LoopSwapLoop &loop : plan.loops) {
            if (!area)
                area = swapGlobal(m, kSwapAreaName, ArrayType::get(i64, kSwapAreaWords));
            const std::string name = loopEntryName(loop.number, n);
            facts.entries.push_back(name);
            cloneLoopEntry(f, loop, area, name);
        }
    }
    if (!facts.entries.empty())
        facts.digest = digestOf(text);
    return facts;
}

Expected<LoopSwapFacts> addLoopEntry(Module &m, ArrayRef<std::string> owned, StringRef entry) {
    auto fail = [&](const Twine &why) -> Error {
        return createStringError(std::errc::invalid_argument, "loop entry %s: %s (CGEN_110)",
                                 entry.str().c_str(), why.str().c_str());
    };
    const StringRef fname = loopEntryFunction(entry);
    if (fname.empty())
        return fail("not a loop entry name");
    unsigned k = 0;
    if (entry.drop_front(sizeof(kLoopEntryPrefix) - 1).take_until([](char c) { return c == '.'; })
            .getAsInteger(10, k))
        return fail("not a loop entry name");
    if (std::find(owned.begin(), owned.end(), fname) == owned.end())
        return fail("its function is not a member of the unit");
    Function *f = m.getFunction(fname);
    if (!f || f->isDeclaration())
        return fail("its function has no definition");
    const LoopSwapPlan plan = planLoopSwaps(*f);
    const LoopSwapLoop *loop = nullptr;
    for (const LoopSwapLoop &l : plan.loops)
        if (l.number == k)
            loop = &l;
    if (!loop) {
        for (const LoopSwapRefusal &r : plan.refused)
            if (r.number == k)
                return fail("loop not admitted: " + r.reason);
        return fail("loop not admitted");
    }
    LoopSwapFacts facts;
    facts.digest = loopSiteDigest(plan, *loop);
    facts.entries.push_back(entry.str());
    facts.siteDigests.push_back(facts.digest);
    GlobalVariable *area =
        swapGlobal(m, kSwapAreaName, ArrayType::get(Type::getInt64Ty(m.getContext()), kSwapAreaWords));
    Function *c = cloneLoopEntry(f, *loop, area, entry.str());
    // The isolation: the members the entry reaches by direct calls,
    // transitively, stay as hidden import copies (the backend keeps the
    // leaf ones for its inliner and makes declarations of the others); every
    // other member becomes a hidden declaration. Calls the optimiser does
    // not inline then go through the members' slots, and every other use of
    // a member names its stub (CGEN_106).
    StringSet<> members;
    for (const std::string &n : owned)
        members.insert(n);
    SmallPtrSet<Function *, 16> reached;
    SmallVector<Function *, 16> work{c};
    while (!work.empty()) {
        Function *g = work.pop_back_val();
        for (BasicBlock &bb : *g)
            for (Instruction &i : bb)
                if (auto *cb = dyn_cast<CallBase>(&i))
                    if (Function *callee = cb->getCalledFunction())
                        if (!callee->isDeclaration() && members.contains(callee->getName()) &&
                            reached.insert(callee).second)
                            work.push_back(callee);
    }
    for (const std::string &n : owned) {
        Function *g = m.getFunction(n);
        if (!g || g->isDeclaration())
            continue;
        if (reached.contains(g)) {
            g->setLinkage(GlobalValue::AvailableExternallyLinkage);
        } else {
            g->deleteBody();
            g->setLinkage(GlobalValue::ExternalLinkage);
        }
        g->setComdat(nullptr);
        g->setVisibility(GlobalValue::HiddenVisibility);
        g->setDSOLocal(true);
    }
    return facts;
}

Error checkLoopSwapSites(const Module &m, size_t minSites, bool lazy) {
    size_t calls = 0;
    for (const Function &f : m)
        for (const BasicBlock &bb : f)
            for (const Instruction &i : bb) {
                const auto *ci = dyn_cast<CallBase>(&i);
                if (!ci)
                    continue;
                if (!ci->hasFnAttr(kSwapSiteAttr)) {
                    // A lazy site's cold blocks have no call but the swap call
                    // (CGEN_110): none of them is a statepoint.
                    if (lazy && bb.getName().starts_with("eco.swap."))
                        return createStringError(std::errc::invalid_argument,
                                                 "a call in the swap block %s of '%s' (CGEN_110)",
                                                 bb.getName().str().c_str(), f.getName().str().c_str());
                    continue;
                }
                ++calls;
                const auto *call = dyn_cast<CallInst>(ci);
                const auto *ret = dyn_cast_or_null<ReturnInst>(ci->getNextNode());
                if (!call || !call->isMustTailCall() || !ci->hasFnAttr("gc-leaf-function") || !ret ||
                    (ret->getReturnValue() && ret->getReturnValue() != ci))
                    return createStringError(std::errc::invalid_argument,
                                             "a swap call of '%s' is no longer a guaranteed tail "
                                             "call that is not a statepoint (CGEN_109)",
                                             f.getName().str().c_str());
            }
    if (calls < minSites)
        return createStringError(std::errc::invalid_argument,
                                 "%zu swap calls for %zu swap sites (CGEN_109)", calls, minSites);
    return Error::success();
}

} // namespace eco
