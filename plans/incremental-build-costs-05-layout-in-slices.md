---
status: partial
updated: 2026-12-27
remaining: "LS1 to LS5 are built and pass the plan's gates (loop-check optimized, dev and on the compiler; unit-cache; incremental-build --edits all, --replay 20 and --unit-cache verify; elm-tests). Owed, on the user's go: full, the bootstrap, heap-validate."
---

# Part 05: a slice hashes the layouts its code can read

Part of `incremental-build-costs-00-master.md`.

## Aim

Today the digest of a type holds the layout of every custom type inside it, so one new constructor in
`Compiler.Config` changes the slice of every function that handles a record which contains that type:
118 units are generated again and 2 come out different. After this part a type's digest holds the
layout of the type itself and not of the types it only contains. A unit is generated again when a layout
its code can read has changed, and a check stops the compiler if code generation reads any other.

## What we know

M = measured, R = read in the code, E = estimated. Machine: Intel Xeon 6521P, 24 CPUs, 15 GB RAM,
in a container; single runs; the compiler compiled by itself, with the 27 edits of
`test/incremental/edits/MANIFEST.tsv`.

`nl-e5` adds the constructor `ParallelFast` to the enum `ParallelOpt`. `ParallelOpt` is a field of
`NativeConfig`, which is part of `EcoConfig`, which is part of the code generator's context.

| Fact about `nl-e5` | Value | |
|---|---|---|
| Specs whose slice changes | 1,279 of 45,580 | M |
| of them through the node (c1), the rows (c3), the shallow entries (c4) | 1,266, 228, 893 | M |
| Specs whose code changes | 5 | M |
| Units generated again | 118 | M |
| Units whose fragment changes | 2 | M |
| MLIR phase, against a warm build with nothing changed | 6.4 s against 4.3 s | M |
| Time spent on the 118 units (nodes, lambdas, sorting, encoding, cache write) | about 2.4 s | M |
| of it for units that did not change | about 2.3 s | E, by unit count and op count |
| Cost of one more unit | about 21 ms | M, fit over the edits |

- **The gain is front-end time only.** `eco run` keys what a fragment lowered to on the fragment's
  bytes (JITC_008), so it lowers again only the 2 fragments that change, before this part and
  after it. (R)
- **The other 26 edits gain nothing.** `x12-e4` adds a record field and regenerates 140 units, and all
  140 fragments change. (M)
- **The cause is one recursion.** `Slices.digestWith` (`Slices.elm:788`) passes the context on to the
  element, field and argument types, so `layoutHash` (`:879`) is added at every depth. (R)
- **It already stops at constructor fields.** `layoutHash` hashes the field types with `shapeDigest`
  (`:780`), which has no layouts. So a spec that mentions `type Box = Box Inner Int` and not `Inner`
  has a slice that does not cover the layout of `Inner` today. The cache already relies on the claim
  this plan needs, for constructor fields. No gate checks it directly. (R)

**No prototype was built.** The number of units after the change is not measured. It cannot be below 2.
Specs that mention `ParallelOpt` itself still change, which should be a few units (E).

## Design

### The rule

A type is **mentioned** by a spec if the slice walk hashes it on its own (`typeE`, `Slices.elm:713`): the
type of each expression, parameter, capture and path step, the types in the spec's rows, and the types
in the entries of the specs it refers to.

| Part of a mentioned type | Layout in the digest today | After |
|---|---|---|
| The type itself, if custom | yes | yes |
| Arguments and result of a function type | yes | yes, by the same rule |
| List element, tuple element, record field, argument of a custom type | yes, at every depth | no, only its shape |
| Field types of a constructor | no | no |

The shape is the home, name and arguments, so a digest still tells `List A` from `List B`.

Function types keep the layouts of their parts because code generation takes function types apart
(`Mono.decomposeFunctionType`, `Context.residualResultType` `:1276`, `Context.closureResultType` `:1298`)
and looks up the layout of a part that may be mentioned nowhere else.

