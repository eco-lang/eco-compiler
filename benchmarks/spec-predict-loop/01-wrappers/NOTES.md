# 01-wrappers: notes

## Rule

Closure-wrapper units are transparent in the graph the `refs` speculation policy follows. A unit
whose members are ALL closure wrappers (generic entries `__closure_wrapper_*` or saturated-call
entries `__closure_sat_*`) appears in no unit's reference list, so it is never offered
speculatively and is lowered only on its first call; a reference to such a unit counts as
references to the units it refers to (its wrappers' targets), followed through further such units.
A unit that holds its wrapper's target as well (8 of Bench's 3,806 wrapper-headed units) is an
ordinary unit.

## Where the facts come from

- The graph: new `buildSpeculationRefs` (`runtime/src/codegen/EcoUnitPlan.cpp`), which takes
  `buildUnitRefs` (unchanged: `referencedUnits` over the split facts' symbol graph of the frozen
  LLVM-dialect module, after `runEcoToLLVMPipeline`), marks the wrapper-only units from the unit
  plan (`UnitPlan::units[u].members`, `IndexedFunction::mlirName`), and contracts them per source
  unit with a worklist (self excluded, result sorted, `cancel` honoured). The engine's
  `SpeculationOptions::buildRefs` (`runtime/src/jit/EcoLazyEngine.cpp`) now calls it. The unit
  log's `refs` column still comes from `buildUnitRefs` (unchanged). The unit plan (CGEN_106) is
  unchanged.
- Wrapper identity: `isClosureWrapperName` (`runtime/src/codegen/Passes.h`), an exact prefix test
  against `kClosureWrapperPrefix` / `kClosureSatEntryPrefix`. The closure lowering
  (`EcoToLLVMClosures.cpp`, `getOrCreateWrapper` and `satEntryName`) now builds its names from the
  same two constants, so the emitter and the test cannot drift (the emitted names are byte-for-byte
  the same as before). Why names and not the evaluator descriptors alone: a descriptor's generic
  entry is a wrapper only for typed targets; for `eco.allocate_closure`, `eco.make_closure` and an
  args-array target the descriptor (`getOrCreateEvalDescForFunc`, or a target that is "its own
  wrapper") names the real function itself, so "named by an `__eco_evaldesc_*` initialiser" does
  not separate wrappers from real code. The two prefixes are made only by those two name builders;
  names starting with `__` belong to the code generator (checked on Bench's and the compiler's unit
  logs: the only `__` functions are `__closure_sat_*`, `__closure_wrapper_*`, `__eco_*`).
- A wrapper's target is NOT parsed from its name: it is whatever the wrapper unit refers to in
  `buildUnitRefs` (a wrapper's body calls only its target plus runtime declarations, which are not
  units).

## Constants

None. No tuning rows: nothing was tuned, on any set.

## Tests (written first, seen failing on a stub `buildSpeculationRefs` = `buildUnitRefs`)

`test/jit/JitSpeculationTest.cpp`, module `kClosureWrappers` (eco dialect: a `papCreate` of
`@Target`, applied only under a volatile flag that is 0, so the pipeline makes both
`__closure_wrapper_typed_Target_ri` and `__closure_sat_Target_n1_ri`, each a one-function unit):

- `JitSpec/RefsWrappersGraph`: `buildUnitRefs[main]` names both wrapper units and not `Target`'s;
  in `buildSpeculationRefs` no list names a wrapper unit, `main`'s names `Target`'s unit, each
  wrapper's names `Target`'s. Before the change: failed at `!has(r, w) && !has(r, s)`.
- `JitSpec/RefsWrappersRun`: policy refs, 1 speculative thread, main started but not run; waits
  until `Target` is lowered speculatively (a `unitBegins` hook with `currentLoweringReason()`),
  then no speculative root starts with `__closure_`. Before the change: failed at that check (the
  wrappers were lowered speculatively first).

## What it does NOT do

- No change to policy `plan` (speculates in plan order, wrappers included) or to seeds.
- No change to the unit plan, cache keys, the order of the speculative queue, reach (3), the quiet
  stop, or edge kinds (Address/Call edges are followed as before).
- Mixed units (wrapper plus its target) stay speculable, as the protocol asks.
- Docs touched: HEAP_103 (one clause naming `buildSpeculationRefs`), theory
  `backend/native-drivers.md` (one parenthesis).
