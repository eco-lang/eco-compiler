//===- EcoUnitPlan.h - Cut a program into lazily lowered units ------------===//
//
// The lazy JIT saves the time of compiling code that a program never reaches: it lowers the program piece by piece,
// each piece when one of its functions is first called, if it was not lowered sooner. This component decides what the
// pieces are.
//
// A piece is a *unit*: one or more functions that are lowered together. By default each function is a unit of its own.
// Then an edit changes only the units of the functions it changes: whether a function shares a unit with its caller
// can depend on whether any other module calls it too. `ECO_JIT_UNIT_MAX_OPS` allows larger units, for measurements
// and tests, and the rest of this comment is about those.
//
// The first function of a unit is its *head*. The other
// members are callees that are expected to run whenever the head runs, so that one first call lowers what the call
// will need anyway, and direct calls inside the unit can go straight to the bodies instead of through stubs. A stub
// is code at the fixed address of a function. It jumps to the function's current body or, while there is none, to
// code that first has the function's unit lowered.
//
// A direct call is *certain* to run with its caller when its block is on every path from the caller's entry to a
// return, or is in a loop that contains such a block or is entered from one. This is an estimate where loops are
// concerned, because a loop may run no times and a call inside one may be conditional. Paths that never return are not
// considered, and in a function that has no path to a return only the entry block, and a loop that contains it or is
// entered from it, count. An indirect call is never certain.
//
// A function g has the *sole caller* f when f is the only function with a direct call to g. It joins the unit of f,
// size permitting, when that call is certain and no other use of g is found: no function names g other than as the
// callee of a direct call, no initializer region of a global names it, and it is neither `__eco_init_globals` nor
// `main`. A function that calls itself counts as one of its own callers, so it joins no other function's unit.
//
// The links from each function to the callees that may join its unit form trees. Each tree is cut into units by a cap
// on operation counts. Starting from the root, callees are considered breadth first, in byte-wise name order, and
// each joins if the unit's count then stays within the cap. A callee that would pass the cap becomes the head of
// another unit, which takes its callees in the same way. A head joins its own unit whatever its size, so a unit can
// be larger than the cap. Membership therefore depends only on the cap and the tree, with the sizes of its functions,
// and an edit that leaves a tree as it was leaves the membership of its units as it was, though their numbers may
// change. The exception to the tree shape is a cycle of such links, which has no root, and neither have the callees
// that hang off it. Among these functions, the least name not yet in a unit is taken as a root, and what lies below
// it and is not yet in a unit is cut in the same way, until none is left. The first head on a cycle is therefore the
// least name on it.
//
// Units are numbered in the order in which a walk first reaches one of their functions. The walk is a depth-first
// pre-order over direct calls from `__eco_init_globals`, then from `main`, then from every other defined function in
// byte-wise name order. So `__eco_init_globals` is in unit 0 when the program defines it, and, unless it reaches
// `main` through direct calls, the units of the functions it calls come before that of `main`.
//
// The plan is a function of the module and the cap only. The optimization level is not an input, and the number of
// threads that build the plan does not change it. A plan is plain data that holds nothing belonging to the module, so
// it can be stored and used without one.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_UNIT_PLAN_H
#define ECO_UNIT_PLAN_H

#include "Passes/EcoSymbolGraph.h"

#include "mlir/IR/BuiltinOps.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Support/Error.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace eco::symscan {
struct ProgramScan;
}

