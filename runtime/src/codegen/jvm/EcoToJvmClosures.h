//===- EcoToJvmClosures.h - Closure classes and closure sites (eco to JVM) ---===//
//
// A function value on the JVM is an object, and calling one in the general way
// costs a virtual call and often a box for each number. This component
// looks at the whole module before any function body is converted, and decides
// which classes of function values the program needs and how each application of
// a function value can reach its target most directly.
//
// A few terms, which the names here use:
//
//   * The target of a closure is the function it calls. The target's leading
//     parameters are the captures, fixed when the closure is created. The other
//     parameters are its stage, the arguments it still takes when created.
//   * A partial application gives a closure fewer arguments than its stage takes.
//     The result is a closure that holds them. PAP is short for it.
//   * A letter stands for the kind of a value that crosses a closure's boundary:
//     `J` an Int, `D` a Float, `C` a Char, and `O` anything else, as an object. A
//     Bool is an `O`, boxed as a `Boolean`.
//   * A signature is one letter for each argument, `_`, and the letter of the
//     result, such as `JO_J`.
//
// Every closure is an instance of a subclass of `eco.runtime.Closure`, which is
// written in Java and has several methods, called entries, that apply it:
//
//   * `call1` to `call4` take and return objects, so numbers are boxed.
//   * `sat` takes exactly the arguments of the stage, boxed, in one array.
//   * `call_<signature>` is a typed entry. Values of the letters `J`, `D` and `C`
//     are passed and returned raw, and those of letter `O` as objects. The 78
//     signatures of the runtime set are declared by `Closure` itself. Up to
//     `MaxProgramEntries` more, the program set, are chosen for each program, by
//     how many sites would use them, and declared by a generated class, `Fn`.
//   * `sat_<signature>` is a typed tail. It takes the leading arguments boxed in an
//     array, and the last one or two as a typed entry does. The signature is that
//     of those last ones and the result.
//
// A closure may be called through any `call` entry that its class has, whatever
// number of arguments its stage takes. The inherited bodies box arguments where
// they need to, and make a partial application or call the result again where the
// number of arguments does not match. They are not complete without an override.
// For a stage of `m` arguments, up to four, the inherited `call<m>` and `sat` only
// call each other. For a longer stage the inherited `sat` throws. So a class that
// can have objects must define `sat` or, for up to four arguments, `call<m>`. The
// other entries that a generated closure class defines are there to save boxing.
//
// The generated classes, whose names here leave out the program's package:
//
//   * `Fn` is the abstract base of the others. For each signature of the program
//     set it has a `call_<signature>` with a general body, and a static
//     `boxed_<signature>` that does the same for any closure, one that is not an
//     `Fn` included.
//   * `fn/caps/Caps<layout>` is an abstract class for one capture layout, which is
//     the list of the captures' types. It holds them in fields `c0`, `c1` and so on.
//   * `fn/<target>` is a class for one closure key: a target, its number of
//     captures, and which of them are the closure itself or, for closures created
//     together, a closure of the group. It extends its layout's class, or `Fn` if it
//     has no captures. Its entries call the target's static method. The name is the
//     target's symbol, escaped and cut if it is long, with `~v<i>` added for each
//     key after its first.
//   * `fn/<target>~p<k>` is a typed PAP class. It holds the captures and `k`
//     arguments in typed fields. One is made only where a partial application is
//     known to be of that key, and an argument of the stage or the result has a
//     letter other than `O`.
//
// A wide target, one with more than 255 parameter slots, takes one `Object[]`. Its
// closure class extends `Fn`, keeps the captures boxed in an array `cs`, and
// overrides only `sat`. It has no typed PAP classes. A kernel function is a target
// like any other.
//
// An application site takes the first of these that fits; `SiteForm` lists them in
// detail:
//
//   * The closure is traced to its creation. A trace follows definitions only, from
//     an `eco.papExtend` that has the attribute `remaining_arity` and gives at least
//     one argument but fewer than it says to the closure it extends, until it
//     reaches an `eco.papCreate`. It never passes a block argument, so the values it finds
//     dominate the site. The target is called directly if the site gives more
//     arguments than the closure takes and the target is not wide, or if the site
//     has `remaining_arity` and gives that many. If it gives at least one argument
//     but fewer than that, and there is a typed PAP class for the result, an object
//     of the class is made. None of these reads a field of a closure.
//   * The front end has stamped the site with the function to call. The stamp
//     (`_fast_evaluator` with `_capture_abi`) proves the capture layout, but not the
//     class: it names one member of a group of closures with the same capture types
//     and code, and another member may arrive. So, if there are captures, the site
//     casts to the layout's class and reads them by position. Then it calls the
//     named function. A stamp with `_pap_prefix` is for a partial application, and
//     is guarded by a test for the typed PAP class. A stamp is used only at a site
//     that has `remaining_arity` and gives that many arguments. It is passed over if
//     the named function is wide, or if the plan does not have, or cannot tell, the
//     class whose fields the site would read.
//   * Otherwise the site makes the entry choice, by the kinds of its own arguments
//     and result. A signature in the runtime set uses its typed entry. For one in
//     the program set, a closure that is an `Fn` is called through its typed entry,
//     and any other through the static `boxed_<signature>`. For the remaining
//     signatures, one to four arguments use `call<n>`, and none or more than four
//     use the static `Closure.apply`. The attribute `_stage_hint` is not used.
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

