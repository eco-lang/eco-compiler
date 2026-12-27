---
status: partial
updated: 2026-12-27
remaining: "Built; passes the plan's gates (elm-tests, all 27 edits against references of before the series, incremental-build --edits all and --replay 20); measured. Owed, on the user's go: full, the bootstrap, full-jvm, heap-validate."
---

# Part 03: id assignment keeps shared types shared

Part of `incremental-build-costs-00-master.md`.

## Aim

An `.ecot` file stores each distinct type once, and its decoder gives every expression a pointer
to that one copy. Id assignment then rewrites the type again at every expression that has it, as
a separate tree. That costs about 4 s and about 4 GB on every build of the compiler, whatever the
edit. After this plan a type without type variables is rewritten once per module, and the output
is the same, byte for byte.

## What we know

Machine: Intel Xeon 6521P, 24 CPUs, 15 GB RAM, container. Single runs. Compiler self-build to the
bundle, `--optimize`, with the 27 edits of `test/incremental/edits/MANIFEST.tsv`.
M = measured, R = read from code, E = estimated. Paths without a root are under `compiler/src/`.

| Finding | |
|---|---|
| The phase "id assignment" takes 4.0 s with no edit and 3.6 to 4.5 s over the 27 edits | M |
| In it, live heap grows from about 0.4 GB to about 4 GB. It has about 1.5 s of the main thread's GC time and 17 s of the GC threads' CPU | M |
| Nearly all of its Elm time is in `rewriteCanType` below record alias bodies | M |
| `rewriteCanType` (`Compiler/PreMono/AssignMVarIds.elm:1255`) has no memo | R |
| `TypeTable.decoder` (`Compiler/IR/Typed/TypeTable.elm:622`) builds each row once; `refDecoder` (`:740`) returns the row, so decoded types are shared | R |

### What the prototype showed

| | today | prototype | |
|---|---|---|---|
| Project modules only, assignment alone | 4.2 s, 4.7 GB RSS | 0.34 s, 0.6 GB RSS | M |
| The same, resulting graph and id counters compared with `==` | | equal | M |
| nl-e1, id assignment | 4.0 s | 0.71 s | M |
| nl-e1, whole build | 29.9 and 30.3 s | 24.5 s | M |
| nl-e1, peak RSS | 8.2 and 8.4 GB | 4.4 GB | M |
| Bundle parts equal to today's, base and nl-e1 | | 586 of 587 | M |

- The base build of the prototype took no spec from the state file and no unit from the fragment
  cache, so the 586 equal parts were all made anew.
- **The prototype was wrong.** The `link` part had lost the call of
  `Elm_Kernel_Platform_registerFlagsType`. The prototype marked a shared type by wrapping it in an
  alias named `#`. `EntryPrep.classifyFlags` (`Compiler/PreMono/EntryPrep.elm:173`) reads `main`'s
  type before ids are assigned. It saw the wrapper, not a `Program`, and answered `None` (R; the
  fix was not built).
- So the speed is shown, and byte identity is not. The other 26 edits were not run.
- What it changed, for a rewrite: `TypeTable.entryDecoder` also returned whether the row may be shared,
  by the rules under Design, and `decoder` wrapped such rows with their number.
  `AssignMVarIds.rewriteCanType` unwrapped them and kept a `Dict` from row number to rewritten type
  for the current module. The Design below is the same but for the wrapper and for modules compiled
  in this build, which the prototype did not share.
- An earlier version marked only the types of metas, not the types inside them. It took 1.8 s
  instead of 0.34 s. The types inside a type must be shared too.
- The whole-build saving is larger than the phase's. Part of that is less GC, part may be
  variation between runs (1 to 2 s).

## Design

### A shared type is a different kind of variable

`Can.Type id` takes the type of its variables as a parameter: `Name` before id assignment,
`MVarId` after. The decoded graph gets its own variable type, in a new module
`Compiler/IR/Typed/SharedType.elm`:

```elm
type Var
    = Named Name
    | Shared Int (Can.Type Var)
```

- `Can.TVar (Named "a")` is a type variable.
- `Can.TVar (Shared 17 t)` is row 17 of the type table the graph was read with, and `t` is that
  row's type. Types inside `t` can be `Shared` too.