**The alternative, rejected:** walk the node and add a layout only at a construction, a case or a projection.
It would save a little more, but the walk would have to repeat every decision of the code generator, and
each new read there would be a silent hole. The rule above needs one claim, and the claim can be checked.

### The claim

> Every layout that generating a unit reads is that of a type the unit's slices mention, or of an
> argument or result, at any depth of arrows, of a function type they mention.

"Layout" is five tables: `ctorShapes`, `printShapes` and `erasedKeys` in `ctx.typeRegistry`, and
`ctx.nullable` and `ctx.tagged`. `layoutHash` covers a type's entry in all five. For the types of a
constructor's fields it covers the shape. That is enough: readers take only the stored kind of a field
(Int, Float, Char or boxed), which follows from the field's type and not from its layout.

### Every way code depends on a layout

Found by searching `GenerateMlir` for the five tables and their accessors. File names are relative to
`compiler/src/Compiler/GenerateMlir/`. The last column names the edit of step LS3 for the case.

| # | Dependence | Read at | Type it is read for | Where the slice has it after the change | Edit |
|---|---|---|---|---|---|
| 1 | Construction at a call: null word, bare or tagged form, inline allocation | `Expr.elm:4031`, `:4095` | result type of the call | c1, the call's type. The callee's own shape is its `ctorBySpec` row, in c4 | `build` |
| 2 | Construction held as a value aggregate | `Expr.elm:7091`, `:7095` | result type of the call | c1 | `build` |
| 3 | The constructor's own function | `Functions.elm:1801`, `:1881`, `:1894`; slots from the node at `:625` | result of the constructor's function type | c1: the node's shape, and the function type's result | `build` |
| 4 | Projection of a constructor field: untag, slot, unboxed or boxed, layout attribute | `Patterns.elm:656`, `:702`, `:836`, `:846` | the container, `getMonoPathType subPath` | c1: `pathE` (`Slices.elm:1420`) hashes the type of every step and of the root | `field-kind`, with `projectionLayouts` on |
| 5 | Unbox of a one-constructor type | `Patterns.elm:973`, `:1005`, `:1022` | as 4 | as 4 | none: the payload's type is the type of the path, so an edit that changes it changes c1. Guard only |
| 6 | Type of a path that still has a type variable | `Patterns.elm:1097` | as 4. The type it returns comes from the shape and is used only for its ABI type (`Expr.elm:6216`, `TailRec.elm:1717`) | as 4 | none: unit test |
| 7 | Tag tests, null tests | `Patterns.elm:195`, `:213` | `dtPathType` | c1: `dtPathE` (`Slices.elm:1438`), every step. A constructor's tag is also in the test itself | `new-ctor` |
| 8 | Dispatch of a case on a tagged union | `Expr.elm:6505`, `TailRec.elm:1294` | `dtPathType` | as 7 | `new-ctor` |
| 9 | Logical types on a function op, for parameters and captures | `LogicalTypes.elm:135`, called from `Functions.elm` and `Lambdas.elm:509`, `:553` | the parameter or capture. Only a one-constructor type is described, and its fields only by kind | c1: `paramE`, `captureAbiE` (`Slices.elm:1318`), the captured expressions | `second-ctor`, `capture` |
| 10 | The same, for results | same calls | result of the function type, or the body's type | c1: the function type's result, or the body | `result-only` |
| 11 | Parameter of a loop split into slots | `TailRec.elm:495` | the parameter, if it has one constructor with 2 to 6 fields | c1: `paramE` | guard only |
| 12 | `List.filterMap` as an op: how its callback's `Maybe` is held | `Functions.elm:1227` | result of the first parameter's function type | c1: a result inside a mentioned function type | `callback` |
| 13 | Struct return and parameter split of this spec | `StructReturn.elm:167`, `ParamSplit.elm:204` | decided for the whole program before any unit | c3: `sretE` (`Slices.elm:953`), `slotPlanE` (`:972`) hold the decision and the slots | none: the row is in c3 whatever the digest holds |
| 14 | The same for a callee: which worker is called and how results are bound | `Expr.elm:7487` | the callee's row | c4: the callee's entry has its rows and signature (`shallowOf`, `:434`) | none: the row is in c4 whatever the digest holds |
| 15 | Null words and constants for constructors without fields, constant thunks, hashed workers | `arity0BySpec`, `hashedPromoted` | the callee's row | c3 and c4, a thunk's or template's body in full | none: the row is in c3 and c4 whatever the digest holds |
| 16 | Bodies that bytes fusion copies | the reads above, on another spec's body | types in that body | c5: the inline entry (`inlineOf`, `:457`) hashes the body as c1 does | `encoder`, with `projectionLayouts` on |
| 17 | Record create, access and update; tuples | `Types.computeRecordLayout` (`Types.elm:419`), `computeTupleLayout` | the record or tuple itself. A part counts only as Int, Float, Char or boxed | no layout table is read. The shape has the kinds | `carried` |
| 18 | Equality, comparison, hashing, `Debug.toString` | `CompareSpan.elm:67`, `Expr.elm:8462` go into tuples, lists and records by their types, and hand a custom type to the runtime with its descriptor's symbol | none in the unit. The symbol is a hash of the type's name (CGEN_114) | the descriptor holds the layout (row 19) | `shown` |
| 19 | Type descriptors | `TypeTable.elm:762` to `:829`, `:1113` to `:1225` | every registered type, and its erased form | not in a unit. The pool is generated by every build. A reused unit registers its types again (`Backend.elm:1350`), and the types nested in them are found from this build's shapes (`Context.elm:768`) | `shown` |
| 20 | Erased wrappers, choice of nullable and tagged types, inliner, global optimizer | before code generation, on the whole program in every build | - | what they did to a node is in c1, what they chose is in the five tables | `null-word`. None for erasure: it rewrites the types and paths in the node, so c1 changes |
| 21 | Constructor census | `CtorCensus.elm:206` | all | the cache is off with it (`Backend.elm:926`) | none |
| 22 | Calls that decoder fusion builds, `D.map f`, `D.andThen f` | `BytesFusion/Emit.elm:2055`, then as row 1 | what is left of `f`'s type after its arguments (`uncurryReturnType`, `:2172`) | c1: a result inside `f`'s function type; for a global also its signature, in c4 | `decoder` |