/// The largest number of signatures in the program set.
constexpr size_t MaxProgramEntries = 32;
/// The largest number of arguments of a signature in the program set. Sites of five to this many arguments can then
/// use a typed entry instead of `Closure.apply`.
constexpr size_t MaxProgramEntryArity = 8;
/// The largest stage arity at which a closure without captures is one shared object. The native lowering shares
/// closures up to the same arity. A wide target's closures are not shared.
constexpr size_t MaxSharedArity = 20;
/// The largest number of bytes that an escaped target symbol may have and still be used whole in a class name.
constexpr size_t MaxNameBytes = 200;
/// The largest number of bytes kept of an escaped symbol longer than `MaxNameBytes`. A suffix then tells it apart.
constexpr size_t CutNameBytes = 180;

/// The internal name of the Java base class of closures.
constexpr const char *ClosureC = "eco/runtime/Closure";

/// Returns the letter of a value of kind `k`: `J`, `D`, `C` or `O`. An `I1` gives `O`, because a Bool crosses a
/// closure's boundary boxed. Every `I32` gives `C`.
char letterOf(SsaKind k);
/// Returns the signature of a function with these parameters and this result.
std::string signatureOf(const std::vector<SsaKind> &params, SsaKind result);
/// Returns whether every letter of `sig` is `O`. No typed entry exists for such a signature.
bool allBoxed(const std::string &sig);
/// Returns whether `sig` is in the runtime set.
bool inRuntimeSet(const std::string &sig);
/// Returns the runtime set, in the order in which `Closure.TYPED_ENTRIES` lists it in Java.
///
/// It holds every signature of one or two arguments except those whose letters are all `O`. The two lists are written
/// by hand and must agree. The reference stays valid until the process exits.
const std::vector<std::string> &runtimeSet();
/// Returns the number of arguments of `sig`, or 0 if it has no `_`.
size_t sigArity(const std::string &sig);
/// Returns the descriptor of the entry `call_<sig>`. `sig` must be a signature as `signatureOf` makes it.
std::string entryDesc(const std::string &sig);
/// Returns the descriptor of a method that takes `n` objects and returns one, as `call<n>` does.
std::string boxedEntryDesc(size_t n);