The graph that id assignment reads becomes `TOpt.GlobalGraph SharedType.Var`. **This is what makes
the prototype's error impossible:** code that expects a `Can.Type Name`, such as `classifyFlags`,
no longer compiles when it is given a type that may hold a `Shared`.

`Shared` stands only for a whole type. A record's extension variable and an alias's parameter
names are always `Named`, because only the function below makes a `Shared` and it makes a
`Can.TVar`. A walk that finds a `Shared` in one of those two places crashes with a message.

The module also has:

| Function | Type | Use |
|---|---|---|
| `share` | `Int -> Can.Type Var -> Can.Type Var` | wraps row `n`'s type if it may be shared |
| `expand` | `Can.Type Var -> Can.Type Name` | the type as it was before sharing |
| `fromNames` | `Can.Type Name -> Can.Type Var` | every variable `Named`, nothing `Shared` |

LSS_027 (b) forbids carrying an *arrow's* id in this parameter. That is not done here: every arrow
keeps its own slot.

### Which rows are shared

`share` wraps a type if its result does not depend on where in the module it is met:

| Type | Shared if |
|---|---|
| `TVar` | never |
| `TLambda slot a b` | `slot` is a `SolverRoot`, and `a` and `b` are shareable |
| `TType`, `TTuple` | all parts are shareable (so also with no parts) |
| `TRecord` | no extension variable, and all fields are shareable |
| `TAlias` | no arguments, and the body is shareable |
| `TUnit` | shareable, but not wrapped: there is nothing to save |

A part is shareable if it is `TUnit` or already a `TVar (Shared _ _)`. Rows refer only to earlier
rows (ECOT_003), so each row is decided from its direct parts, without a walk.

An alias with arguments is left out because `rewriteCanType` resolves the parameter names through
the scope, and can draw an id for them.

### The memo

| Question | Answer |
|---|---|
| Key | the row number, within one home module |
| Value | the rewritten `Can.Type MVarId` |
| Where | two new fields of `GlobalMVarState`: `sharedModule : String` and `sharedTypes : Dict Int (Can.Type MVarId)`. `Ctx` is made anew for each global, so it cannot be there |
| Lifetime | when a `Shared` is met in a module other than `sharedModule`, the memo starts empty. `assignIds` returns it empty, as it does `rootEnv` and `arrowRootEnv` |

`rewriteCanType` gets one new case, for `Can.TVar (Shared n t)`:
- **With `useSolverRoots`:** return the memo's entry for `n`; if there is none, rewrite `t`, store
  the result and return it.
- **Without it** (the substitution engine and the diff engine, `Steps.assignFlagsFor`): rewrite
  `t` each time. There every arrow occurrence must get its own id. These engines stay as slow as
  they are today.

The home module must be part of the key. A package has one table for all its modules, and
`SolverRoot 3` means another arrow in each of them (LSS_031).

### Why the ids are the same as today's

Take a shared row met for the second time in a module. Today's walk would do this:
- It meets no type variable, so `nextId` and `superVars` do not change.
- It finds each arrow's root in `arrowRootEnv`, because the first visit put it there. So it draws
  no arrow id and returns the ids of the first visit.
- It draws no lambda id: types hold none.

So today's second walk changes no state and returns an equal type, and the memo may answer
instead. If the memo was emptied in between, the row is rewritten with the same result, because
`arrowRootEnv` is kept for the whole walk. The census counts only types that draw new arrow ids,
so it does not change either.

### Where the graph comes from

| Source | Today | After |
|---|---|---|
| `.ecot` of an unchanged module | `streamLoadAndMergeCached`, `Builder/Generate.elm:806` | the shared decoder |
| `typed-artifacts.dat` of packages | `loadSinglePackageTypedArtifacts`, `Builder/Deps/Details.elm:459` | the shared decoder |
| A module compiled in this build | in memory, `LocalGraph Name` | encoded, then decoded with the shared decoder |
| A root outside the source directories | compiled in this build, so already among the compiled modules (`addOutside`, `Builder/Build.elm:3029` and `:3139`); `addRootTypedGraph` (`Generate.elm:3075`) then merges the same graph a second time | the row above; the second merge is removed |