Rows 10, 12 and 22 are why function types keep layouts. Rows 4 to 8 hold because every step of a path is
hashed with its type, so a container reached through a record is mentioned where it is opened.
Row 18 builds paths that the node does not have, but only through tuples and records, whose reads
are those of row 17.

### The guard

The search behind the table can miss a read, and a later change can add one. So the claim becomes a check:

- The five tables move into one opaque type, `Compiler.GenerateMlir.Layouts`, which is read only through
  its functions. The Elm compiler then finds every reader that goes through the context. The passes that make the
  whole-program tables (`SpecFacts`, `StructReturn`, `ParamSplit`, `CtorCensus`) read the graph's own maps and are not covered.
- `Layouts` can carry a guard: the set of types whose layout may be read. A read of any other custom type
  stops the compiler and names the unit, the reader and the type. `Engine.ReadGuard`
  (`Engine.elm:243`, MONO_042) does the same for the solver.
- The set comes from the slice code itself. In the check, each unit is sliced with an empty memo, and the
  custom types in `memo.types` afterwards are exactly those whose `layoutHash` is in the key. The set is a
  `Mono.LayoutMap ()` made from those keys. The memo compares types exactly and the five tables ignore lambda sets, so an exact
  comparison would stop on types that differ only in lambda sets.
