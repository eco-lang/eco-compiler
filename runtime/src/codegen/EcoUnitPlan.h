//===- EcoUnitPlan.h - Cut a program into lazily lowered units ------------===//
//
// The lazy JIT (plans/eco-run-jit-05-lazy-engine.md) lowers a program one
// *unit* at a time, the first time one of its functions is called. A unit is a
// *head* function plus callees certain to run whenever the head runs, so that
// one first call lowers what the call will need anyway, and calls inside a
// unit go directly to the bodies instead of through stubs.
//
// A callee is certain to run with its caller when its call sits in a block
// every path from the caller's entry to a return passes through (the entry and
// its chain of immediate post-dominators), or in a loop that contains such a
// block or is entered from one (Julia's rule). Indirect calls and addresses
// taken do not count.
//
// Membership is a function of each function's own facts, never of the order
// anything is visited in (plans/incremental-front-end-03-order-free-output.md
// B8d, CGEN_106): a function g joins the unit of its *sole caller* f when f is
// the only function calling g directly, the call is certain to run with f,
// nothing else names g (no address taken, no global initialiser refers to it)
// and g is not `__eco_init_globals` or `main`. These sole-caller edges form
// trees; each tree is a unit, taken breadth first from its root with children
// in byte-wise name order while the unit's op count stays within the cap; a
// child past the cap heads a unit of its own with its subtree. So a new caller
// of g moves g (two units change), and growing a function can split only its
// own tree. A unit's members are its head, then the others in name order.
//
// Unit ids follow the heads in a fixed order: depth-first pre-order over
// direct calls from `__eco_init_globals`, then from `main`, then from every
// other defined function in byte-wise name order; unit 0 holds
// `__eco_init_globals` and the next units the code `main` reaches first. Ids
// are not part of any cache key (the module name is `eco-unit-<head>`).
//
// The plan depends only on the module, so it is the same at every
// optimisation level, in eager and lazy mode, with any number of compile
// threads, and with or without a cache (CGEN_106).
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