**Compiled modules go through the codec.** `streamLoadAndMerge` (`Generate.elm:761`) already
encodes them to get their hash (`freshHash`) when the state file is on; the same bytes are used.
This is sound because of ECOT_001: nothing after decoding may read what the codec drops. A second
build of the same sources reads these modules from disk already, and gave the same bytes (M: base
cold and base warm). The bytes are taken from memory, not from the `.ecot` just written, because a
build in `OneShot` mode writes none (`writeTypedObjectsIfNeeded`, `Builder/Build.elm`).

Without this step only unchanged modules would gain. It matters for edits that recompile many
modules (x13-e3: 152) and for a cold build.

### Decoders

The files do not change. `typedGraphFormatVersion` stays 9, and old `.ecot` and
`typed-artifacts.dat` files stay valid. The new compiler has another stamp, so the fragment cache
and the state file are made anew once, as after any change of the compiler.

- `TypeTable.Decoded` gets a parameter: `Decoded id`.
- `TypeTable.decoderWith : (Name -> id) -> (Int -> Can.Type id -> Can.Type id) -> StringTable -> Decoder (Decoded id)`.
  The first function makes a variable, the second is applied to each finished row.
- `decoder = decoderWith identity (\_ t -> t)`, as today.
  `sharedDecoder = decoderWith SharedType.Named SharedType.share`.
- In `Compiler/IR/Typed/Optimized.elm` the decoders from `annotationDecoderT` (`:746`) to
  `choiceDecoderS` (`:1128`) take types only through `refDecoder` and `metaDecoderS`, so only their
  signatures change, from `Name` to `id`.
- `globalGraphDecoder` and `localGraphDecoder` keep their types. Each gets a sibling that takes
  the table decoder: `globalGraphDecoderWith`, `localGraphDecoderWith`.

The `Name` decoders stay in use for the package build (`checkArtifactCache`, `Details.elm:1460`)
and for the MVar functions, which take a decoder and ignore it.

### Who reads the types before ids are assigned

| Reader | Change |
|---|---|
| `EntryPrep.findEntryPointId`, `findNodeAnnotationType` | none, already for any `id` |
| `EntryPrep.classifyFlags` | takes `SharedType.expand` of `main`'s type; the rest works on names as today |
| `EntryPrep.classifyFlags`, the flags-init node | the node goes into the shared graph, so its type is `SharedType.fromNames initCanType`. `Names.registerGlobal` gives an `Expr Name`, so the `VarGlobal` and its one dependency are written out here |
| `GraphAssembly.addTypedGlobalGraph`, `addTypedLocalGraph` (`:148`, `:167`) | signatures for any `id` |
| `Nitpick.Debug.typedDebugModules`, `checkTypedDebugUses` | none, already for any `id` |
| `Steps.prepareRoot`, `EntryPrep.assignIn`, `insertFlagsInitNode` | signatures |

`expand` on `main` costs one walk of one type.

### Who reads them after

`assignIds` still returns a `GlobalGraph MVarId`. No `Shared` can be in it, because its variables
are `MVarId`s. The passes see values equal to today's, and Elm code cannot tell a shared value
from a copy. So none of them can depend on types being separate trees. Three places deserve a
look, because they are about identity:

| Place | Why it is safe |
|---|---|
| `Store.loadTypeC` keeps one lambda-set slot per arrow id and must not share the arrow's node (LSS_027 e) | it goes by the id's value, and the ids are today's |
| `Fresh.freshenArrows` and `Fresh.freshenType` must give a copied type new ids | they build a new type and do not change the old one |
| `Utils.cpp` `eqHelp` returns at once when both sides are one object | the answer is the same, only sooner |

**What later passes gain:** less to mark and promote for the GC, and faster `==`. The old
generation's peak on nl-e1 went from 7.3 to 3.6 GB, and process CPU from 66 to 41 s (M). **What
they do not gain:** a pass that walks a type still walks it as a tree. This is not hash-consing: two
rows of two modules stay two objects. **What they lose:** nothing was seen; no phase was slower
beyond variation (M, nl-e1).