- Registering types and building the pool (row 19) read through a separate, unguarded function, since what they
  read does not reach a fragment. Tables built before the first unit (rows 13 and 15) have no guard yet.

The guard is set per unit and not per spec. That is the right size: the unit is what is reused, and lambdas
are generated after all the unit's nodes.

### Is G8 needed first?

G8 of `incremental-front-end-04-mlir-fragment-cache.md` changes inputs outside a unit's slice and
requires the same bytes. It was never run. **This plan does not need all of G8, but it needs the part about
layouts, before the digest is narrowed.** The guard is that part, in a stronger form: a changed layout shows a bad read
only if the change alters the output, while the guard stops at the read whatever the value.
G8 for the other components (nodes, rows, order) stays open in that plan.

### What verify mode covers

`names.unitCache = "verify"` generates every unit and stops if the cache holds another result under
the same key (`cacheStoreStep`, `Backend.elm:1080`).

| Situation | Finds a missed layout read? |
|---|---|
| Cold build, or nothing changed | No. It cannot fail there |
| An edit on a cache from before it | Only if the edit changes that layout, and the read changes the code |
| The 27 corpus edits | Few chances: only `nl-e5` changes the constructors of an existing type and leaves most units alone |
| The edits of LS3 | One chance per edit that fails in the control run (LS3). `carried` and `shown` test the saving and the pool instead |
| The guard, on any program | Yes, for every read that the program's code generation makes |

### Invariants and format

- **CGEN_118** (1) KEY gets this text: "A type's layout (constructor shapes, erasure, nullable and tagged forms)
  is in the slice only for a type the slice mentions itself and for the arguments and results of function types it
  mentions, not for the types inside a list, tuple, record or custom type. Code generation reads layouts
  only through `GenerateMlir.Layouts`, and only of those types (`test.loopCheck` 256)."
- CGEN_114, MONO_013 and HEAP_086 do not change. No output changes.
- **`Slices.cacheFormatVersion` (`Slices.elm:101`) is raised by one from its value
  at landing** (1 to 2 if this part lands before part 09, which raises it too). It is part of the stamp, so old entries lie
  under another stamp's directory, are never read, and are removed by the store's sweep. The first build
  after the change is cold. The layout of the files does not change.

## Steps

### LS1: one door to the layouts

- New `Compiler/GenerateMlir/Layouts.elm`: an opaque type with the five tables and `erasable`, and functions
  for what is read today.
- `Context.elm`: `initContext` (`:475`) and `withReprInfo` (`:620`) fill it. `tagFormOf` (`:668`),
  `isTagged` (`:695`), `nullableInfo` (`:749`) and `printShapesOf` (`:607`) go through it.
- The direct reads of `typeRegistry.ctorShapes` go through it: `Patterns.elm:1005`, `:1022`, `:1125`, `:1151`;
  `TailRec.elm:495`; `LogicalTypes.addLogicalTypesAttr` (`:261`) and its callers in `Functions.elm` and
  `Lambdas.elm`.
- `TypeTable.elm` and `getOrCreateTypeIdForMonoType` use the unguarded function. So do `Slices.layoutHash` (`:879`), which
  makes the guard's set, `nullableOfPrintType` and `taggedOfPrintType` (`Context.elm:732`, `:709`), which are
  descriptor reads, and the call of `SpecFacts.countsRow` (`Backend.elm:1487`).

**Done when** the compiler from before the step and the one from after it, both given the same source tree (that from
before the step), write byte-identical bundles. Each build uses `--optimize` and `caches-off.json` and starts without `eco-stuff`.
`--no-cache` is not enough: it still reads the `.ecot` files and `d.dat` that are there.

### LS2: the guard

- `Layouts.elm`: the guard, and the crash with unit, reader and type.
- `Backend.generateUnit` (`:1417`): under the new value 256 of `test.loopCheck`, slice the unit with
  `Slices.emptyMemo`, collect the custom types of `memo.types`, set the guard, and remove it after `unitLambdas` (`:1553`).
