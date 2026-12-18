# 02-wrappers-calls: notes

## Rule

Method 01 (a unit whose members are all closure wrappers is transparent: never offered on its own;
reaching it counts as reaching what it reaches) PLUS: the graph the `refs` speculation policy
follows has only direct-call edges. A unit's list holds the units its members call directly
(`symgraph::Call`, and `CallMismatch`: the callee is a statically known function called through
its own address with another function type); no `Address` edge is followed, so a closure creation
(the address of an `__eco_evaldesc_*` global), any other address taken (a stored function
pointer), and a global's initialiser are never followed, and no global is entered at all.

## Through a transparent wrapper: how a reference is decided

The contraction of 01 now runs over the call-only unit graph, so a path u -> w -> t through a
wrapper-only unit w is followed only when every edge on it is a call:

- A closure creation of `f` in u is `addressof @__eco_evaldesc_W` (an `Address` edge to a
  global); the descriptor's initialiser names `f`'s wrappers (`Address`). That reference is "make a
  closure", not "call f", so under "direct calls only" it is dropped at its first edge: u reaches
  neither the wrappers nor `f`. (01 followed it: u -> evaldesc -> wrapper unit, contracted to f.)
- A unit that is a wrapper (lowered on demand when a closure is applied: the call comes from the
  runtime or an indirect call, not from u) calls its target directly (`Call`), so when the wrapper
  is published its list offers `f`. That is the one way the call-only graph reaches a closure's
  target, and it is consistent: the wrapper's body is a call of `f`.
- A direct call of a wrapper (u `Call` w, w `Call` f) would be followed through w to `f`: a call of
  a wrapper runs its target. (None was seen; the code generator names wrappers only in evaluator
  descriptors, `isClosureWrapperName` in `Passes.h`.)
- A known closure's fast call (`emitFastClosureCall`, `EcoToLLVMClosures.cpp`: `addressof @f` used
  only as the callee of an indirect `llvm.call`) is `Call` or, when the call's type differs from
  f's converted signature, `CallMismatch`: both are calls of `f` and are followed.

## Where the facts come from

- Edge kinds: `symgraph::Graph::outKind` of the split facts' symbol graph
  (`runtime/src/codegen/Passes/EcoSymbolGraph.{h,cpp}`, `collect`), over the frozen LLVM-dialect
  module after `runEcoToLLVMPipeline` (`EcoProgramLoader.cpp` step 2). What it records: `Call` for a
  direct `llvm.call @f`, and for an `addressof @f` whose every use is the callee of an indirect
  `llvm.call` with f's function type; `CallMismatch` for the same with a different function type;
  `Address` for every other reference (any other use of an `addressof`, an `addressof` of a global,
  any non-callee symbol attribute). An edge is the `|` of every way its source refers to its target.
- `referencedUnits` (`runtime/src/codegen/EcoSplit.{h,cpp}`) takes an edge-kind set (`edgeKinds`,
  default `symgraph::AllEdgeKinds`, new in `EcoSymbolGraph.h`) and follows an edge only when its
  kinds meet the set, from members and from the globals reached. A reference to a global is always
  `Address`, so the call-only set enters no global.
- `buildUnitRefs` (`runtime/src/codegen/EcoUnitPlan.{h,cpp}`) passes the set through (default every
  kind: the unit log's `refs`, unchanged byte for byte). `kSpeculationEdgeKinds = Call |
  CallMismatch` (`EcoUnitPlan.h`). `buildSpeculationRefs` (01's function) now starts from
  `buildUnitRefs(facts, plan, cancel, kSpeculationEdgeKinds)` and contracts wrapper-only units as
  01 did. The engine (`EcoLazyEngine.cpp`, `SpeculationOptions::buildRefs`) already calls it (01).
- Wrapper identity: unchanged from 01 (`isClosureWrapperName`, `Passes.h`, the names
  `EcoToLLVMClosures.cpp` builds from the same constants).
- Unit plan (CGEN_106), cache keys, the unit log's `refs`, reach (3), the quiet stop, the queue
  order: unchanged.

## Constants and the one decision: `CallMismatch` counts as a call

No numeric constants. The one choice is whether a mismatched call is followed. Decided on the
development set only (Bench), before any measurement row, from a throwaway dump (a temporary
test case, removed before the freeze, that wrote `buildUnitRefs` of `bench-opt.mlir` per single
edge kind; plan identical to eco-run's: 0 of 6,652 unit heads differ from the baseline unit log)
joined with the baseline D2 unit logs (`predloop-inputs/baseline/probe/*.ulog.*`, 11 rows). Over
the units each row called (plus start-up units), counting targets per kind
(`/tmp/ecorun/predloop/02-wrappers-calls/analysis/kinds.txt`, script `.../scripts/kinds.py`):

| edge kind (exclusive) | targets (sum of 11 rows) | first-called | rate |
|---|---|---|---|
| `Call` | 951 | 561 | 59 % |
| `CallMismatch` only | 15 | 14 | 93 % |
| `Address` only | 6,555 | 300 | 5 % (every one a wrapper-only unit) |

Bench has 140 mismatch-only edges (139 units) against 7,394 call and 4,282 address edges. A
mismatched call is a call of a known function (a closure applied where its function is known) and
is called more often than an ordinary direct call, so it is followed. No tuning rows were run.

## Tests (written first, seen failing with `kSpeculationEdgeKinds = AllEdgeKinds`, i.e. 01's graph)

`test/jit/JitSpeculationTest.cpp` (failing run: `/tmp/ecorun/predloop/02-wrappers-calls/failfirst.txt`):

- `JitSpec/RefsCallsGraph` (new): an LLVM-dialect main that calls `@called` directly, `@mismatched`
  through its address with another function type, stores `@taken`'s address, and calls
  `@viaGlobal` through a global's initialiser. `buildUnitRefs[main]` names all four;
  `buildSpeculationRefs[main]` is exactly {called, mismatched}. Failed first at
  `!has(spec[m], taken) && !has(spec[m], viaGlobal)`.
- `JitSpec/RefsCallsRun` (replaces 01's `RefsWrappersRun`): main calls `@Called` and creates a
  closure of `@Target`; under policy refs `Called` is lowered speculatively and, in the following
  second, neither `Target` nor any `__closure_*` is. Failed first at that check (01 speculated
  `Target`).
- `JitSpec/RefsWrappersGraph` (01's, changed for 02): main, which only creates the closure, no
  longer refers to `Target`; each wrapper's list still offers `Target`. Failed first at
  `!has(spec[m], t)`.
- `JitSpec/RefsRun` (existing test, changed): its program `many_units_2000.mlir` reaches its 2,000
  functions only through the global `@table`'s initialiser, which this method deliberately no
  longer follows, so its `specLowered >= 50` could never hold. Its assertions are unchanged; it now
  runs a generated program (`directCallsModule`: 200 functions, main calls 50 of them directly,
  each call in a conditional block, result 167825). `JitSpec/RefsGraph` (buildUnitRefs follows a
  global's initialiser) is unchanged and still passes: the unit log's graph is unchanged.

## What it does NOT do

- No change to policy `plan`, seeds, reach, the quiet stop, the queue order or the unit plan.
- It does not tell which closures are applied (method 03's idea): every closure target is reached
  only once one of its wrappers is called on demand.
- It does not follow a call through a pointer loaded from a global or a closure (no static target).
- Docs: HEAP_103's clause on `buildSpeculationRefs` and the theory sentence in
  `design_docs/theory/backend/native-drivers.md` (both from 01) now say "direct calls".