**Threads.** `assignIds` runs on one thread and finishes before monomorphization starts. The memo is
an ordinary immutable value in the state it passes along, and it is empty when `assignIds` returns.
Nothing under `Compiler/Monomorphize` runs in parallel today. If it does one day, the threads
share only the finished graph.

### Invariants

- **Comply:** ECOT_003, LSS_003, LSS_029, LSS_031, FORBID_SUPER_NAME_001.
- **ECOT_001, amended.** It is the soundness argument for sending compiled modules through the
  codec, and its list of what is not serialized is incomplete. Add `Meta.tvar` (decoded as
  `Nothing`) and `LocalGraph.typeIds` (decoded empty). A module compiled in this build has both in
  memory today. No reader of `tvar` after the load was found under `Compiler/PreMono` (which only
  copies it), `Monomorphize`, `MonoOpt`, `GenerateMlir` or `Pipeline` (R). Add also: "every typed
  graph that reaches id assignment has been decoded, also that of a module compiled in the same
  build".
- **LSS_027** says an arrow id is minted per occurrence. That has been true only for arrows
  without a root since LSS_031. Those are never shared here. LSS_027 (c) forbids keying arrows by
  structure, since two distinct `Int -> Int` would collapse. A row number is a structural key. It
  is allowed here because the slot is part of the row (ECOT_003) and a row with an arrow without a
  `SolverRoot` is never shared. No change to the row; ECOT_004 states the exception.
- **New row, ECOT_004:**

> ECOT_004;TypedOptimization;TypeSharing;enforced;A decoded typed graph that goes to id assignment has variables of type SharedType.Var. TVar (Shared n t) stands for row n of the type table the graph was read with. SharedType.share makes one only for a type with no type variable, no alias argument and no arrow without a SolverRoot, so that its rewritten form is the same everywhere in one home module. AssignMVarIds memoizes the rewritten form by (home module, row) and only when solver roots are used; the module is part of the key because a package's modules share one table while SolverRoot indices are per module. The memo changes no id: a second walk of such a type draws none. The row is a structural key, which LSS_027 (c) forbids for arrows without identity; it is allowed here because the slot is part of the row and a row with an arrow without a SolverRoot is never shared. Nothing after AssignMVarIds sees a Shared;Compiler/IR/Typed/SharedType.elm|Compiler/IR/Typed/TypeTable.elm sharedDecoder|Compiler/PreMono/AssignMVarIds.elm rewriteCanType|compiler/tests/Compiler/PreMono/AssignMVarIdsTest.elm

## Steps

### TS-1. Record today's output

- Copy the native `eco` built from the tree before this plan, and keep it until TS-6.
- Add an option `--reference ECO` to `test/scripts/check-incremental-build.py`, on top of the
  version that part 01's step SI2 leaves. With it, `compare` also builds the same sources with
  `ECO`, with the caches off and **without `eco-stuff`**: the folder is moved away and put back, as
  SI2 does for the clean build. It fails if the bundle differs from the clean one.
- So in every comparison, base and edits, the old compiler has all modules in memory and the new
  one sends them all through the codec. If `ECO` were given the warm `eco-stuff`, both compilers
  would read the `.ecot` files the new one wrote, and only the base would test the codec.
- Document the option in the script's docstring and in `docs/build-targets.md` (the paragraph on
  the gate, near line 50).
- **Shown by:** `--reference` with the same `eco` on both sides passes on nl-e1. That it can fail is
  shown in TS-4 with the deliberately wrong `expand`.

### TS-2. The types and the decoders

- `SharedType.elm`; `decoderWith` and `sharedDecoder` in `TypeTable.elm`; the generic decoders and
  the two `...With` functions in `Optimized.elm`; the generic signatures in `GraphAssembly.elm`.
  Nothing uses the shared decoder yet.
- **Tests**, in `compiler/tests/Compiler/IR/Typed/TypeTableTest.elm`:
  - one type per line of the table under "Which rows are shared", with its expected answer;
  - for the types the file already round-trips: `expand` of the shared decode equals the plain
    decode.
- Run with `cmake --build build --target elm-tests`. CMake finds Elm files when it configures, so
  configure again after adding a file.

### TS-3. Tests of the entry's flags, before the switch

