#include "EcoProfile.h"

#include "EcoBackend.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/xxhash.h"

#include <algorithm>

using namespace llvm;

namespace eco {

namespace {

/// Returns `v` as 16 lower-case hexadecimal digits.
std::string hex16(uint64_t v) {
    static const char digits[] = "0123456789abcdef";
    std::string s(16, '0');
    for (int k = 15; k >= 0; --k, v >>= 4)
        s[k] = digits[v & 15];
    return s;
}

/// Returns the `__eco_sat_begin` calls of `f`, one for each generic call site, in
/// block and instruction order. The pointers are valid until the calls are erased.
SmallVector<CallInst *, 4> satBeginCalls(Function &f) {
    SmallVector<CallInst *, 4> out;
    for (BasicBlock &bb : f)
        for (Instruction &i : bb)
            if (auto *ci = dyn_cast<CallInst>(&i))
                if (Function *callee = ci->getCalledFunction())
                    if (callee->getName() == "__eco_sat_begin")
                        out.push_back(ci);
    return out;
}

} // namespace

void numberProfileSites(Module &m, ArrayRef<std::string> owned, uint32_t wordsMax,
                        ProfileLayout &layout, ProfilePoints *points) {
    bool capped = false;
    for (uint32_t member = 0; member < owned.size(); ++member) {
        Function *f = m.getFunction(owned[member]);
        if (!f || f->isDeclaration())
            continue;
        const SmallVector<CallInst *, 4> siteCalls = satBeginCalls(*f);
        if (siteCalls.empty())
            continue;
        if (capped) {
            ++layout.skipped;
            continue;
        }
        DenseMap<const BasicBlock *, uint32_t> index;
        std::vector<BasicBlock *> blocks;
        for (BasicBlock &bb : *f) {
            index[&bb] = (uint32_t)blocks.size();
            blocks.push_back(&bb);
        }
        const uint32_t n = (uint32_t)blocks.size();
        ProfileFunction pf;
        pf.member = member;
        pf.blocks = n;
        // The hash is of a text that lists what must be equal. Of the operands, it has
        // only the successor blocks, the case values of switches and the constants of
        // the call sites.
        {
            std::string text;
            raw_string_ostream os(text);
            os << f->getName() << '\n';
            f->getFunctionType()->print(os);
            size_t insts = 0;
            for (BasicBlock *bb : blocks)
                insts += bb->size();
            os << "\nblocks " << n << " insts " << insts << '\n';
            for (uint32_t b = 0; b < n; ++b) {
                for (const Instruction &i : *blocks[b])
                    os << i.getOpcodeName() << ' ';
                os << '|';
                if (const Instruction *t = blocks[b]->getTerminator()) {
                    for (unsigned s = 0, k = t->getNumSuccessors(); s < k; ++s)
                        os << ' ' << index[t->getSuccessor(s)];
                    if (const auto *sw = dyn_cast<SwitchInst>(t)) {
                        os << " c";
                        for (const auto &c : sw->cases())
                            os << ' ' << c.getCaseValue()->getValue();
                    }
                }
                os << '\n';
            }
            // Operands 1 to 3 of the marker are the number of new arguments, their kinds
            // and the result kind.
            for (CallInst *ci : siteCalls) {
                os << "s " << index[ci->getParent()];
                for (unsigned a = 1; a <= 3 && a < ci->arg_size(); ++a) {
                    if (auto *c = dyn_cast<ConstantInt>(ci->getArgOperand(a)))
                        os << ' ' << c->getZExtValue();
                    else
                        os << " ?";
                }
                os << '\n';
            }
            os.flush();
            pf.hash = hex16(xxh3_64bits(StringRef(text)));
        }
        const uint32_t siteWords = kProfileSiteWords * (uint32_t)siteCalls.size();
        if ((uint64_t)layout.words + siteWords > wordsMax) {
            capped = true;
            ++layout.skipped;
            continue;
        }
        const uint32_t fn = (uint32_t)layout.functions.size();
        for (uint32_t k = 0; k < siteCalls.size(); ++k) {
            ProfileSite site;
            site.ordinal = k;
            if (auto *c = dyn_cast<ConstantInt>(siteCalls[k]->getArgOperand(1)))
                site.n = (uint32_t)c->getZExtValue();
            site.word = (int32_t)layout.words;
            layout.words += kProfileSiteWords;
            if (points) {
                ProfilePoints::Site ps;
                ps.function = fn;
                ps.site = k;
                ps.word = (uint32_t)site.word;
                ps.begin = siteCalls[k];
                points->sites.push_back(std::move(ps));
            }
            pf.sites.push_back(site);
        }
        layout.functions.push_back(std::move(pf));
    }
    if (points)
        points->siteLost.assign(points->sites.size(), 0);
}

ProfileApplied applyUnitFeedback(Module &m, ArrayRef<std::string> owned, const UnitFeedback &feedback) {
    ProfileApplied out;
    // Only the `member` and `hash` of each function in this layout are used.
    ProfileLayout here;
    numberProfileSites(m, owned, UINT32_MAX, here, nullptr);
    for (const FeedbackFunction &ff : feedback.functions) {
        const ProfileFunction *pf = nullptr;
        for (const ProfileFunction &f : here.functions)
            if (f.member == ff.member)
                pf = &f;
        Function *f = ff.member < owned.size() ? m.getFunction(owned[ff.member]) : nullptr;
        if (!pf || !f || f->isDeclaration() || pf->hash != ff.hash) {
            ++out.mismatch;
            continue;
        }
        ++out.matched;
        if (ff.sites.empty())
            continue;
        const SmallVector<CallInst *, 4> calls = satBeginCalls(*f);
        for (const FeedbackSite &site : ff.sites) {
            if (site.ordinal >= calls.size())
                continue;   // The hash covers the number of sites, so the feedback is inconsistent.
            std::string list;
            uint32_t arms = 0;
            for (size_t k = 0; k < site.descs.size() && k < site.entries.size(); ++k) {
                if (site.entries[k].empty())
                    continue;
                list += (list.empty() ? "" : " ") + site.descs[k] + " " + site.entries[k];
                ++arms;
            }
            if (!arms)
                continue;
            calls[site.ordinal]->addFnAttr(Attribute::get(m.getContext(), kSatArmsAttr, list));
            ++out.sites;
            out.arms += arms;
        }
    }
    return out;
}

void settleProfileLayout(ProfileLayout &layout, const ProfilePoints &points, bool namesBlock) {
    for (size_t k = 0; k < points.sites.size() && k < points.siteLost.size(); ++k) {
        const ProfilePoints::Site &s = points.sites[k];
        if (points.siteLost[k] && s.function < layout.functions.size() &&
            s.site < layout.functions[s.function].sites.size())
            layout.functions[s.function].sites[s.site].lost = true;
    }
    if (namesBlock || layout.words == 0)
        return;
    for (ProfileFunction &f : layout.functions) {
        f.lost = true;
        for (ProfileSite &s : f.sites) {
            s.lost = true;
            s.word = -1;
        }
    }
    layout.words = 0;
}

void addProfileCounters(Module &m, const LazyUnitNames &names) {
    ProfilePoints *points = names.profilePoints;
    if (names.profiling == UnitProfiling::None || !points || points->sites.empty() ||
        names.owned.empty())
        return;
    LLVMContext &ctx = m.getContext();
    IntegerType *i64 = Type::getInt64Ty(ctx);
    const std::string name = std::string(kUnitProfilePrefix) + names.owned[0];
    GlobalVariable *block = m.getGlobalVariable(name, /*AllowInternal=*/true);
    if (!block) {
        block = new GlobalVariable(m, i64, /*isConstant=*/false, GlobalValue::ExternalLinkage,
                                   nullptr, name);
        block->setVisibility(GlobalValue::HiddenVisibility);
        block->setDSOLocal(true);
        block->setAlignment(Align(8));
    }
    auto bump = [&](IRBuilder<> &b, uint32_t word) {
        Value *p = word ? b.CreateConstInBoundsGEP1_64(i64, block, word, "eco.prof.at")
                        : static_cast<Value *>(block);
        LoadInst *c = b.CreateAlignedLoad(i64, p, Align(8), "eco.prof");
        b.CreateAlignedStore(b.CreateAdd(c, ConstantInt::get(i64, 1), "eco.prof.next"), p, Align(8));
    };
    // Descriptors are not heap objects, so storing their addresses in the block does not hide a
    // heap reference from the collector.
    PointerType *as0 = PointerType::get(ctx, 0);
    for (size_t k = 0; k < points->sites.size(); ++k) {
        ProfilePoints::Site &site = points->sites[k];
        auto *desc = dyn_cast_or_null<Instruction>(static_cast<Value *>(site.desc));
        auto *slow = dyn_cast_or_null<BasicBlock>(static_cast<Value *>(site.slow));
        if (!desc || !desc->getParent() || !slow || !slow->getParent() || desc->isTerminator() ||
            !desc->getType()->isPointerTy()) {
            if (k < points->siteLost.size())
                points->siteLost[k] = 1;
            continue;
        }
        const uint32_t w = site.word;
        auto at = [&](IRBuilder<> &b, uint32_t word) -> Value * {
            return word ? b.CreateConstInBoundsGEP1_64(i64, block, word, "eco.prof.at")
                        : static_cast<Value *>(block);
        };
        {   // Word 1: the slower sequence ran.
            IRBuilder<> b(slow, slow->getFirstInsertionPt());
            bump(b, w + 1);
        }
        Function *fn = desc->getFunction();
        BasicBlock *maybe = desc->getParent();
        BasicBlock *rest = maybe->splitBasicBlock(std::next(desc->getIterator()), "eco.prof.site");
        maybe->getTerminator()->eraseFromParent();
        IRBuilder<> b(maybe);
        bump(b, w + 0);   // Word 0: a closure passed the checks.
        // The first pair is tested on its own, so that a closure with its descriptor needs one compare.
        Value *d0 = b.CreateAlignedLoad(as0, at(b, w + 2), Align(8), "eco.prof.d");
        BasicBlock *hit0 = BasicBlock::Create(ctx, "eco.prof.hit", fn, rest);
        BasicBlock *miss = BasicBlock::Create(ctx, "eco.prof.miss", fn, rest);
        b.CreateCondBr(b.CreateICmpEQ(d0, desc), hit0, miss);
        {
            IRBuilder<> h(hit0);
            bump(h, w + 3);
            h.CreateBr(rest);
        }
        // On a miss, each pair is tried in turn. The first is known not to match, so it is only
        // tested for being empty.
        BasicBlock *cur = miss;
        for (uint32_t e = 0; e < kProfileSiteEntries; ++e) {
            IRBuilder<> c(cur);
            Value *d = e == 0 ? nullptr : c.CreateAlignedLoad(as0, at(c, w + 2 + 2 * e), Align(8), "eco.prof.d");
            BasicBlock *next = BasicBlock::Create(ctx, "eco.prof.next", fn, rest);
            BasicBlock *claim = BasicBlock::Create(ctx, "eco.prof.claim", fn, rest);
            if (e == 0) {
                Value *d0b = c.CreateAlignedLoad(as0, at(c, w + 2), Align(8), "eco.prof.d");
                c.CreateCondBr(c.CreateICmpEQ(d0b, ConstantPointerNull::get(as0)), claim, next);
            } else {
                BasicBlock *inc = BasicBlock::Create(ctx, "eco.prof.inc", fn, rest);
                BasicBlock *empty = BasicBlock::Create(ctx, "eco.prof.empty", fn, rest);
                c.CreateCondBr(c.CreateICmpEQ(d, desc), inc, empty);
                IRBuilder<> i(inc);
                bump(i, w + 3 + 2 * e);
                i.CreateBr(rest);
                IRBuilder<> em(empty);
                em.CreateCondBr(em.CreateICmpEQ(d, ConstantPointerNull::get(as0)), claim, next);
            }
            IRBuilder<> cl(claim);
            cl.CreateAlignedStore(desc, at(cl, w + 2 + 2 * e), Align(8));
            cl.CreateAlignedStore(ConstantInt::get(i64, 1), at(cl, w + 3 + 2 * e), Align(8));
            cl.CreateBr(rest);
            cur = next;
        }
        IRBuilder<> o(cur);
        bump(o, w + 10);   // Word 10: every pair is taken by another.
        o.CreateBr(rest);
    }
}

} // namespace eco