- `Config.elm:222`: describe the value 256. `check-config-hash-coverage.py:35` already lists the setting.
- `test/scripts/check-loop.sh`: add 256 to the default mask (87 becomes 343). It runs as the CMake target `loop-check`
  (`test/CMakeLists.txt:750`), which is local only, over every E2E program, and over the compiler with `LOOP_SELF=1`.

**A fault to find:** value 8 of `test.inject` leaves every type named `Maybe` out of the guard's set. The check must then
stop on a small `List.filterMap` program, with the guard's message naming a `Maybe`. The reader it names is that of the
first unit that reads one, so it need not be `filterMapRegions`. The fault shows that the guard is set and asked. That
function results are in the digest is pinned by `SlicesTest` (`a -> T`) and not by the fault: in a small program the unit mentions that
`Maybe` elsewhere too, on the decision path of `List.maybeCons`. `Config.elm:209` describes the values of `inject` and gets this one.

**Proof that it ran.** Today `check-loop.sh` keeps only the `NAMES` line, and `check-loop.py` ignores a mask bit it does
not know, so an unwired guard would pass.

- The back end prints, with `--stats`, a line with the number of units generated under the guard and the size of
  their sets. `check-loop.sh` keeps that line in `.stats`, and `check-loop.py` requires, when the mask has 256, units above 0 for every program and set sizes above 0 over the run.
- The guarded functions return plain values and cannot count their reads without passing the context through every reader. That the reads are
  checked is shown by the fault instead: with 256 in the mask, `check-loop.sh` also compiles one
  `List.filterMap` program with the fault, and fails unless it stops with the guard's message.
- The `grep` in `check-loop.sh` that prints why a program failed matches only `read set: `. It must match the guard's message too.

**Done when** `loop-check` passes on today's slices, optimized and dev, and with the compiler itself, and
the fault is found. A stop here without the fault is a hole in today's cache. It gets its own
failing test and fix before LS4.

### LS3: tests that fail today, and the edits

**Unit tests**, new `compiler/tests/Compiler/GenerateMlir/SlicesTest.elm`, run by the target `elm-tests`. They call
`Slices.typeDigest` with two contexts that differ in the layout of one type `T`:

| Digest of | Must | Today |
|---|---|---|
| a record, tuple, list, or custom type with `T` inside | stay | **fails** |
| `T`, for a change in each of the five tables | change | passes |
| `a -> T`, `T -> a`, `(a -> T) -> b` | change | passes |
| `List A` and `List B` | differ | passes |

**Edits**, new `test/layout-set/program` and `test/layout-set/edits.json`, in the form of `test/read-set`. `Gate.edits` in
`check-unit-cache.py` (`:198`) takes the folder, the extra options (`--kernel-package eco/readset` belongs to the read-set
program only) and a name for its work folder, and runs both. `Gate.build` can set `names.slicesDump`, which does not turn the cache off. The gate runs as the target
`unit-cache` (`test/CMakeLists.txt:780`, local only), optimized and dev. For each edit it already builds with the old cache, in
verify mode, and with the cache off, and compares the bytes.

An edit tests the layout part of the key only if the reader's node, rows and callees stay the same without it. A test holds the
number of constructors (`Slices.elm:1473`, `:1500`), a path holds the type of the field it reads, and a type that becomes nullable can turn
the tests on it round (`NullableMaybe.rewriteStep`). So the edits are these; "the reader" is a module that the edit does not touch:

| Edit | Change | The reader | Rows |
|---|---|---|---|
| `carried` | new constructor in an enum | only passes it on inside a record, tuple and list | 17 |
| `new-ctor` | the fields of one constructor change, so that the type becomes or stops being tagged; no constructor is added | matches another constructor by `C _` | 7, 8 |
| `second-ctor` | second constructor for a type with one | takes the type as a parameter and puts it in a list | 9 |
| `field-kind` | a constructor field from `Int` to `String`, and back | reads another field of that constructor | 4 |
| `build` | as `new-ctor` | constructs the type with a constructor that does not change | 1, 2, 3 |
| `null-word` | the payload's own type changes so that the nullable type gets another null word | matches the nullable type and ignores the payload | 7, 20 |
| `result-only` | a field of a type with one constructor changes kind | a function whose own result is the type, taken out of a record | 10 |
| `callback` | as `null-word`, for the `Maybe` of a `filterMap` callback | `List.filterMap` at that type | 12 |
| `capture` | as `result-only` | a closure captures the type and puts it in a list | 9 |
| `encoder` | a field changes kind | an encoder that another module's `Bytes.encode` copies; its match ignores that field | 16 |
| `decoder` | as `new-ctor` | uses the type's constructor only in `D.map Ctor` | 22 |
| `shown` | new constructor in an enum | only prints and compares it, inside a list | 18, 19 |

**Control, run once:** build a compiler whose `typeE` uses `shapeDigest`, so that no layout is in any key through a type, and
run the edits. Every edit except `carried` and `shown` must fail. One that passes tests nothing and is changed; if no change makes it
fail, its rows say so in the table above. The result goes under "As built". `test.inject` cannot do this, since the
fragment cache is off with it (`Backend.elm:932`).

`edits.json` also lists, per edit, modules whose units must be found in the cache. The script reads them from the
`cache` rows of `names.slicesDump`. For `carried` that is the module that passes the record on. **This fails today**,
and so shows the saving in a small program. A module that must change needs no list: the comparison finds it.

Each edit's output must differ from the base, or the edit shows nothing. The script checks that.

**Done when** the edits pass on today's code except the listed modules, and the unit tests fail only where the table says.

### LS4: the narrower digest

- `Slices.digestWith` (`:788`): `children` uses `shapeDigest` for `MList`, `MTuple`, `MRecord` and the arguments of
  `MCustom`. `MFunction` keeps the context.
- `cacheFormatVersion` raised by one from its value at landing (1 to 2 if this part lands before part 09, which raises it too), and the docstrings of `typeDigest`, `digestWith` and the module.
- `Compiler/Pipeline/StageDump.elm:467`, `:563`: these rows of `test.loopCheck` 128 use `typeDigest`, and `results` relies on
  layouts inside the types. It must keep the digest of today, under the name `Slices.nestedDigest`, with its own memo table.
  The `entry` rows (`Slices.entryRow`, `Backend.elm:1487`) and the `seen` rows (`StageDump.elm:523`) go through `typeE` and get the
  narrower digest. For `entry` that is right, since it shows the slice. For `seen` too: `InlineSimplify` hands `ctorShapes` and `repr`
  on and reads no layout.
- The CGEN_118 text in `design_docs/invariants.csv`.

**Done when**

1. `SlicesTest` passes and `carried` finds the listed modules' units.
2. `loop-check` passes with the guard, now with the narrower set, and still finds the fault.
3. Clean equals incremental: `INCREMENTAL_ARGS="--edits all" cmake --build build --target incremental-build` compares each of
   the 27 edits, built on the old cache, with part 01's clean build (step SI2): without `eco-stuff`, and with `caches-off.json` (`compiler/CMakeLists.txt:1356`).
4. The 27 edits once more in verify mode. `check-incremental-build.py` has no such option today; add `--unit-cache verify`.

### LS5: measure

Build once, then run `nl-e5` once on a warm cache with `--optimize --stats` and compare with the recorded
values above. No alternating runs. The result goes into this file under "As built", with the machine named, and not into `design_docs/`.