/// The generated class for one closure key.
///
/// The captured slots are the target's first `n` parameters. A self slot holds the closure itself. A sibling slot holds
/// a closure made by the same `eco.papCreateGroup`, which can also be the closure itself. In a class that is not wide,
/// each has a field in the layout's class, but the constructor has no parameter for either: it stores `this` in a self
/// slot, and null in a sibling slot, which the code that creates the group fills before any of its closures is used.
///
/// `target` points into the `SymbolMap` that the plan was built with and is valid as long as that is unchanged.
struct ClosureClass {
    std::string name;              ///< Internal name.
    const FuncSym *target = nullptr; ///< Not null in a class that belongs to a plan.
    size_t n = 0;                  ///< The number of captured slots, self and sibling slots included.
    std::vector<bool> self;        ///< For each captured slot, whether it is a self slot.
    std::vector<bool> sibling;     ///< For each captured slot, whether it is a sibling slot.
    size_t m = 0;                  ///< The stage arity.
    bool wide = false;             ///< Whether the target takes its arguments as one `Object[]`.
    bool instance = false;         ///< Whether the one object of the class is in its static field `INSTANCE`.
    bool group = false;            ///< Whether the key was first met in an `eco.papCreateGroup`.
    std::string sig;               ///< The stage's signature, or empty if `m` exceeds `MaxProgramEntryArity`.
    std::string caps;              ///< Internal name of the layout's class. Empty if `n` is 0 or the target is wide.

    /// Returns the descriptor of the constructor. It takes the captures in order without the self and sibling slots.
    /// If the target is wide, it takes one `Object[]` for all `n` slots, or nothing if `n` is 0. The code that creates
    /// the closure writes the self slots of that array after the constructor has run.
    std::string ctorDesc() const;
    /// Returns the descriptor of the field for captured slot `i`, which must be less than `n`. It has no meaning for a
    /// wide target, whose captures have no fields of their own.
    std::string fieldDesc(size_t i) const;
};

/// The abstract class that holds the captures of the closure classes with one capture layout, except those of wide
/// targets.
///
/// A stamped site knows the layout of the closure it is given, but not its target. Because the fields are declared
/// here, by position, it can read them all the same.
struct CapsClass {
    std::string name;              ///< Internal name. Ends in `Caps` and the letters, a run shortened: `CapsO3J`.
    std::string letters;           ///< One for each slot: `O`, `J`, `D`, `C`, or `Z` for an `i1`, which is held raw.
    /// For each slot, whether it is a self or sibling slot in some class of the layout. Its field is written after this
    /// class's constructor has run, and so is not final.
    std::vector<bool> late;

    /// Returns the descriptor of the field for slot `i`, which must be less than the number of letters.
    std::string fieldDesc(size_t i) const;
    /// Returns the descriptor of the constructor. It takes the stage arity, the code of the stage's result kind, and a
    /// value for every slot.
    std::string ctorDesc() const;
};

/// A typed PAP class: a closure class applied to the first `k` arguments of its stage.
///
/// Its flat slots are the captures of the closure class followed by the held arguments, each in a field of this class.
/// They are the target's leading parameters. The functions take the closure class that `base` names, as `K`.
struct PapClass {
    std::string name;     ///< Internal name.
    size_t base = 0;      ///< The closure class, as a position in the plan. `ClosurePlan::baseOf` finds it.
    size_t k = 0;         ///< The number of held arguments, at least 1 and less than the stage arity.
    std::string sig;      ///< The signature of what the stage still takes, or empty above `MaxProgramEntryArity`.

    /// Returns the descriptor of the constructor, which takes every flat slot in order, self slots included.
    std::string ctorDesc(const ClosureClass &K) const;
    /// Returns the descriptor of the field for flat slot `i`, which must be less than `K.n + k`.
    std::string fieldDesc(const ClosureClass &K, size_t i) const;
};

/// How a closure value was made: the `eco.papCreate` that created it and the partial applications since.
///
/// `traceDef` makes one. It refers to ops of the module and must not be used once one of them has been erased. Its flat
/// slots are the creation's captured slots followed by the arguments that the partial applications gave.
struct Trace {
    mlir::Operation *create = nullptr;     ///< The `eco.papCreate`. Not null in a trace from `traceDef`.
    std::vector<mlir::Operation *> chain;  ///< The `eco.papExtend` ops, the one applied first in front.
    size_t held = 0;                       ///< The number of arguments that `chain` gave.