There is no bug in the tree to expose. These tests pin what the prototype broke, and they must
pass before and after TS-4.

- New `compiler/tests/Compiler/PreMono/EntryPrepTest.elm`: `EntryPrep.assignIn` on small graphs
  with a `main` of each kind.

| `main`'s type | Expected |
|---|---|
| `Platform.Program Int Model Msg` | `FlagsFromHost` |
| the same behind an alias without arguments | `FlagsFromHost` |
| `Platform.Program` with `System.Environment` flags | `FlagsEnvironment`, and the init node is in the graph with type `() -> Environment` |
| no `Program` | `NoFlags` |

- `Model` is a record and `Msg` a custom type, both without type variables, so that the whole type
  can be shared. In TS-4 the test sends its graph through the codec like the other tests.
- **Shown by:** green on today's code. In TS-4, replace `expand` once by a function that answers
  `TUnit` for a `Shared`, see the first three fail,
  see `--reference` fail on the base (the `link` part), and put it back.

### TS-4. Switch id assignment to shared types

- `AssignMVarIds.elm`: input type `GlobalGraph SharedType.Var`; the two memo fields; the new case
  in `rewriteCanType`; `Named` at the other places that read a variable (`TVar`, the record
  extension, alias parameters); the module docstring.
- `EntryPrep.elm` and `Steps.prepareRoot` as in the table above.
- `Details.elm`: `PackageTypedArtifacts.typedGraph` becomes a `GlobalGraph SharedType.Var`.
  `loadSinglePackageTypedArtifacts` gets its own decoder for `typed-artifacts.dat`, which reads
  the fingerprints and interfaces and drops them, as `project` does today.
  `packageTypedArtifactsDecoder`, which `Generate.elm:751` names, gets the shared type too. The type then has no
  encoder. `fork` ignores the encoder it is given, so pass a placeholder, as
  `Builder/Reporting.elm:133` does, and remove `packageTypedArtifactsEncoder`.
- `ModuleArtifact.elm`: a decoder of the shared graph with the type environment, for
  `streamLoadAndMergeCached`.
- `Generate.elm`: `MergedTypedData` holds the shared graph. `streamLoadAndMerge` encodes each
  compiled module once, hashes the bytes if `hashed`, and decodes them. A failed decode of bytes
  just encoded is a compiler bug and crashes with the module's name. Remove `addRootTypedGraph`
  and its fold in `assignIds`, and `addRootTypeEnv` (`:3094`) with it: an outside root is already
  merged by `streamLoadAndMerge`. Test: build a `Main.elm` that lies outside the source
  directories and compare the bundle with the old compiler's.
- Test code that calls `prepareRoot`, `assignIn` or `assignIds` with a `GlobalGraph Name`:
  `TestPipeline.elm`, `PackageCompilation.elm`, `BinopSchemeTypeLeakTest.elm`,
  `AssignMVarIdsHelpers.elm`. Give them one helper that encodes and decodes the graph, so that
  they test what a build does.
- **Tests**, in a new `compiler/tests/Compiler/PreMono/AssignMVarIdsTest.elm`. For every program of
  `StandardTestSuites`, decode its graph twice: with `sharedDecoder`, and with
  `decoderWith Named (\_ t -> t)`, which shares nothing and so is today's walk.
  - The two results of `assignIds` are equal, graph and state, with solver roots on and off. At
    least one of the programs must have a `Shared` in its decoded graph; assert it, or the test
    passes when nothing is ever shared.
  - Two modules in one encoded `GlobalGraph`, each with a definition of the **same** type
    `TLambda (SolverRoot 0) Int Int`. Assert first that both decode to the same row number: with
    two different types they would be two rows, and the test would pass even if the memo ignored
    the module. The two arrows must get different `ArrowId`s. Show once that the test fails when
    `sharedModule` is ignored.
- **Shown by:** `elm-tests` green, and one self-build whose bundle equals the old compiler's.

### TS-5. Byte identity on the base and all 27 edits

Run:

```
python3 test/scripts/check-incremental-build.py --eco NEW --reference OLD --edits all --out DIR
```

| Compared | Shows |
|---|---|
| New clean build with the old compiler's clean build, base and each edit | the output is today's |
| New warm build with the new clean build, each edit | clean equals incremental |