namespace eco {

/// One defined function of a program, with the facts about it that a unit plan records.
struct IndexedFunction {
    /// The name of the function outside the MLIR module: `mlirName`, except that `main` becomes `eco_main`. In the JIT
    /// it names the function's stub, and a compiled body has the same name after a prefix.
    std::string name;
    std::string mlirName;      ///< The symbol name in the MLIR module.
    uint32_t unit = 0;         ///< The unit that holds it, as a position in `UnitPlan::units`.
    /// The size measure that the cap applies to: the operations nested in the function, plus two, limited to the
    /// largest `uint32_t`.
    uint32_t ops = 0;
    /// Whether compiling the function can wait until it is called. It is false when a reason was found not to rely on
    /// the JIT's resolver, which runs between a first call and the function's body, to preserve all the arguments.
    bool lazyCallable = true;
    std::string abiReason;     ///< Why `lazyCallable` is false, or empty when it is true.
};

/// Every defined function of a program, in module order.
///
/// A function is identified by its position in `functions`, which is its index. The JIT numbers its stubs and slots by
/// the same index.
struct ProgramIndex {
    std::vector<IndexedFunction> functions;
    llvm::StringMap<uint32_t> byName;   ///< Maps each `IndexedFunction::name` to its index.
};

/// One or more functions that are lowered together, as set out in the file comment.
struct Unit {
    /// Function indices: the head first, then the others in byte-wise order of `IndexedFunction::name`.
    std::vector<uint32_t> members;
    uint64_t ops = 0;          ///< The sum of the members' `IndexedFunction::ops`.
    /// Whether some member is not `lazyCallable`, so that the unit must be compiled before that member is called.
    bool pinned = false;
};

/// A program's functions and the units they are divided into.
///
/// In a plan from `buildUnitPlan` or `decodeUnitPlan`, each function is in exactly one unit and no unit is empty.
/// Nothing enforces this on a plan that is changed afterwards.
struct UnitPlan {
    ProgramIndex index;
    std::vector<Unit> units;   ///< A unit's position is its number. Unit 0 holds any `__eco_init_globals`.
    unsigned maxOps = 0;       ///< The cap that the units were built with.
};

/// The cap on a unit's operation count when `ECO_JIT_UNIT_MAX_OPS` is unset: one function per unit. A higher cap lets
/// one first call lower more code and leaves fewer calls that go from one unit to another, but an edit can then move a
/// function of a module that has nothing to do with it from one unit to another.
constexpr unsigned kDefaultUnitMaxOps = 0;

/// Returns the cap that the environment variable `ECO_JIT_UNIT_MAX_OPS` sets, or `kDefaultUnitMaxOps` when it is unset.
///
/// The value must be a decimal number from 0 to 4294967295. Anything else, the empty string included, is an error that
/// names the variable. A cap of 0 or 1 gives one function per unit.
llvm::Expected<unsigned> unitMaxOpsFromEnvironment();

/// Builds the unit plan of `module` with the cap `maxOps`, which is measured as `IndexedFunction::ops` is.
///
/// `module` must be in the LLVM dialect. It is read and not modified, and must not change during the call, which may
/// use the thread pool of its context. A function that the module itself names `eco_main` is treated as `main`.
/// Returns an error if the module defines both `main` and `eco_main`.
///
/// `scan` is where it finds, or else leaves, the scan of the module (`symscan::scanOnce`). If null, it makes its own.
llvm::Expected<UnitPlan> buildUnitPlan(mlir::ModuleOp module, unsigned maxOps, symscan::ProgramScan *scan = nullptr);

/// Returns `plan` as bytes for `decodeUnitPlan`, so that it can be stored. Equal plans give equal bytes.
std::string encodeUnitPlan(const UnitPlan &plan);

/// Decodes a plan from bytes that `encodeUnitPlan` wrote. `bytes` is not kept.
///
/// Returns an error if the bytes are cut short, malformed or followed by others, or if the plan does not hold together.
/// The checks are that every function is in exactly one unit and records that unit, no unit is empty, each unit's
/// `ops` and `pinned` agree with its members, names are distinct, each `name` follows from its `mlirName`, and any
/// `__eco_init_globals` is in unit 0. Other damage is not noticed, such as members out of order or a wrong `maxOps`.
llvm::Expected<UnitPlan> decodeUnitPlan(llvm::StringRef bytes);

struct SplitFacts;

/// Returns, for each unit of `plan`, the other units it refers to, in ascending order.
///
/// A unit refers to another when one of its members calls or takes the address of a function there, or reaches one
/// through the initializers of globals, as `referencedUnits` describes. Only references with a kind in `edgeKinds`
/// (bits of `symgraph::EdgeKind`) are followed. The JIT's data unit is not part of a plan, so it has no list.
///
/// `facts` must be those of the module that `plan` was built from, and may be unbound. The facts and the plan are
/// only read, so several threads may call this with the same ones, provided that multithreading is enabled on the
/// MLIRContext of the facts, in which the call may create attributes. `bindSplitFacts` may bind the facts meanwhile,
/// but nothing else may change them or the plan.
///
/// `cancel` may be null. If it is set before or during the call, the call may stop early and return an incomplete
/// result, with nothing in it to show that. The caller must then drop it.
std::vector<std::vector<uint32_t>> buildUnitRefs(const SplitFacts &facts, const UnitPlan &plan,
                                                 const std::atomic<bool> *cancel = nullptr,
                                                 uint8_t edgeKinds = symgraph::AllEdgeKinds);

/// The kinds of reference that speculative lowering follows after its first step, when it goes from unit to unit by
/// their references.
///
/// Speculative lowering prepares code that the program may soon call. Its first step, from a unit already published
/// or given as a starting point, follows references of every kind. Later steps follow only calls whose function is
/// known at the call, directly or by its address, whether or not the call's function type matches the function's own.
/// That leaves out functions reached only by an address, such as that of a closure's evaluator descriptor, or through
/// a global's initializer. Following those at every step would reach further into code that may never run.
inline constexpr uint8_t kSpeculationDeepEdgeKinds = symgraph::Call | symgraph::CallMismatch;

/// Returns the lists of `buildUnitRefs`, except that units of closure wrappers alone are looked through.
///
/// A closure wrapper is a function that `isClosureWrapperName` accepts. It does little but call its target, so a
/// reference to one is of interest for the target. A unit whose members are all closure wrappers is in no list, and a
/// reference to it counts as references to the units it refers to in turn, by the same `edgeKinds`. Looking through
/// such a unit adds no step to a walk of the lists. The unit still has a list of its own. A unit that holds any other
/// function is treated as an ordinary one.
///
/// The parameters, use from several threads and cancellation are as for `buildUnitRefs`.
std::vector<std::vector<uint32_t>> buildSpeculationRefs(const SplitFacts &facts, const UnitPlan &plan,
                                                        const std::atomic<bool> *cancel = nullptr,
                                                        uint8_t edgeKinds = symgraph::AllEdgeKinds);

/// Returns the names of the functions whose direct calls in `func` are certain to run with it, in the sense of the file
/// comment.
///
/// `func` must be an `llvm.func`. The names are in block and operation order, each once, and include functions that
/// the module only declares. The result is empty if `func` has no body.
std::vector<std::string> certainCallees(mlir::Operation *func);

} // namespace eco

#endif // ECO_UNIT_PLAN_H