    /// Returns the value in flat slot `i`: an operand of the creation, the created closure itself for a self slot, or
    /// an argument of the chain. Returns a null value if `i` is not less than `captures() + held`.
    mlir::Value slot(size_t i) const;
    /// Returns the number of captured slots of the creation, self slots included.
    size_t captures() const;
    /// Returns whether flat slot `i` is a self slot of the creation.
    bool isSelf(size_t i) const;
};

/// Returns how the closure `v` was made, or `std::nullopt` if its definitions do not show it. `v` must not be null.
///
/// Only `eco.papCreate` and partial `eco.papExtend` ops are followed. A partial extension has `remaining_arity` and
/// gives at least one argument but fewer than that. There is no trace through a block argument or any other op, nor
/// when the creation's attributes do not fit its operands or leave no argument to take.
std::optional<Trace> traceDef(mlir::Value v);

/// The ways to lower an application site, which is an `eco.papExtend` or an indirect `eco.call`.
///
/// A site without the attribute `remaining_arity` is `Entry` or `DirectOver`.
enum class SiteForm {
    /// The entry choice, by the kinds of the site's arguments and result.
    Entry,
    /// The site has `remaining_arity` and gives that many arguments, and the closure is traced: the creation's target
    /// is called with the trace's slots and the site's arguments.
    Direct,
    /// The closure is traced and given more arguments than it still takes: the target is called with the first
    /// `SitePlan::split` of them, and the entry choice applies its result to the rest. The target is not wide.
    DirectOver,
    /// Stamped, without captures: the named function is called, and the closure is not read.
    StampedBare,
    /// Stamped, with captures: the closure is cast to the layout's class, its captures are read, and the named function
    /// is called. There is no other path for a closure of another layout.
    Stamped,
    /// Stamped as a partial application: if the closure is an instance of the typed PAP class, its fields are read and
    /// the named function is called. Otherwise the entry choice.
    StampedPap,
    /// The site has `remaining_arity` and gives at least one argument but fewer than that, the closure is traced, and
    /// the plan has a typed PAP class for the result: an object of the class is created.
    TypedPap,
};

/// The decision for one application site.
///
/// The members that the form does not use keep their initial values. `callee` points into the `SymbolMap` and the other
/// pointers into the `ClosurePlan` that made this, so it must not outlive either.
struct SitePlan {
    SiteForm form = SiteForm::Entry;
    const FuncSym *callee = nullptr;     ///< The function called. Null for `Entry` and `TypedPap`.
    const ClosureClass *cls = nullptr;   ///< The class that `pap` applies. Null for the forms without `pap`.
    const CapsClass *caps = nullptr;     ///< The layout's class for `Stamped`, else null.
    const PapClass *pap = nullptr;       ///< The typed PAP class for `StampedPap` and `TypedPap`, else null.
    std::optional<Trace> trace;          ///< Present for `Direct`, `DirectOver` and `TypedPap`.
    std::string sig;                     ///< The signature made from the kinds of the site's arguments and result.
    size_t nargs = 0;                    ///< The number of arguments given at the site.
    size_t split = 0;                    ///< For `DirectOver`, how many of them the target takes after the trace's.
};

/// The decision for one `eco.project.closure`, which reads a slot of a closure.
///
/// The pointers refer to the `ClosurePlan` that made this, which must outlive it.
struct ProjectPlan {
    /// Where the value is found.
    ///
    /// `Traced`: in `trace`, at the op's index. No field of a closure is read.
    /// `Lambda`: in a captured slot of the closure, read through `caps`, or through `wide` for a wide target.
    /// `Held`: every other case. The value is taken to be an argument held by a partial application of a closure
    /// without captures, which is not checked. It is read from a field if the closure is found to be of a class of
    /// `paps`, and otherwise through the closure's method `heldValue`.
    enum Kind { Traced, Lambda, Held } kind = Held;
    std::optional<Trace> trace;                   ///< Present for `Traced`.
    const CapsClass *caps = nullptr;              ///< For `Lambda`, the layout's class. Null if the target is wide.
    const ClosureClass *wide = nullptr;           ///< For `Lambda` of a wide target, its class, else null.
    std::vector<const PapClass *> paps;           ///< For `Held`, the typed PAP classes to test. May be empty.
};