"Clean" is part 01's clean build (step SI2): no `eco-stuff`, and
`compiler/cmake/bootstrap/caches-off.json`, which turns off the fragment cache and the state file.
So no module, no spec and no unit is reused. This step requires SI2. (`--no-cache` would not do:
it turns the two caches off and writes no module files, but still reads those that are there.)
The run is long: 28 old and 28 new clean builds at about 100 s each (the recorded cold build is
102.5 s) and 27 warm ones, so about 2 hours (E).

### TS-6. Measure and write down

- One run each: base with no edit, nl-e1, x13-e3 (about 152 modules compiled; part 02 brings x12-e6
  down to 1, so it no longer tests the codec path), and a cold build. Compare with the table under
  Gates. No repeated A/B runs.
- Add ECOT_004 to `design_docs/invariants.csv` and amend ECOT_001 as given under Invariants,
  without timings.
- Set this plan's status.

## As built (2026-12-26)

TS-1 to TS-4 are in the tree, and the invariants of TS-6 (ECOT_004 new, ECOT_001 amended). Machine of every
number here: Intel Xeon 6521P, 24 CPUs, 15 GB RAM, container. Other builds were running on it.

**What was run.**
- The compiler's source with the compiler of this tree (`eco-p03`), clean and after four edits from the clean
  build's caches. All five bundles are those of clean builds by the compiler of before the series.

| Build | Modules compiled | Id assignment, part 02's compiler | Id assignment now | Peak RSS, part 02's compiler | Peak RSS now |
|---|---|---|---|---|---|
| clean | 325 | 4.7 s | 0.38 s | 10.5 GB | 8.4 GB |
| nl-e1 | 1 | 4.0 s | 0.39 s | 8.3 GB | 3.8 GB |
| x13-e3 | 152 | 4.4 s | 0.36 s | 9.0 GB | 5.0 GB |
| x12-e4 | 24 | 4.3 s | 0.40 s | 8.5 GB | 4.3 GB |
| nl-e5 | 31 | 4.1 s | 0.42 s | 9.2 GB | 4.3 GB |

  "Typed graph load" on the clean build went from 3.4 to 3.9 s, on x13-e3 from 2.7 to 2.9 s, and on nl-e1
  from 1.1 to 0.9 s. These numbers are indicative only.
- `check-incremental-build.py --edits nl-e1 --reference` with part 02's compiler on both sides, and with this one
  against it: both pass, base and edit.
- The new tests, and the test modules that use the changed helpers (20 files, 543 tests). They pass.
- Stage 1 builds with stock Elm, and `incremental-check.test.js` passes on it (13 cases).
- A `Main.elm` outside the source directories, alone and with an inside root, cold and warm: the bundle is the
  old compiler's. The same program is equal with the substitution engine, and from the JavaScript host.

**Tests seen to fail.**
- With `sharedModule` ignored, two tests of `AssignMVarIdsTest` fail: the two modules' arrows get one id.
- With `expand` answering `TUnit` for a `Shared`, the first three tests of `EntryPrepTest` fail, and `--reference`
  fails on the base. That bundle lacks the one use of `registerFlagsType` that the prototype's lacked.

**Deviations.**
- `SharedType.nameOf` is exposed as well: `rewriteCanType` needs it for extension variables and alias
  parameters, and it is where a misplaced `Shared` crashes.
- The memo is in a function of its own, `rewriteShared`, called from the new case of `rewriteCanType`.
- `typedModuleArtifactDecoder` stays beside the new `sharedModuleArtifactDecoder`: `Builder/Build.elm` names it for
  an MVar.
- ECOT_001 also lists the source-lambda ids of functions, which the codec does not write either.
- The census and the solver-root flag are both on in one half of the equality test, so the census counts are
  compared too.
- `--reference` also compares the first build, made with the caches empty, before any edit.

**Checks at the plan's end (2026-12-26).**
- `elm-tests`: 23,741 passed, 0 failed.
- The frozen source of the compiler, clean and after each of the 27 edits, with a native compiler of this
  tree: all 28 bundles equal those of clean builds by the compiler of before the series
  (`local-dev/incremental-dev/logs/tier2-p03.txt`).