| Quantity | Now | Expected |
|---|---|---|
| Units generated for `nl-e5` (`CACHE` line, `misses`) | 118 | a few (E); at least 2 |
| MLIR phase for `nl-e5` | 6.4 s | about 4.3 s to 4.5 s (E) |
| Slices phase | 2.2 s | the same (E) |
| Units generated for the other 26 edits | recorded per edit | not more for any edit |

If `nl-e5` still regenerates more than 20 units, the slice dump says which component changed. Find out why before
closing the step.

## Gates

This part is done when LS1 to LS5 are, with these results:

- the guard passes on every E2E program and on the compiler, and finds its fault;
- all edits of LS3 are byte-identical to a build with the cache off, all 27 corpus edits to part 01's clean build (step SI2: without
  `eco-stuff`, and with `caches-off.json`), and both pass verify mode;
- the control of LS3 fails every edit except `carried` and `shown`;
- `nl-e5` saves about 2 s of the MLIR phase (E). It is the only corpus edit that gains.

Owed at the end, once, on the user's go: `cmake --build build --target full`, the bootstrap, and the heap-validate build.

## Risks and open decisions

| Risk | What catches it |
|---|---|
| A layout read the table does not have | The guard, on any program that reaches it; the opaque type, for readers that go through the context |
| A read on a path that no test program reaches | Nothing. The guard lowers this risk and does not remove it. Today's cache has it too, for constructor fields |
| A decision made before the units that is missing from the rows | Not the guard, and no edit of LS3. This plan does not change what the rows hold |
| The guard's set is wider than the key | It is taken from the memo the key was made with, started empty per unit. The fault shows only that the guard can stop |
| A descriptor key built from `typeDigest` (part 09) | Part 09 does not use `typeDigest`: it keys the pool on the `shape` of each descriptor. Nothing to do |
| The gain for `nl-e5` is smaller than expected | LS5 |

Not verified while writing: that the new edits give the representations they are meant to (the slice dump and the MLIR
will show it), and the cost of slicing each unit with an empty memo in the check. The table was made by search and
reading, not by running the guard.

Decisions for the user:

1. **Is it worth doing now?** It gains about 2 s on one kind of edit: new or changed constructors of a type that sits inside
   widely used records. Recommendation: do LS1 and LS2 in any case, since they check a claim the default-on
   cache already relies on. Do LS3 to LS5 after the parts that help more edits.
2. **Should the guard be on in every build?** Recommendation: no. It slices every unit from an empty memo. `loop-check` is
   enough.

**Decided (user, 2026-12-26):** decision 1 as recommended: LS1 and LS2 now, LS3 to LS5 last. Decision 2 was not put to the
user and stays at the recommendation.

## As built

2026-12-27, LS1 to LS5. Machine: Intel Xeon 6521P, 24 CPUs, 15 GB RAM, in a container. Timings are single runs with other
builds waiting or running beside them, so they are indicative.

### Results

- **LS1.** The bundle of the frozen compiler source has the same bytes, clean and after `nl-e5`.
- **LS2.** No read outside the guard's set was found in today's slices, so there was no hole to fix. Checked on 17 E2E programs,
  optimized and dev, with 2 seeds, and on the compiler (557 units under the guard). The fault is found: `Patterns.generateMonoTest`
  reads the layout of `Maybe`.
- **LS3.** Of the 46 unit tests, 25 failed before LS4: a type inside a record, tuple, list or custom type, for each of the
  five tables. Before LS4 the only edits of `test/layout-set` that failed were `carried` and `shown`, each because its listed
  module was not found in the cache.
- **LS4.** All 46 unit tests pass, and all edits of both sets in both modes. The guard passes with the narrower set on the
  same 17 programs and on the compiler, and still finds the fault. The sets for the compiler went from 72,628 types to
  41,551. The rows of `test.loopCheck` 128 are the same as before, except `.seen`, as planned.
- **LS5.** In the table below. All bundles equal the clean reference. `nl-e5` also passes `--unit-cache verify`.

