//===- EcoEarlyGcFreeCensus.cpp - Early GC-freedom, measured only ----------===//
//
// Design: design_docs/span-fusion.md §3.8 ("option A"), plans/eco-span-03 P4.
// A span template decides the shape of its loop before the module knows which
// generated functions can never collect: that verdict comes from
// EcoGcFreePropagation, the last pass (CGEN_072). Option A would decide it
// early, over eco ops. These two passes measure what A would get right and
// wrong before anyone builds it; they stamp nothing a later pass reads.
//
// `createEcoEarlyGcFreeCensusPass` runs just before EcoSpanTemplate. It
// classifies each defined `func.func` from its own ops: a call of another
// defined function is an edge, a call of a kernel declaration poisons unless
// the declaration is `eco.gc_leaf`, an indirect call poisons ("indirect"), and
// any other eco op poisons (with its name as the cause) unless it is one of a
// short list known to read or compute without allocating. Poison then flows from callee to caller
// (`gcfree::propagatePoison`, shared with EcoGcFreePropagation). The verdicts
// are kept on the module as `eco.gcfree_census.early` (the GC-free names) and
// `eco.gcfree_census.reason` (name -> the first cause of a poisoned
// function's own poison, or "callee").
//
// `createEcoEarlyGcFreeCensusReportPass` runs right after
// EcoGcFreePropagation and compares: functions both call GC-free; early-only
// ones, each a soundness bug in the early classification, listed by name; and
// late-only ones, split by cause: capacity-covered (`eco-cap-covered`), an
// indirect call, or other. It prints to stderr and removes the module
// attributes.
//
// Both run only when ECO_GCFREE_CENSUS is set to anything but "0".
//
//===----------------------------------------------------------------------===//

#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "mlir/Pass/Pass.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../Passes.h"
#include "EcoGcFreeFixpoint.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringMap.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace mlir;

namespace {

constexpr const char *kEarlyAttr = "eco.gcfree_census.early";
constexpr const char *kReasonAttr = "eco.gcfree_census.reason";

// Returns whether ECO_GCFREE_CENSUS asks for the census.
bool censusEnabled() {
    const char *e = ::getenv("ECO_GCFREE_CENSUS");
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

// Returns the reason `op` poisons the function containing it on its own, or an
// empty string when it does not. `defined` names the defined functions, whose
// calls are edges recorded in `callees` instead.
std::string ownPoison(Operation *op, const llvm::StringMap<int> &defined,
                      const llvm::DenseSet<StringRef> &leafKernels, std::vector<int> &callees) {
    if (auto call = dyn_cast<eco::CallOp>(op)) {
        auto callee = call.getCalleeAttr();
        if (!callee)
            return "indirect";
        auto it = defined.find(callee.getValue());
        if (it != defined.end()) {
            callees.push_back(it->second);
            return "";
        }
        return leafKernels.contains(callee.getValue()) ? "" : "kernel";
    }
    if (auto call = dyn_cast<func::CallOp>(op)) {
        auto it = defined.find(call.getCallee());
        if (it != defined.end()) {
            callees.push_back(it->second);
            return "";
        }
        return leafKernels.contains(call.getCallee()) ? "" : "kernel";
    }
    if (isa<eco::PapExtendOp>(op))
        return "indirect";
    if (op->getNumRegions() > 0 || op->hasTrait<OpTrait::IsTerminator>())
        return "";
    StringRef ns = op->getName().getDialectNamespace();
    if (ns == "arith" || ns == "math")
        return "";
    // Only eco ops known to read or compute without allocating are GC-free: an
    // op not listed here may lower to a call or a marker that collects (a
    // closure, a chunk view for a list tail, a kernel comparison).
    StringRef n = op->getName().getStringRef();
    if (n == "eco.project.list_tail")
        return n.str();
    for (StringRef prefix : {"eco.project.", "eco.make.", "eco.int.", "eco.float.", "eco.bool."})
        if (n.starts_with(prefix))
            return "";
    static const char *const kFree[] = {
        "eco.get_tag", "eco.word_tag", "eco.untag", "eco.is_word", "eco.unbox",
        "eco.constant", "eco.yield", "eco.return",
        "eco.span.load", "eco.span.length", "eco.span.cursor", "eco.span.resolve",
        "eco.span.read", "eco.span.write", "eco.span.store", "eco.span.copy", "eco.span.fill",
        "eco.span.advance", "eco.span.finish", "eco.string.width", "eco.string.shape", "eco.span.read_char",
        "eco.span.read_char_back", "eco.span.write_char",
        "eco.char.toInt"};
    for (const char *f : kFree)
        if (n == f)
            return "";
    return n.str();
}

struct EcoEarlyGcFreeCensusPass
    : public PassWrapper<EcoEarlyGcFreeCensusPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoEarlyGcFreeCensusPass)
    StringRef getArgument() const override { return "eco-early-gcfree-census"; }
    StringRef getDescription() const override {
        return "Census of early (eco-op) GC-freedom verdicts (measurement only)";
    }