/// The closure classes of one module, and the decision for each of its closure sites.
///
/// `build` fills an empty plan and must be called only once. The other functions are for a plan that it has filled
/// without an error. The plan keeps a pointer to the `SymbolMap` and finds the ops of the module by address. Both must
/// outlive its use, the map must not change, and the ops that create closures must not be erased.
///
/// The pointers and references that the functions return are to parts of the plan, and are valid as long as it is.
/// A copy of a plan has parts of its own, so a class of one must not be given to the other. A
/// moved-from plan may only be assigned to or destroyed.
///
/// A plan is for one thread, since the counters are changed through a `const` plan without a lock.
class ClosurePlan {
public:
    /// Fills the plan for `module`. `package` is the prefix of the generated classes' names and must end in `/`.
    ///
    /// Appends a message to `errors` for each problem found and returns whether there was none. After a failure the
    /// plan must not be used. Among the problems are a closure whose target is not in `syms`, has no result or is a
    /// CAF; attributes that disagree with the target's parameters or, for an `eco.papCreate`, with its operands; a self
    /// or sibling slot whose parameter is not an object; and a class first needed by a group whose target is wide. The
    /// operands of a group are not checked.
    bool build(mlir::ModuleOp module, const SymbolMap &syms, const std::string &package,
               std::vector<std::string> &errors);

    /// Returns the class of the closure made by the `eco.papCreate` `create`, or null if the plan does not have the op.
    const ClosureClass *classOfCreate(mlir::Operation *create) const;
    /// Returns the class of closure `i` of the `eco.papCreateGroup` `group`, or null if the plan has none.
    const ClosureClass *classOfSibling(mlir::Operation *group, size_t i) const;
    /// Returns the class for `K` applied to `k` arguments, or null if there is none or `K` is null. `K` must otherwise
    /// be a class of this plan.
    const PapClass *papOf(const ClosureClass *K, size_t k) const;
    /// Returns the class of the capture layout of `K`, a class of this plan whose `caps` is not empty.
    const CapsClass &capsOf(const ClosureClass &K) const;
    /// Returns the class of the layout made by the first `n` parameters of `t`, or null if no closure class has that
    /// layout. `t` must have at least `n` parameters.
    const CapsClass *capsOfLayout(const FuncSym &t, size_t n) const;
    /// Returns the closure class that `p`, a class of this plan, is a partial application of.
    const ClosureClass &baseOf(const PapClass &p) const { return classes[p.base]; }
    /// Returns the classes whose target has the MLIR symbol `target` and that have `n` captured slots. There can be
    /// several, which differ in their self and sibling slots.
    std::vector<const ClosureClass *> classesOf(const std::string &target, size_t n) const;
    /// Returns whether `sig` is in the program set.
    bool inProgramSet(const std::string &sig) const;

    /// Decides how to lower `op`, an `eco.papExtend` or an indirect `eco.call`, whose first operand must be the
    /// closure. The decision is computed anew at each call.
    SitePlan planSite(mlir::Operation *op) const;
    /// Decides how to lower `op`, an `eco.project.closure`. The decision is computed anew at each call.
    ProjectPlan planProject(mlir::Operation *op) const;

    /// Adds the generated classes to `builder`: `Fn`, the layout classes, the closure classes in the order their keys
    /// were found, and the typed PAP classes by name.
    ///
    /// Returns an empty string, or a message for the first error. Classes finished before the error are not taken back.
    std::string emitClasses(ModuleBuilder &builder) const;

    /// Returns the plan's classes as text for the symbol map, one line each, with parts separated by tabs.
    ///
    /// A line starts with `@fn` (the program set follows the name), `@closure`, `@caps` or `@pap`, and the lines come
    /// in that order. `@closure` lines give the target's MLIR symbol as it is, without escapes.
    std::string mapText() const;
    /// Returns one line, without a line end, with counts of the classes, the sites by form, the closure creations by
    /// `eco.papCreate`, and the partial applications that needed no object. The names it gives to the forms after
    /// `Direct` are wrong.
    std::string statsText() const;

