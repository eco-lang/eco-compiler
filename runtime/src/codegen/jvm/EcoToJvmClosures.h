//===- EcoToJvmClosures.h - closure classes and closure sites (eco -> jvm) ---===//
//
// design_docs/jvm-backend/closures-and-calls.md is the contract (plans/jvm-phase4-03-closure-lowering.md;
// master plan G1-G7). A closure is an instance of a subclass of the abstract eco.runtime.Closure:
//
//   * one final class per closure *key* (target symbol, captures, self-capture slots, group sibling
//     slots), eco/program/fn/<sanitized symbol>[~v<i>], extending the program's eco/program/Fn: its
//     captures are typed fields c<i>, a self slot is `this`, a sibling slot a non-final Object field;
//     it overrides call<m> (m <= 4) and its typed entry call_<sig> when sig is in R or P, or sat
//     (m > 4); a capture-free class of stage arity <= 20 has a shared INSTANCE (§4);
//   * a wide target (over 255 parameter slots) keeps its captures boxed in `cs` and overrides only
//     sat (§4.7); a kernel target is a target like any other, with its flattened arity (§4.8);
//   * a typed PAP class <K>~p<k> for each (K, k) that some typed partial application builds (§5.2):
//     traced to K's papCreate, with a primitive held value, remaining parameter or result;
//   * eco/program/Fn, abstract, declares the program's typed entries P (up to 32 signatures outside
//     the runtime's set R, ranked by the sites that call them through the entry choice, ties by
//     text), each with a boxing default body and a static boxed_<sig> slow path (§3.2).
//
// The plan is built over the whole module before any function is converted (ClosurePlan::build):
// keys in module order, then the typed PAP pairs, then P (which needs every site's form). Site
// forms (§6): a closure value is traced through its definitions only (an eco.papCreate, then typed
// partial eco.papExtends; never through block arguments, so every value the trace names dominates
// the site): a saturating site so traced is a direct invokestatic of the creation's target with
// its capture operands, the partial applications' arguments and the site's (G4); a typed partial
// one so traced builds the typed PAP class. A stamped site (_fast_evaluator + _capture_abi) reads
// the captures from the stamped key's class unguarded (`checkcast K`, a proven fact natively), or,
// with `_pap_prefix`, behind `instanceof K~p<k>`. Everything else takes the entry choice by the
// site's own SSA kinds: Closure.apply above four arguments, call<N> for all-boxed signatures, an
// unguarded call_<sig> for R, a guarded Fn.call_<sig> for P, else boxed call<N>. `_stage_hint` is
// never read.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_ECOTOJVMCLOSURES_H
#define ECO_JVM_ECOTOJVMCLOSURES_H

#include "JvmSsaBuilder.h"
#include "JvmSymbols.h"
#include "JvmTypes.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Operation.h"
#include "mlir/IR/Value.h"
#include "llvm/ADT/DenseMap.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace eco::jvm::closures {

// The program's typed entries: at most this many signatures (closures-and-calls.md §5.4), of at most this many
// parameters (a site of five to eight arguments with a program signature calls its typed entry instead
// of Closure.apply).
constexpr size_t MaxProgramEntries = 32;
constexpr size_t MaxProgramEntryArity = 8;
// A capture-free closure of at most this stage arity is one shared object (HEAP_033).
constexpr size_t MaxSharedArity = 20;
// A class name built from a symbol longer than this is cut (closures-and-calls.md §6.1).
constexpr size_t MaxNameBytes = 200;
constexpr size_t CutNameBytes = 180;

constexpr const char *ClosureC = "eco/runtime/Closure";

// The letter of a kind at a closure boundary: J Int, D Float, C Char, O anything else (Bool too).
char letterOf(SsaKind k);
// "<param letters>_<result letter>".
std::string signatureOf(const std::vector<SsaKind> &params, SsaKind result);
// True when every letter of `sig` is O (no typed entry exists for it).
bool allBoxed(const std::string &sig);
// True for the 78 signatures declared on eco.runtime.Closure (Closure.TYPED_ENTRIES, §3.1).
bool inRuntimeSet(const std::string &sig);
// The runtime set in declaration order.
const std::vector<std::string> &runtimeSet();
// The parameter count of `sig`.
size_t sigArity(const std::string &sig);
// The descriptor of entry call_<sig>: "(<params>)<result>".
std::string entryDesc(const std::string &sig);
// The descriptor of call<n>: n Objects to an Object.
std::string boxedEntryDesc(size_t n);

/**
 * One generated class per closure key (closures-and-calls.md §6).
 */