    void runOnOperation() override {
        if (!censusEnabled())
            return;
        ModuleOp m = getOperation();
        MLIRContext *ctx = &getContext();
        std::vector<func::FuncOp> funcs;
        llvm::StringMap<int> defined;
        llvm::DenseSet<StringRef> leafKernels;
        for (auto f : m.getBody()->getOps<func::FuncOp>()) {
            // A kernel is external in the final module even when it has a body
            // here: it is a leaf iff its declaration is eco.gc_leaf.
            if (f.isDeclaration() || f->hasAttr("is_kernel")) {
                if (f->hasAttr("eco.gc_leaf"))
                    leafKernels.insert(f.getSymName());
                continue;
            }
            defined[f.getSymName()] = static_cast<int>(funcs.size());
            funcs.push_back(f);
        }
        std::vector<char> poison(funcs.size(), 0);
        std::vector<std::vector<int>> callees(funcs.size());
        std::vector<std::string> reason(funcs.size());
        for (size_t i = 0; i < funcs.size(); ++i) {
            funcs[i].walk([&](Operation *op) {
                std::string r = ownPoison(op, defined, leafKernels, callees[i]);
                if (!r.empty() && !poison[i]) {
                    poison[i] = 1;
                    reason[i] = r;
                }
            });
        }
        std::vector<char> own = poison;
        eco::gcfree::propagatePoison(callees, poison);
        SmallVector<Attribute> early;
        SmallVector<NamedAttribute> reasons;
        for (size_t i = 0; i < funcs.size(); ++i) {
            StringAttr name = funcs[i].getSymNameAttr();
            if (!poison[i])
                early.push_back(name);
            else
                reasons.push_back(NamedAttribute(name, StringAttr::get(ctx, own[i] ? reason[i] : "callee")));
        }
        // ECO_GCFREE_CENSUS_OPS=<path>: the distinct ops of each function judged
        // GC-free, one line per function, to find the ops behind early-only verdicts.
        if (const char *opsPath = ::getenv("ECO_GCFREE_CENSUS_OPS")) {
            if (FILE *f = std::fopen(opsPath, "w")) {
                for (size_t i = 0; i < funcs.size(); ++i) {
                    if (poison[i])
                        continue;
                    llvm::StringMap<char> names;
                    funcs[i].walk([&](Operation *op) { names[op->getName().getStringRef()] = 1; });
                    std::fprintf(f, "%s", funcs[i].getSymName().str().c_str());
                    for (auto &kv : names)
                        std::fprintf(f, " %s", kv.getKey().str().c_str());
                    std::fprintf(f, "\n");
                }
                std::fclose(f);
            }
        }
        m->setAttr(kEarlyAttr, ArrayAttr::get(ctx, early));
        m->setAttr(kReasonAttr, DictionaryAttr::get(ctx, reasons));
    }
};