namespace eco {

/**
 * One defined function of the program, as the lazy engine knows it.
 */
struct IndexedFunction {
    std::string name;          // LLVM name; "main" is recorded as "eco_main"
    std::string mlirName;      // the name in the MLIR module ("main" for eco_main)
    uint32_t unit = 0;         // the unit holding it
    uint32_t ops = 0;          // EcoSplit's cost: ops nested in the function, plus one
    bool lazyCallable = true;  // false: the resolver cannot preserve its arguments
    std::string abiReason;     // why lazyCallable is false
};

/**
 * Every defined function of the program, in module order; a function's
 * position is its index `i` (the stub and slot number).
 */
struct ProgramIndex {
    std::vector<IndexedFunction> functions;
    llvm::StringMap<uint32_t> byName;   // by `IndexedFunction::name`
};

/**
 * One unit: function indices, the head first, then the other members in
 * byte-wise name order.
 */
struct Unit {
    std::vector<uint32_t> members;
    uint64_t ops = 0;          // the members' op counts summed
    bool pinned = false;       // holds a function that is not lazy-callable
};

/**
 * The unit plan of one program.
 */
struct UnitPlan {
    ProgramIndex index;
    std::vector<Unit> units;   // units[0] holds __eco_init_globals, units[1] eco_main, when present
    unsigned maxOps = 0;       // the cap used
};

// The default unit size cap in ops, set by 05's step 13.4 (the smallest cap within 2 % of the
// best total time over Bench's short and work-small probes and the JIT E2E suite).
constexpr unsigned kDefaultUnitMaxOps = 1024;

// Reads `ECO_JIT_UNIT_MAX_OPS`: unset gives `kDefaultUnitMaxOps`; 0 gives one
// function per unit (so does 1); a decimal number up to 4294967295 sets the
// cap; anything else is an error naming the variable.
llvm::Expected<unsigned> unitMaxOpsFromEnvironment();

// Builds the unit plan of `module`, an LLVM-dialect module after the MLIR
// pipeline, with the cap `maxOps`. Reads the module only. Returns an error if
// the module defines both `main` and `eco_main`.
llvm::Expected<UnitPlan> buildUnitPlan(mlir::ModuleOp module, unsigned maxOps);

// The unit plan as bytes, for eco-run's program cache (plans/eco-run-tiering-12-lazy-cached-
// startup.md A2, item `plan`): every field of every function and unit, and the cap. Deterministic.
std::string encodeUnitPlan(const UnitPlan &plan);

// Decodes `encodeUnitPlan`'s bytes. Fails, returning nothing, on any short or out-of-range field
// and on a plan that breaks CGEN_106's facts: every function in exactly one unit, its `unit` that
// unit's id, each unit's ops the sum of its members' and pinned exactly when a member is not
// lazy-callable, distinct names (`name` is `mlirName`, or `eco_main` for `main`), and
// `__eco_init_globals` in unit 0 when present. Rebuilds `byName`.
llvm::Expected<UnitPlan> decodeUnitPlan(llvm::StringRef bytes);

struct SplitFacts;

// Returns, per unit of `plan`, the ascending ids of the other units its
// members call, take the address of, or name through the initialiser of a
// global they reference, transitively through globals named by such
// initialisers (`referencedUnits` over the split facts of the plan's frozen
// module), following only symbol graph edges with a kind in `edgeKinds`. The
// data unit is never a source. With every kind it is the unit log's `refs`
// (plans/eco-run-jit-05-lazy-engine.md Design 18), and `buildSpeculationRefs`
// starts from it. Reads the facts and the plan only; thread-safe. When
// `cancel` is set while it runs, it stops early and returns an incomplete
// graph (the caller drops it).
std::vector<std::vector<uint32_t>> buildUnitRefs(const SplitFacts &facts, const UnitPlan &plan,
                                                 const std::atomic<bool> *cancel = nullptr,
                                                 uint8_t edgeKinds = symgraph::AllEdgeKinds);

// The symbol graph edges the `refs` speculation policy follows beyond the
// first step from a unit the program has called: direct calls, whether or not
// the call's function type matches the callee's (a mismatched one is the call
// of a closure whose function is known at the call site). A closure creation
// (the address of an evaluator descriptor global), any other address taken,
// and the functions a global's initialiser names are followed only in that
// first step.
//
// Why (measured 2026-12-18, llvm_assertions=OFF, 12 CPUs; data in
// benchmarks/spec-predict-loop/04-wrappers-depth/): against every kind at
// every step without wrapper transparency, the optimized compiler self-build
// took 138.0 s instead of 143.2 s and wasted 71 speculative CPU-s instead of
// 117, and the ten Bench workloads speculated 1,421 units instead of 3,742.
// The cost: Hello at -O2 exits 12 ms later (0.195 s against 0.183 s).
// Cutting further (direct calls from the first step on, or closure creations
// only where the closure is applied) made the self-build slower again.
inline constexpr uint8_t kSpeculationDeepEdgeKinds = symgraph::Call | symgraph::CallMismatch;

// Returns a reference graph the `refs` speculation policy follows
// (plans/eco-run-jit-06-speculative-lowering.md Design 5): `buildUnitRefs`
// over `edgeKinds` with closure-wrapper units made transparent. A unit whose
// members are all closure wrappers (`isClosureWrapperName`) is in no unit's
// list; a reference to one counts as references to the units it refers to
// (its wrappers' targets), followed through further such units over the same
// edge kinds, so a wrapper-only unit is lowered only on demand and the code
// behind it can still be speculated. Passing through such units adds no step.
// A unit that holds a wrapper's target as well is an ordinary unit. The
// policy's first step from a called unit follows this graph over every kind,
// each later step over `kSpeculationDeepEdgeKinds`; the unit log's `refs`
// stays `buildUnitRefs` over every kind. Thread-safe; `cancel` as for
// `buildUnitRefs`.
std::vector<std::vector<uint32_t>> buildSpeculationRefs(const SplitFacts &facts, const UnitPlan &plan,
                                                        const std::atomic<bool> *cancel = nullptr,
                                                        uint8_t edgeKinds = symgraph::AllEdgeKinds);

// Returns the certain-to-run callees of `func` (an `llvm.func` with a body),
// by symbol name, in block and op order, each once, whether or not they are
// defined. Exposed for tests.
std::vector<std::string> certainCallees(mlir::Operation *func);

} // namespace eco

#endif // ECO_UNIT_PLAN_H