struct ClosureClass {
    std::string name;              // Internal name.
    const FuncSym *target = nullptr;
    size_t n = 0;                  // Captured slots (before the stage).
    std::vector<bool> self;        // Per captured slot: holds the closure itself (no field).
    std::vector<bool> sibling;     // Per captured slot: a group sibling (public non-final Object field).
    size_t m = 0;                  // Stage arity.
    bool wide = false;             // The array convention (§4.7).
    bool instance = false;         // Has a shared INSTANCE (§4.3).
    bool group = false;            // A papCreateGroup sibling.
    std::string sig;               // Stage signature (m <= MaxProgramEntryArity), else "".
    std::string caps;              // Its capture-layout base class (n > 0, not wide), else "".

    // The constructor's descriptor (final fields in index order; wide: an Object[] or nothing).
    std::string ctorDesc() const;
    // The field descriptor of captured slot i.
    std::string fieldDesc(size_t i) const;
};

/**
 * The abstract base class of every target class with one capture layout (closures-and-calls.md §6.2): it
 * holds the captures c0..c<n-1> at their JVM types, so that a stamped site, whose stamp proves the
 * layout `_capture_abi` (not the closure's class: AbiCloning stamps a layout group's
 * representative), reads them by position, as natively.
 */
struct CapsClass {
    std::string name;              // eco/program/fn/caps/Caps<RLE>.
    std::string letters;           // Per slot: O, J, D, C, or Z (an i1).
    std::vector<bool> late;        // Per slot: written after the constructor (a self or sibling slot of some member).

    // The field descriptor of slot i.
    std::string fieldDesc(size_t i) const;
    // The constructor's descriptor: (I<every slot>)V.
    std::string ctorDesc() const;
};

/**
 * A typed partial application class K~p<k> (closures-and-calls.md §7.2).
 */
struct PapClass {
    std::string name;     // Internal name.
    size_t base = 0;      // Index of K in ClosurePlan::classes.
    size_t k = 0;         // Held arguments.
    std::string sig;      // Remaining stage signature (m - k <= 4), else "".

    // The constructor's descriptor (every flat slot n + k in order).
    std::string ctorDesc(const ClosureClass &K) const;
    // The field descriptor of flat slot i < n + k.
    std::string fieldDesc(const ClosureClass &K, size_t i) const;
};

/**
 * A closure value traced through its definitions (no block arguments) to its creation.
 */
struct Trace {
    mlir::Operation *create = nullptr;     // The eco.papCreate.
    std::vector<mlir::Operation *> chain;  // Typed partial eco.papExtends, innermost first.
    size_t held = 0;                       // Arguments the chain applied.

    // Flat slot i (< num_captured + held): a capture operand (the creation's result at a self index)
    // or a chain argument.
    mlir::Value slot(size_t i) const;
    // The number of captured slots of the creation.
    size_t captures() const;
    // True when flat slot i is a self-capture index of the creation.
    bool isSelf(size_t i) const;
};

// The trace of `v`, or nullopt.
std::optional<Trace> traceDef(mlir::Value v);

/**
 * How an eco.papExtend (or an indirect eco.call) is lowered (closures-and-calls.md §8).
 */
enum class SiteForm {
    Entry,       // The entry choice by the site's SSA kinds.
    Direct,      // Traced saturating: invokestatic of the creation's target (G4).
    DirectOver,  // Traced over-saturating: invokestatic of the target with its stage's arguments
                 // (`split` of the site's), then the entry choice for the rest on the result.
    StampedBare, // Stamped, no captures: invokestatic of _fast_evaluator (the closure is not read).
    Stamped,     // Stamped: checkcast Caps<layout>, getfield captures, invokestatic.
    StampedPap,  // Stamped with _pap_prefix: instanceof K~p<k> guard, else the entry choice.
    TypedPap,    // Traced typed partial: new K~p<k>.
};

struct SitePlan {
    SiteForm form = SiteForm::Entry;
    const FuncSym *callee = nullptr;     // Direct / Stamped*: the method called.
    const ClosureClass *cls = nullptr;   // StampedPap / TypedPap: K.
    const CapsClass *caps = nullptr;     // Stamped: the capture layout's class.
    const PapClass *pap = nullptr;       // StampedPap / TypedPap.
    std::optional<Trace> trace;          // Direct / TypedPap.
    std::string sig;                     // The site's signature (its SSA kinds).
    size_t nargs = 0;                    // New arguments.
    size_t split = 0;                    // DirectOver: the arguments the target's stage takes.
};

/**
 * How an eco.project.closure is lowered (closures-and-calls.md §10).
 */
