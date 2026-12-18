# 03-wrappers-applied-cold: notes

## Rule

Method 01 (a unit whose members are all closure wrappers is transparent: never offered on its own;
reaching it counts as reaching what it reaches) PLUS two drops, decided on the eco dialect before
the pipeline lowers it: (a) a closure creation is followed only when the closure is applied
(applied locally, passed to a higher-order kernel operation or a kernel, or passed to a parameter
that its function applies, to a fixpoint over the program); a closure only stored, returned or
captured is not followed. (b) References inside a `case` arm that crashes or builds an error value
are not followed. Direct calls and every other reference (globals' initialisers, other addresses
taken) are followed as in 01.

## Where the facts come from

- **The analysis** (new `runtime/src/codegen/EcoSpeculationHints.{h,cpp}`, `computeSpeculationHints`):
  one pass over the defined `func.func`s of the eco-dialect module, in parallel (`forEachChunk`),
  then a serial fixpoint. Run by `prepareLoweringModule` (`runtime/src/jit/EcoProgramLoader.cpp`,
  step "1b", timed as the LoweringStats scope `speculation hints`) after parse/verify and BEFORE
  `runEcoToLLVMPipeline` (step 2), only when the resolved policy is `refs` (`loadProgram` now passes
  the resolved policy in). Nothing is written into the IR.
  - Sites: `eco.call` with `callee`, `eco.papExtend` with `_fast_evaluator` (direct calls);
    `eco.papCreate` `function` and each sibling of `eco.papCreateGroup` (closure creations).
  - Closure use (`useOf`): the value is followed through `eco.case` / `scf.if` results (their
    yields) and `scf.while` carried values (init operands, `scf.condition`, the after region's
    `scf.yield`). Applied when it is an operand of `eco.papExtend` (the closure or an argument),
    of an `eco.call` without callee or of a call to a function the module only declares (a
    kernel), or of a callback op (`eco.list.map/map2..5/indexed_map/filter/foldl/foldr/any/all/
    sort_with/filter_map`, `eco.array.map/indexed_map/initialize/foldl/foldr`,
    `eco.string.foldl/foldr/any/all/map/filter`, `eco.parser.is_sub_char`); passed when it is
    argument i of an `eco.call` of a defined function (then applied iff that function's parameter
    i is applied). Any other use (construct, tuple, record, list, box, store_global, papCreate
    capture, return, ...) is not an application.
  - Parameters: the same `useOf` on each entry-block argument; the fixpoint propagates "applies"
    from a callee's parameter to every caller parameter passed to it (sorted edge list, worklist).
  - Cold arm: a region of `eco.case` or `scf.if` whose own operations (not nested deeper) include
    `eco.crash`, `llvm.unreachable`, an `eco.call` of `Eco_Kernel_Crash_crash*` or
    `Elm_Kernel_Debug_todo*`, or an `eco.construct.custom` / `eco.make.custom` whose `constructor`
    is `Err` or contains `Error`. A site is cold when any enclosing arm is cold.
  - Table: per function, the defined functions it names only through sites that are cold or
    closure creations not applied, and through no other symbol reference of any of its operations
    (`symgraph::forEachSymbolRef`; e.g. a callback op's `callee` keeps its target). Type
    `DroppedReferences` (`EcoSplit.h`): `DenseMap<StringAttr, SmallVector<StringAttr>>`, names
    uniqued in the module's context (which the engine keeps), carried by function name: the eco
    names survive the pipeline for ordinary functions, lambdas and `$cap` clones.
- **Carrying it**: `PreparedLowering::hints` -> `LazyEngineOptions::speculationDropped` ->
  `SpeculationOptions::buildRefs` (`EcoLazyEngine.cpp`) -> `buildSpeculationRefs(facts, plan,
  dropped, cancel)` (`EcoUnitPlan.cpp`) -> `buildUnitRefs(..., dropped)` -> `referencedUnits(...,
  dropped)` (`EcoSplit.cpp`).
- **Applying it** (`referencedUnits`, over the split facts' symbol graph of the frozen LLVM-dialect
  module): a member's own edge to a function listed for it is skipped, and so is its edge to a
  global every reference of which leads to defined functions all listed for it, directly or through
  closure wrappers (`isClosureWrapperName`): that is the `__eco_evaldesc_*` descriptor a closure
  creation names (its initialiser names the wrapper and sat entries, whose bodies call the target).
  A global that refers to another global is never skipped. Edges out of globals are all followed.
  Then 01's contraction of wrapper-only units runs as before.
- Unchanged: the unit plan (CGEN_106), the lowered module, objects, cache keys, the unit log's
  `refs` (`buildUnitRefs` without `dropped`), reach (3), the quiet stop, queue order, policy `plan`.

## What is recognised (dev set; analysis dump, `raw/dev-drops.txt`)

| program | closure sites | applied | cold sites | (function, target) pairs dropped | functions with drops | analysis time |
|---|---|---|---|---|---|---|
| bench-opt | 2,636 | 1,230 | 0 | 1,356 | 855 | 4.0 ms (pipeline 709 ms) |
| bench-dev | 2,473 | 1,187 | 0 | 1,236 | 729 | 3.2 ms |
| hello-opt / dev | 17 | 4 | 0 | 13 | 9 | 0.2 / 0.1 ms |

- Part (b) has NO cold site on the development set: Bench has no crash call, and its 8 `Err`
  constructions share no arm with a reference site; Hello has none. So (b) is not exercised (nor
  tuned) on the dev set; it acts only on the evaluation program (the compiler has `Eco_Kernel_Crash_crash`
  calls and `Err` / `*Error*` constructors).
- Not recognised: unnamed constructors (nullary ones are numbered constants); error types not named
  `Err`/`*Error*` (e.g. elm/parser's `Bad`, the compiler's `Cerr`/`Eerr`/`RErr` - deliberately, these
  are ordinary backtracking paths); Elm functions that crash by convention (`System_IO_crashOnError`,
  `crashFailure`); `eco.joinpoint`/`eco.jump` and block-argument flow (1 joinpoint in the compiler);
  closures that flow into another closure's captures and are applied there (captured = not followed,
  as the method states); `eco.allocate_closure` / `eco.make_closure` (not emitted by the front end;
  their references stay followed).