// Returns whether `fn` carries the passthrough entry `key`.
bool hasPassthrough(LLVM::LLVMFuncOp fn, StringRef key) {
    if (auto pt = fn.getPassthrough())
        for (Attribute a : *pt) {
            if (auto s = dyn_cast<StringAttr>(a); s && s.getValue() == key)
                return true;
            if (auto arr = dyn_cast<ArrayAttr>(a); arr && !arr.empty())
                if (auto k = dyn_cast<StringAttr>(arr[0]); k && k.getValue() == key)
                    return true;
        }
    return false;
}

struct EcoEarlyGcFreeCensusReportPass
    : public PassWrapper<EcoEarlyGcFreeCensusReportPass, OperationPass<ModuleOp>> {
    MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(EcoEarlyGcFreeCensusReportPass)
    StringRef getArgument() const override { return "eco-early-gcfree-census-report"; }
    StringRef getDescription() const override {
        return "Compare the early GC-freedom census with the late gc-leaf stamps";
    }

    void runOnOperation() override {
        ModuleOp m = getOperation();
        auto early = m->getAttrOfType<ArrayAttr>(kEarlyAttr);
        auto reasons = m->getAttrOfType<DictionaryAttr>(kReasonAttr);
        if (!early || !reasons)
            return;
        llvm::DenseSet<StringRef> earlyFree;
        for (Attribute a : early)
            earlyFree.insert(cast<StringAttr>(a).getValue());
        unsigned both = 0, lateOnlyCovered = 0, lateOnlyIndirect = 0, lateOnlyOther = 0, compared = 0;
        llvm::StringMap<unsigned> otherCauses;
        std::vector<std::string> earlyOnly;
        for (auto fn : m.getBody()->getOps<LLVM::LLVMFuncOp>()) {
            if (fn.isExternal())
                continue;
            StringRef name = fn.getSymName();
            bool wasEarly = earlyFree.contains(name);
            auto reasonAttr = reasons.getAs<StringAttr>(name);
            if (!wasEarly && !reasonAttr)
                continue; // not a function the early census saw (made later)
            ++compared;
            bool late = hasPassthrough(fn, "gc-leaf-function");
            if (wasEarly && late) {
                ++both;
            } else if (wasEarly) {
                earlyOnly.push_back(name.str());
            } else if (late) {
                StringRef r = reasonAttr ? reasonAttr.getValue() : "";
                if (hasPassthrough(fn, "eco-cap-covered"))
                    ++lateOnlyCovered;
                else if (r == "indirect")
                    ++lateOnlyIndirect;
                else {
                    ++lateOnlyOther;
                    ++otherCauses[r];
                }
            }
        }
        std::fprintf(stderr,
                     "[gcfree-census] compared=%u both=%u early-only=%zu late-only: covered=%u "
                     "indirect=%u other=%u\n",
                     compared, both, earlyOnly.size(), lateOnlyCovered, lateOnlyIndirect, lateOnlyOther);
        for (auto &kv : otherCauses)
            std::fprintf(stderr, "[gcfree-census]   late-only other cause %s: %u\n", kv.getKey().str().c_str(),
                         kv.getValue());
        for (const std::string &n : earlyOnly)
            std::fprintf(stderr, "[gcfree-census]   EARLY-ONLY (unsound early verdict): %s\n", n.c_str());
        m->removeAttr(kEarlyAttr);
        m->removeAttr(kReasonAttr);
    }
};

} // namespace

namespace eco {

std::unique_ptr<Pass> createEcoEarlyGcFreeCensusPass() {
    return std::make_unique<EcoEarlyGcFreeCensusPass>();
}

std::unique_ptr<Pass> createEcoEarlyGcFreeCensusReportPass() {
    return std::make_unique<EcoEarlyGcFreeCensusReportPass>();
}

} // namespace eco
