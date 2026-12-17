//===- EcoUnitPlan.h - Cut a program into lazily lowered units ------------===//
//
// The lazy JIT (plans/eco-run-jit-05-lazy-engine.md) lowers a program one
// *unit* at a time, the first time one of its functions is called. A unit is a
// *head* function plus the callees certain to run whenever the head runs, so
// that one first call lowers what the call will need anyway, and calls inside
// a unit go directly to the bodies instead of through stubs.
//
// A callee is certain to run with its caller when its call sits in a block
// every path from the caller's entry to a return passes through (the entry and
// its chain of immediate post-dominators), or in a loop that contains such a
// block or is entered from one (Julia's rule). Indirect calls and addresses
// taken do not count. Heads are visited in a fixed order: depth-first
// pre-order over direct calls from `__eco_init_globals`, then from `main`,
// then from every other defined function in byte-wise name order. A head not
// yet placed starts a unit, which then takes, breadth first, each certain
// callee not yet placed while its op count stays within the cap.
//
// The plan depends only on the module, so it is the same at every
// optimisation level, in eager and lazy mode, with any number of compile
// threads, and with or without a cache (CGEN_106). Unit ids are assigned in
// construction order: unit 0 holds `__eco_init_globals` and unit 1 `main`
// when they exist.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_UNIT_PLAN_H
#define ECO_UNIT_PLAN_H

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
 * One unit: function indices, the head first, then the certain callees in
 * the order they were added.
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

struct SplitFacts;

// Returns, per unit of `plan`, the ascending ids of the other units its
// members call, take the address of, or name through the initialiser of a
// global they reference, transitively through globals named by such
// initialisers (`referencedUnits` over the split facts of the plan's frozen
// module). The data unit is never a source. One builder for the unit log's
// `refs` (plans/eco-run-jit-05-lazy-engine.md Design 18) and the `refs`
// speculation policy (plans/eco-run-jit-06-speculative-lowering.md Design 5).
// Reads the facts and the plan only; thread-safe. When `cancel` is set while
// it runs, it stops early and returns an incomplete graph (the caller drops it).
std::vector<std::vector<uint32_t>> buildUnitRefs(const SplitFacts &facts, const UnitPlan &plan,
                                                 const std::atomic<bool> *cancel = nullptr);

// Returns the certain-to-run callees of `func` (an `llvm.func` with a body),
// by symbol name, in block and op order, each once, whether or not they are
// defined. Exposed for tests.
std::vector<std::string> certainCallees(mlir::Operation *func);

} // namespace eco

#endif // ECO_UNIT_PLAN_H