| Edit | Units generated before | after |
|---|---|---|
| `nl-e5` | 119 | 7 |
| `nl-e1` | 2 | 2 |
| `x12-e4` | 172 | 172 |
| `x13-e11` | 2 | 2 |
| `x13-e3` | 1 | 1 |

| Phase for `nl-e5` | before | after |
|---|---|---|
| MLIR codegen | 5.8 s | 3.6 s |
| of it slices | 2.1 s | 2.0 s |

### The control

A compiler whose `typeE` used `shapeDigest`, since deleted. Optimized, every edit failed except `carried` and `shown`. In dev,
`decoder` passed too, because bytes fusion is off there, so in dev that edit tests nothing. Modules whose cached units were stale,
optimized:

| Edit | Stale |
|---|---|
| `new-ctor` | Match |
| `second-ctor` | Param, Types |
| `field-kind` | Project |
| `build` | BuildType, Construct, Make, Types |
| `null-word` | Null |
| `callback` | List |
| `result-only` | Pick |
| `capture` | Capture, List |
| `encoder` | Encode, EncodeLib, List |
| `decoder` | Decode |

### Deviations

- `field-kind` and `encoder` compile with `projectionLayouts` on. On the native back end a read of a field does not depend on the
  kinds of the other fields, so without it `field-kind` passed the control.
- Row 5 has no edit. The type of the payload is the type of the path, so an edit that changes it changes c1.
- The fusion of row 16 copies an encoder only through `List.map` over a list, so `encoder` has that form.
- `check-unit-cache.py` starts each edit from a copy of the base cache. Without that a failing edit left wrong units for the next.
- The check that an edit changes the output holds for `layout-set` only: some edits of `read-set` are meant not to.
- The crash of the guard also names the layout key of the type.

### Checks at the plan's end (2026-12-27, the coordinator)

With the compiler of the finished tree, after `cmake --preset build`. Machine: Intel Xeon 6521P, 24 CPUs, 15 GB RAM, in a
container.

- `elm-tests`: 23,881 passed, 0 failed.
- `loop-check`, optimized: 1,960 E2E programs under 5 seeds (9,800 runs), 0 differences, and the fault is found. Wall 1,479 s.
- `loop-check`, dev: 1,961 programs under 5 seeds (9,805 runs), 0 differences, and the fault is found. Wall 980 s.
- `loop-check` on the compiler itself (`LOOP_SELF=1`, seeds 0 and 1001): 0 differences, 1,114 units under the guard. Wall 321 s.
- `unit-cache`: verify and on, optimized and dev, and the store sweep, all pass. Wall 329 s.
- `state-file`: all six parts pass. Wall 310 s.
- `check-incremental-build.py --edits all --state-file`: all 27 edits as expected. Wall 5,151 s.
- `check-incremental-build.py --replay 20`: all 20 steps as expected. Wall 2,054 s.
- `check-incremental-build.py --edits all --unit-cache verify`: all 27 edits as expected. Wall 2,969 s.

Measured on an idle machine, one run, against the compiler of part 06: after `nl-e5` the units made again go from 119 to 7,
MLIR codegen from 5.7 s to 3.7 s, and the build from 21.5 s to 19.9 s. For none of the 27 edits are more units made again than
before this part. `x12-e4` stays at 172 of 586 (170 of 589 in the gate's copy of the source): it changes the layout of a widely
used type, and the units that read it are rightly made again. The tables are in `benchmarks/incremental-build-baseline.md`,
"2026-12-27: parts 07, 06 and 05".

### Owed

On the user's go: `full`, the bootstrap, the heap-validate build.

## Not in this plan

- Units regenerated because a local name changed (`x12-e5`, `x13-e3`, `x13-e8`, one unit each).
- Edits that add a record field. The code really changes.
- Reading layouts only at the exact site (the rejected alternative), and slices per spec instead of per unit.
- The rest of G8.
- Reuse of the descriptor pool: part 09.