struct ProjectPlan {
    enum Kind { Traced, Lambda, Held } kind = Held;
    std::optional<Trace> trace;                   // Traced: the slot is trace->slot(index).
    const CapsClass *caps = nullptr;              // Lambda: the capture layout read by position.
    const ClosureClass *wide = nullptr;           // Lambda of a wide target: its class (`cs`).
    std::vector<const PapClass *> paps;           // Held: guarded typed PAP classes, then heldValue.
};

/**
 * The module's closure classes and site decisions.
 */
class ClosurePlan {
public:
    // Builds the plan; appends errors (an unknown target, an inconsistent key) to `errors`.
    bool build(mlir::ModuleOp module, const SymbolMap &syms, const std::string &package,
               std::vector<std::string> &errors);

    // The class of an eco.papCreate, or nullptr.
    const ClosureClass *classOfCreate(mlir::Operation *create) const;
    // The class of sibling i of an eco.papCreateGroup, or nullptr.
    const ClosureClass *classOfSibling(mlir::Operation *group, size_t i) const;
    // The typed PAP class (K, k), or nullptr.
    const PapClass *papOf(const ClosureClass *K, size_t k) const;
    // The capture-layout class of target class K (K.caps must be set).
    const CapsClass &capsOf(const ClosureClass &K) const;
    // The capture-layout class of the leading `n` parameters of `t`, or nullptr when no class has it.
    const CapsClass *capsOfLayout(const FuncSym &t, size_t n) const;
    // The target class a typed PAP class extends the application of.
    const ClosureClass &baseOf(const PapClass &p) const { return classes[p.base]; }
    // The classes of `target` with `n` captured slots.
    std::vector<const ClosureClass *> classesOf(const std::string &target, size_t n) const;
    // True when `sig` is one of the program's typed entries.
    bool inProgramSet(const std::string &sig) const;

    // The form of an eco.papExtend or indirect eco.call.
    SitePlan planSite(mlir::Operation *op) const;
    // The form of an eco.project.closure.
    ProjectPlan planProject(mlir::Operation *op) const;

    // Emits eco/program/Fn, the target classes in key order and the typed PAP classes by name.
    std::string emitClasses(ModuleBuilder &builder) const;

    // Lines describing the classes, for the symbol map (--emit-map).
    std::string mapText() const;
    // Site and creation counts (--method-stats).
    std::string statsText() const;

    // Creation counters, kept by the function converters (the conversion is sequential).
    mutable size_t creates_elided = 0, creates_shared = 0, creates_new = 0, extends_elided = 0;

    const std::string &fnClass() const { return fn_class; }
    const std::vector<std::string> &programSet() const { return program_set; }
    size_t classCount() const { return classes.size() + caps.size() + paps.size() + 1; }

private:
    const SymbolMap *syms = nullptr;
    std::string fn_class;                    // <pkg>Fn.
    std::string fn_package;                  // <pkg>fn/.
    std::vector<ClosureClass> classes;       // Key order (module order of first appearance).
    std::map<std::string, size_t> by_key;    // Key text -> class.
    std::map<std::string, std::vector<size_t>> by_target; // Target -> its classes, in key order.
    llvm::DenseMap<mlir::Operation *, size_t> create_class;            // eco.papCreate -> class.
    llvm::DenseMap<mlir::Operation *, std::vector<size_t>> group_class; // eco.papCreateGroup -> siblings.
    std::vector<CapsClass> caps;             // Sorted by name.
    std::map<std::string, size_t> caps_index; // Letters -> caps.
    std::vector<PapClass> paps;              // Sorted by name.
    std::map<std::pair<size_t, size_t>, size_t> pap_index; // (class, k) -> paps.
    std::vector<std::string> program_set;    // P, in rank order.
    std::map<std::string, size_t> site_counts; // Site form -> count (statsText).

    // The class of key (target, n, self, sibling slots), created on first use.
    size_t keyClass(const FuncSym &t, size_t n, const std::vector<bool> &self, const std::vector<bool> &sibling,
                    bool group, std::vector<std::string> &errors);
    // Emits the application of the closure in `recv` to `args` (one local per letter of `sig`), leaving the
    // result of `sig`'s result letter on the stack: the entry choice of §6, in a generated method.
    void emitApply(MethodBuilder &cb, Local recv, const std::vector<Local> &args, const std::string &sig) const;
    // Emits Fn's call_<sig> (instance) or boxed_<sig> (static).
    std::string emitProgramEntry(ClassBuilder &cw, const std::string &sig, bool is_static) const;
    // The typed PAP (K, k) a typed partial site would build, when one qualifies (ignoring whether the
    // class was made).
    bool papQualifies(const ClosureClass &K, size_t k) const;
};

} // namespace eco::jvm::closures

#endif // ECO_JVM_ECOTOJVMCLOSURES_H