- Measured once on an idle machine (Intel Xeon 6521P, 24 CPUs, 15 GB RAM, container), against a compiler
  of the same kind from before the series; the table is in `benchmarks/incremental-build-baseline.md`.
  Id assignment after `nl-e1`: 3.7 s to 0.39 s. Wall: nothing changed 23.1 s to 19.3 s, `nl-e1` 27.7 s to
  22.2 s (1.8 s of that is part 02's), clean 99.4 s to 92.4 s. Peak memory: nothing changed 6.8 GB to
  2.3 GB, `nl-e1` 8.3 GB to 3.8 GB, clean 10.5 GB to 6.1 GB.

**The corpus gate (2026-12-27, the coordinator).** With a native compiler of the tree as it was after parts 01,
02, 03, 08, 09 (FP1 to FP4) and 04: `check-incremental-build.py --edits all --state-file` passes for all 27
edits (bundle and state file equal those of a clean build), and `--replay 20` passes all 20 steps
(`local-dev/incremental-dev/logs/gate-incr-edits-p04.txt`, `gate-incr-replay-p04.txt`).

## Gates

| Gate | Condition |
|---|---|
| Output | TS-5 passes: base and all 27 edits |
| Time of id assignment | at most 1.0 s on no edit, nl-e1 and x13-e3 (today 3.6 to 4.5 s on every edit) |
| nl-e1, whole build | at least 3 s faster than the 30.3 s baseline; 3.5 to 4.5 s expected (E) |
| nl-e1, peak RSS | at most 5.5 GB (today 8.2 GB) |
| Typed graph load | on nl-e1 no more than 0.3 s slower than the 1.2 to 1.9 s of today |
| Cold build | not slower. Decoding all modules again costs up to about 1 s (E), and id assignment should save about 4 s |
| Cold build, peak RSS | not above the baseline's, taken in the same run as its time. The load phase holds the in-memory graphs while it makes the encoded and decoded copies |

Parts 01 and 02 land first. Take the baseline again on that tree before TS-4: part 02 alone saves
about 2 s on nl-e1, which must not be counted here. The whole-build and RSS numbers above are of
today's tree and are replaced by that baseline; the conditions stay as differences from it.

Owed at the end, on the user's go: `cmake --build build --target full`, `bootstrap`, the JVM gates
(`full-jvm`, since the front end is shared), and the validate run.

## Risks and open decisions

| Risk | What catches it |
|---|---|
| A type is shared that depends on its place | the equality test of TS-4; TS-5 |
| Another reader of the types before id assignment | the Elm compiler: the graph's type changes |
| The codec drops something a compiled module needs | TS-5, base and all edits: the old compiler has every module in memory and the new one decodes every module |
| Tests relied on what the codec drops, such as dependency sets | `elm-tests` in TS-4. If some do, the test puts the dropped part back into the decoded graph (for dependency sets, from the original graph's nodes, by global), or is corrected: a real build never has it on a module it did not compile |
| A module's globals are not next to each other in key order (`A.B.x` sorts before `A.y`), so the memo restarts and some types are rewritten again | the time gate. It costs time, not correctness. The prototype had the same limit. If it matters, keep one memo per module |
| Two versions of each decoder make the compiler larger | not measured; expected to be small |
| With the caches off, compiled modules are encoded only for this | the cold-build gate; about 2 s for all modules (E, from 0.11 s for 5 modules of 0.6 MB) |

**Decision for the user:** whether compiled modules should go through the codec. Recommended: yes.
There is then one way into id assignment, and large edits and cold builds gain too. The
alternative is a second walk that turns `Name` into `Named`: about 300 lines, and no sharing for
those modules.

**Decided (user, 2026-12-26):** yes, compiled modules go through the codec.

No on-disk format changes, so this plan does not touch `d.dat` or `Details.Local` (parts 01, 06, 07).

## Not in this plan

- Sharing types that have variables. Their ids depend on the scope they are met in.
- Assigning ids per module, or loading only the modules that are needed. After this plan at most
  about 1.5 s is left there on nl-e1 (E).
- Hash-consing canonical types across modules.
- A type table in `.eci` files.
- The substitution engine's speed.