    /// Counts for `statsText`, which the conversion of the functions adds to. They are `mutable` because it has only a
    /// `const` plan. They count `eco.papCreate` ops that needed no object, used a shared one or created one, and
    /// partial applications that needed no object. A function that is converted more than once is counted each time.
    mutable size_t creates_elided = 0, creates_shared = 0, creates_new = 0, extends_elided = 0;

    /// Returns the internal name of `Fn`.
    const std::string &fnClass() const { return fn_class; }
    /// Returns the program set, the signatures used by the most sites first.
    const std::vector<std::string> &programSet() const { return program_set; }
    /// Returns the number of generated classes, `Fn` included.
    size_t classCount() const { return classes.size() + caps.size() + paps.size() + 1; }

private:
    const SymbolMap *syms = nullptr;         ///< The map given to `build`, not owned. Null before that.
    std::string fn_class;                    ///< The package and `Fn`.
    std::string fn_package;                  ///< The package and `fn/`.
    std::vector<ClosureClass> classes;       ///< In the order in which the module first needs each key.
    std::map<std::string, size_t> by_key;    ///< From a key, as text that `keyClass` makes, to `classes`.
    std::map<std::string, std::vector<size_t>> by_target; ///< From a target's symbol to `classes`, in their order.
    llvm::DenseMap<mlir::Operation *, size_t> create_class;            ///< From an `eco.papCreate` to `classes`.
    llvm::DenseMap<mlir::Operation *, std::vector<size_t>> group_class; ///< The same for each closure of a group.
    std::vector<CapsClass> caps;             ///< Sorted by letters.
    std::map<std::string, size_t> caps_index; ///< From a layout's letters to `caps`.
    std::vector<PapClass> paps;              ///< Sorted by name.
    std::map<std::pair<size_t, size_t>, size_t> pap_index; ///< From a position in `classes` and `k` to `paps`.
    std::vector<std::string> program_set;    ///< Most used first, equal counts by text.
    std::map<std::string, size_t> site_counts; ///< For `statsText`: from a name for a sort of site to a count.

    /// Returns the position in `classes` of the class for a key, adding the class if the key is new.
    ///
    /// `self` and `sibling` must each have `n` elements, and `n` must be less than the number of `t`'s parameters. `t`
    /// must have a result. It must belong to the symbol map, because the class keeps a pointer to it. `group` is
    /// recorded only in a new class, and a new class for a wide `t` in a group adds a message to `errors`.
    size_t keyClass(const FuncSym &t, size_t n, const std::vector<bool> &self, const std::vector<bool> &sibling,
                    bool group, std::vector<std::string> &errors);
    /// Emits the entry choice for the closure in `recv` and at least one argument, inside a generated method.
    ///
    /// `args` has one local for each argument letter of `sig`, holding the value as a typed entry takes it. The result
    /// is left on the stack, as the result letter of `sig` says.
    void emitApply(MethodBuilder &cb, Local recv, const std::vector<Local> &args, const std::string &sig) const;
    /// Adds one method of `Fn` to `cw` for `sig`, a signature of the program set: the static `boxed_<sig>` if
    /// `is_static`, and otherwise `call_<sig>`. Returns an empty string or an error message.
    std::string emitProgramEntry(ClassBuilder &cw, const std::string &sig, bool is_static) const;
    /// Returns whether `K` applied to `k` arguments may have a typed PAP class: `K` is neither wide nor first met in a
    /// group, `k` is from 1 to less than the stage arity, and an argument of the stage or the result has a letter other
    /// than `O`. It does not say whether the class was made.
    bool papQualifies(const ClosureClass &K, size_t k) const;
};

} // namespace eco::jvm::closures

#endif // ECO_JVM_ECOTOJVMCLOSURES_H