## Definition choices (development set only, before any measurement row)

The study's definition (`/tmp/ecorun/pred/bin/ecoparse.py`, `build.py`) was the reference. Where
this one differs, the change follows the closure further and was fixed before any run:
- flow through `eco.case`/`scf.if` results and `scf.while` carried values (the study followed only
  direct SSA uses, so a higher-order function written as a tail-recursive loop, which the front end
  makes an `scf.while`, never "applied" its parameter);
- parameters: an argument passed to a kernel or to an unknown closure counts as applied (as the
  study counted closures there, `passed_kernel` / `arg_to_closure`), so closures and parameters use
  one rule;
- error constructors: exactly the brief's `Err` or `*Error*` (the study's wider regex, with `^Bad`,
  `Problem`, `Fail`, ..., and its "Reporting module callee" arms are not used).

Check on the development set (`scripts/devdrops.py` over a throwaway dump of the 01 and 03 graphs
of `bench-opt.mlir` / `hello-opt.mlir`, made by a temporary test case removed before the freeze,
`scripts/devdump-test.cpp`; the plans match the baseline unit logs head for head), joined with the
baseline D2 unit logs and the ref Hello unit log of 02's diagnosis: of the targets the 01 graph
offers from the units each run published, 03 keeps 1,071 (sum of 11 Bench rows; 53.7 % later
first-called) and drops 2,639 (1.7 % first-called: `Bench_lambda_102$cap`, `_37$cap`, `_56$cap`,
`_68`, `_4907`, closures stored in the benchmark table and applied later). Hello: keeps 20 (75 %),
drops 6 (1 called: `Hello_lambda_33$cap`, which the baseline also lowered on demand). No constants;
no tuning rows.

## Tests (written first; seen failing against a stub `computeSpeculationHints` returning no drops)

`test/jit/JitSpeculationTest.cpp` (failing run: `/tmp/ecorun/predloop/03-wrappers-applied-cold/failfirst.txt`,
4 of 8 `JitSpec/Refs*` failed, each at its negative check; with the analysis 8/8 pass):
- `JitSpec/RefsAppliedClosure`: main applies a closure of @Applied and only stores one of @Stored;
  the 03 graph has Applied's unit, not Stored's; the unit log graph has both wrappers. Failed first at
  `!hasUnit(spec[m], s)`.
- `JitSpec/RefsParamApplied`: a closure passed to @apply1, which passes it to @apply2, which applies
  it, is followed (fixpoint); one passed to @keepIt, which stores it, is not; the direct calls are
  followed. Failed first at `!hasUnit(spec[m], k)`.
- `JitSpec/RefsColdArms`: a three-arm `eco.case`: the call of @Cold in the arm ending in
  `Eco_Kernel_Crash_crash_Int` and of @ErrCold in the arm building `Err` are dropped; @Warm and
  @Both (also called from the crash arm) are kept. Failed first at `!hasUnit(spec[m], c)`.
- `JitSpec/RefsHintsRun`: end to end through `loadProgram` (the loader computes the hints, the
  engine's graph uses them): under refs @Applied is lowered speculatively and @Stored is not within
  the following second. Failed first at `!lowered("Stored")`.
- 01's `kClosureWrappers` module changed: main applies its stored closure directly (`papExtend` of
  `%pap` instead of a reload from the global), because a closure reachable only through a global is
  exactly what this method no longer follows; without the change `RefsWrappersRun` would wait for a
  `Target` that is never offered. Its assertions are unchanged and both 01 tests pass.

## What it does NOT do

- No change to direct calls, global initialisers or other address-taken references (kept as 01).
- No interprocedural flow through returns or captures (a combinator that captures its function
  argument in a returned closure does not "apply" it).
- No change to policy `plan`, seeds, reach, the quiet stop, the queue order, the unit plan, cache
  keys or AOT output; no new IR attribute.
- Docs: HEAP_103's clause on `buildSpeculationRefs` and the theory sentence in
  `design_docs/theory/backend/native-drivers.md` (both from 01) name the hints.
- New source file: `runtime/src/codegen/EcoSpeculationHints.cpp` (listed in
  `runtime/src/codegen/CMakeLists.txt`, `EcoNativeDriverStatic`); restoring `ref` needs
  `cmake --preset build`.
