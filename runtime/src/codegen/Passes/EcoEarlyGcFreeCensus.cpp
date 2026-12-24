//===- EcoEarlyGcFreeCensus.cpp - Early GC-freedom, measured only ----------===//
//
// EcoSpanTemplate expands operations on arrays, Strings and lists into loops that may call generated functions. It
// could choose the shape of a loop better if it knew which of those functions can never start a garbage collection,
// but that is decided much later, by EcoGcFreePropagation, once the module is in the LLVM dialect. The two passes
// here measure how well the question could be answered before the expansion, by comparing an early answer with the
// late one. They only measure: the early answer goes to the report and, on request, to a file, and nothing that
// changes code reads it.
//
// A function that has to be assumed to reach a collection is "poisoned", on its own account or because it calls a
// poisoned function, as in `EcoGcFreeFixpoint.h`. A function that is not poisoned is GC-free.
//
// The first pass gives the early answer. It judges each function from its own operations, by the rules stated at
// `ownPoison`, and then spreads poison from callee to caller. It leaves its verdicts on the module in two attributes:
// one lists the GC-free functions, the other gives the cause for each poisoned one.
//
// The second pass takes the late answer from the attribute `gc-leaf-function`, which EcoGcFreePropagation gives to the
// functions it finds GC-free. It compares the functions with a body that have an early verdict and are still in the
// module under the same name, and counts three groups:
//
//   - both: GC-free early and late.
//   - early-only: GC-free early, but not marked late. These are listed by name, because an early verdict of this kind
//     would be unsafe to act on if the function can in fact collect. The late pass can also be switched off, which puts
//     functions here whatever their early verdict is worth.
//   - late-only: poisoned early, but marked late. These are what an early decision would miss. They are counted by
//     cause: "covered" if the function has the attribute `eco-cap-covered`, which means that its callers make sure
//     there is room for what it allocates; otherwise "indirect" if the early cause was an indirect call; otherwise
//     "other", with a count for each early cause.
//
// Functions poisoned in both answers appear only in the number of functions compared.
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

/// The module attribute that holds the names of the functions found GC-free early, as an array of strings.
constexpr const char *kEarlyAttr = "eco.gcfree_census.early";
/// The module attribute that maps the name of each function found poisoned early to the cause, a string. The cause is
/// the first one found in the function itself, as `ownPoison` words it, or "callee" if only its callees poison it.
constexpr const char *kReasonAttr = "eco.gcfree_census.reason";

/// Returns whether the environment variable `ECO_GCFREE_CENSUS` is set to anything other than an empty string or `0`.
/// It is read on every call.
bool censusEnabled() {
    const char *e = ::getenv("ECO_GCFREE_CENSUS");
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

/// Returns the cause for which `op` by itself poisons the function that contains it, or an empty string if it does not.
///
/// `defined` maps the name of each function that gets a verdict to its number, and `leafKernels` names the functions
/// without a verdict that are marked `eco.gc_leaf`, which declares that they never collect. The rules are:
///
///   - A direct call, by `eco.call` or `func.call`, of a function in `defined` does not poison. The callee's number is
///     appended to `callees`, once for each call, so that the callee's own verdict can count later.
///   - Any other direct call gives "kernel", unless the callee is in `leafKernels`.
///   - An `eco.call` without a callee, and an `eco.papExtend`, give "indirect".
///   - An op with regions, and a terminator, do not poison. The ops inside the regions are not looked at here.
///   - `arith` and `math` ops do not poison. Nor do the `eco` ops that the body lists as harmless, by name or by
///     prefix, except `eco.project.list_tail`, which matches a prefix but gives its own name.
///   - Any other op gives its own name.
///
/// The rules for regions and prefixes also let through ops that allocate, such as `eco.make.closure` and
/// `eco.list.filter_map`, which has regions. The callback that `eco.list.filter_map` calls is not counted either: it is
/// not appended to `callees`, so a poisoned callback does not poison the caller.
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
    // The lists below name what is let through, not what poisons, so an op that gets this far and that nobody has
    // considered counts as poison, unless its name starts with one of the prefixes. The tail of a list is tested before
    // the prefixes because taking it can allocate, unlike the other projections.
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

/// The pass that gives the early verdicts and records them on the module. It does nothing unless `censusEnabled()`.
///
/// If the environment variable `ECO_GCFREE_CENSUS_OPS` is then set, it is the path of a text file to write, for
/// finding the ops behind an early-only verdict. The file is replaced. It has one line for each function found GC-free:
/// the function's name, then the name of each kind of op in it once, `func.func` included, in no particular order,
/// separated by spaces. A file that cannot be opened or written is not reported.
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
            // A function with the attribute `is_kernel` may have a body here, but it is a stub that the lowering
            // discards. So it is judged by its `eco.gc_leaf` attribute, like a declaration.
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

/// Returns whether `fn` has a `passthrough` entry named `key`, either as a bare string or as the first element of an
/// array, which is how an attribute with a value is written.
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

/// The pass that compares the early verdicts with the late ones, prints the counts to stderr, and removes the two
/// module attributes. It runs whenever both attributes are there, whatever `ECO_GCFREE_CENSUS` says by then.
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
                continue; // It has no early verdict: a later pass made it, for example.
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
