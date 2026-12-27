---
status: partial
updated: 2026-12-27
remaining: "Built; passes the plan's gates (elm-tests, the JavaScript-host cases, incremental-build --edits all and --replay 20); the timings are recorded. Owed, on the user's go: full, the bootstrap, heap-validate."
---

# Part 02: interfaces without solver indices

Part of `incremental-build-costs-00-master.md`.

## Aim

A module's `.eci` file contains numbers from inside the type checker, so many edits that no importer can
see still change the file, and every importer is recompiled. After this part an interface contains only
what an importer can read, and such an edit recompiles one module.

## What we know

Machine: Intel Xeon 6521P, 24 CPUs, 15 GB RAM, container; single runs. The workload is the compiler's
self-build with the edits of `test/incremental/edits/MANIFEST.tsv`. M = measured, R = read from code,
E = estimated.

**The cause (R).** On the typed path every function arrow of a type has a slot, `TypeIds.ArrowSlot`.
`typeCheckTyped` fills it with `SolverRoot idx`, where `idx` is an index into the module's own union-find
store. An edit to a private body shifts later indices. The stamped annotations go into the interface, the
slot is part of the encoding (`Compiler/IR/Canonical.elm:424`, `:925`), and
`writeObjectsAndFinalizeCompile` compares whole interfaces (`Builder/Build.elm:2115`).

**No importer reads the slot (R).** Constraint generation gets the annotation of an imported name and
instantiates it, and that drops the slot (`Compiler/Type/Solve.elm:301` and `:992`,
`Compiler/Type/Instantiate.elm:70`). The typed optimizer ignores the cached annotation
(`Compiler/LocalOpt/Typed/Expression.elm:438-448`, `:484`). `PostSolve` takes the parameter types of an
imported operator from its annotation, but uses them only for a kernel operand without a node type
(`inferBinopKernelType`, `Compiler/Type/PostSolve.elm:789`), and the constraint generator records a variable
for every kernel reference, so that fallback is not reached (by reading, not by a run). Monomorphization
reads slots from the module's own `.ecot`, never from an interface.

| Measured with a prototype of the patch below | Today | Fixed |
|---|---|---|
| Base interfaces, 331 files: arrows of exposed values that have an index (M) | 5,130 of 5,133 | 0 |
| Modules compiled for nl-e1 / x12-e6 / x13-e9 (M) | 5 / 153 / 153 | 1 / 1 / 1 |
| Parse, check and build for the same edits (M) | 2.57 / 17.80 / 17.18 s | 0.40 / 0.42 / 0.36 s |
| The same phase summed over the 27-edit replay (M) | 133.0 s | 66.7 s |
| Module compilations caused only by indices, over all edits (M) | 412 | 0 |

By edit: 14 recompile importers only because of indices, 3 for that and a real change, 1 (x13-e3) only for a
real change, and 9 show no change in this replay (M). Three of those 9 edit only `Terminal.Main`, which the
replay does not build.

**What the prototype showed (M).** All `.ecot` files are byte-identical with and without the patch, for
the base and all 27 edits. The full bundles of the base and of nl-e1 equal the reference bundles, and
those of x12-e9, x13-e1 and x12-e6 equal the base's, as they should.

**What it did not show.** No test suite and no gate was run. Dev mode was not run. No package was rebuilt.
Full bundles were not compared for the other 23 edits, only their `.ecot` files.

## Design

`typeCheckTyped` already holds the annotations before stamping, as `solvedAnnotations`
(`Compiler/Compile.elm:408`). It returns them too, and `compileTyped` puts them in the artifact, whose
only use is to build interfaces. The optimizer still gets the stamped ones.

```diff
 compileTyped (:220)
-  Ok { annotations, typedCanonical, nodeTypes, ... } ->
+  Ok { annotations, interfaceAnnotations, typedCanonical, nodeTypes, ... } ->
 compileTyped, the TypedArtifacts record (:243)
-  , annotations = annotations
+  , annotations = interfaceAnnotations
 typeCheckTyped, result type (:377)
   { annotations : Dict.Dict Name (Can.Annotation Name)
+  , interfaceAnnotations : Dict.Dict Name (Can.Annotation Name)
 typeCheckTyped, result (:507)
   { annotations = stampedAnnotations
+  , interfaceAnnotations = solvedAnnotations
```

- **Package path:** affected and fixed by the same patch, because `Builder/Deps/Details.elm:2469` builds a
  package's interfaces from the same field.
- **Dev mode:** affected and fixed in the same way, because the stamping does not depend on the mode (R).
- **JavaScript path:** `compile` never stamps, so its interfaces do not change, and a small project showed
  all slots 0 (M). A JavaScript build and an MLIR build of one project share the `.eci` files: today each
  switch between them rewrites the files, and after this part both write the same bytes (M, small project).

**Rejected:** ignoring slots in the comparison only. The file would then hold stale numbers, and a hash of
it (part 01) would still change. Renumbering the slots per annotation keeps data nobody reads.

**Format.** The layout does not change: a slot is still written, always as 0. `interfaceFormatVersion`
(`Compiler/IR/Canonical/Interface.elm:445`) and `detailsFormatVersion` stay as they are.
Old `.eci` files still decode. The first time a module is recompiled its old file differs from the new one,
so its importers are compiled once more; after that the saving applies. Interfaces of packages already in
the package cache keep their old slots, which nothing reads.

**Other parts.** Parts 01, 06 and 07 change `d.dat`; this part does not. Part 01's interface hashes work
without this part but would change as often as the files do today. Part 06 requires this part.

### Invariants

`LSS_031` (`design_docs/invariants.csv:706`) is out of date. It says the stamping is behind the flag
`lss.arrowSolverRoots`, "DEFAULT-OFF", which "must STAY off". That flag no longer exists in `compiler/src`,
and the default engine always uses the slots (`assignFlagsFor` in `Compiler/Pipeline/Steps.elm`).
Its other claims were checked and hold. Replace everything from "Flag lss.arrowSolverRoots" up to the
source column with:

> There is no flag (lss.arrowSolverRoots was removed, LSS_041): the solver engine always resolves the
> slots. The slots of a module's types are
> meaningful only together with that module, so they are written to its .ecot and never to its interface:
> Compiler.Compile gives TypedArtifacts.annotations, from which I.fromModule builds the interface, the
> annotations from before stamping. An index in an interface changes with private edits and recompiles
> every importer.

Add to `LSS_032` (line 708): "An interface (.eci, i.dat, package artifacts) is written with slot 0 for every
arrow. One written by a compiler from before this rule may hold other values, in the same format version, so
a reader of an interface must ignore the slot."

## Steps

**IF1. The failing test.** Add cases to `test/scripts/incremental-check.test.js`, which part 01 creates
(step SI1) and runs from `run-compiler-io-tests`, a part of `full`. If this part lands first, it creates the
file and wires it in as SI1 says. The project is `Main` → `Mid` → `Util`. `Util` exposes `area` and `scale`,
both with arrows, and has a private `helper` that `area` calls. Each case builds with `--optimize
--output=out.mlir`, edits `Util.elm`, and builds again.

| Edit | `Util.eci` bytes | `Mid.ecot` rewritten |
|---|---|---|
| Body of `helper` grows from `n + 1` to `(n + 2) * (n - 3)` | same | no |
| Body of `area` grows | same | no |
| A private function is added first in the file | same | no |
| `Util` exposes one more function (`Mid` is not edited) | different | yes; part 06 turns this into "no" |

Each case also compares the second output with that of a build of the same sources without `eco-stuff`. The
first three cases must fail today; the last must pass. Repeat the first case without `--optimize`, reading
the `dev` folder.
*Check:* `node --test test/scripts/incremental-check.test.js`; the first three cases and the dev case fail,
on the `.eci` comparison (M on a small project with the native compiler, with and without `--optimize`).
After seeing them fail, mark those four `{ todo: "IF2" }`, as SI1 does with its cases: the file runs in
`full`, which must stay green until IF2. IF2 removes the marks.

**IF2. The patch.** Apply the diff above to `Compiler/Compile.elm`. In the doc comment of
`TypedArtifactsData` (:105) say that `annotations` are the solver's, not stamped, because interfaces are
built from them. In that of `typeCheckTyped` (:340) add `interfaceAnnotations`, the annotations before
stamping; its `annotations` stay stamped.
*Check:* `cmake --build build --target guida` first, since the test runs `compiler/bin/index.js`, which loads
the built `guida.js`; then `node --test test/scripts/incremental-check.test.js`: the cases of IF1 pass with
their marks removed. `cmake --build build --target elm-tests` passes.

**IF3. The compiler's own build.** With a bootstrapped `eco`: `INCREMENTAL_ARGS="--edits all" cmake --build
build --target incremental-build`. This needs part 01's step SI2, which makes the script's clean build start
without `eco-stuff`. Until then the clean build reuses the `.ecot` files of the warm one, and `--no-cache`
would too: it stops a build from writing them, not from reading them (`OneShot`, `Builder/Build.elm:194`).
*Check:* all 27 outputs equal; in the `build n=` lines of the warm logs, nl-e1, x12-e6 and x13-e9 compile 1
module each. The counts hold in an `--edits all` run only because SI2 also puts a file's old modification
time back when an edit is taken back. Without that, `patch -R` gives the file a new time, `crawlWithTime`
(`Builder/Build.elm:964`) takes it as changed, and every later edit compiles it again (x12-e6 would show
about 7 modules and x13-e9 about 15). If SI2 is not there yet, run the three edits one at a time with
`--edits`.

**IF4. Invariants.** Make the two edits to `design_docs/invariants.csv` given above.

## Gates

- IF1's cases pass, and IF3 finds all 27 edits equal.
- Measured once on nl-e1 and x12-e6 and compared with the recorded "Today" column: about 2 s and 17 s less
  in parse, check and build.
- Owed at the end, once, on the user's go: `cmake --build build --target full`, bootstrap, validate.

## Risks and open decisions

| Risk | What catches it |
|---|---|
| Something does read an imported slot | `.ecot` files and bundles would differ: IF3. None did in the prototype. |
| A later change stamps the interface again | IF1 |

No decision is open.

## Not in this plan

- Importers recompiled because of a real interface change they do not use: part 06.
- Stale importers: part 01.
- Private types and aliases stored in the interface: part 06.

## As built (2026-12-26)

IF1, IF2 and IF4 are in the tree. IF3 was run for three of the 27 edits. Machine of every number here: Intel
Xeon 6521P, 24 CPUs, 15 GB RAM, container.

**What was run.**
- `incremental-check.test.js` on Stage 1 before the patch: the four cases on private edits fail with
  "whether Util.eci changed" (as `todo`), the case with one more exposed function passes. After the patch,
  with the marks removed, all 13 cases of the file pass.
- The compiler's source with a native compiler of this tree (`eco-p02`), clean and after each edit from the
  clean build's caches. All four bundles are those of clean builds by the compiler of before the series.

| Build | Modules before (master's table) | Modules now |
|---|---|---|
| clean | all | 325 |
| nl-e1 | 5 | 1 |
| x12-e6 | 152 | 1 |
| x13-e9 | 152 | 1 |

**Checked by reading.** `TypedArtifacts.annotations` has three users, two in `Builder/Build.elm` and one in
`Builder/Deps/Details.elm`, and each only passes it to `I.fromModule`. The typed optimizer is still given the
stamped annotations, and through it the `.ecot` file. The solver builds annotations with `Can.tLambda`, so
all their slots are `NoArrow` before stamping.

**Deviations.**
- The cases are named (f) in the test file. They also check that exactly the expected modules are compiled:
  `Util` alone for the private edits, `Util` and `Mid` when `Util` exposes one more function.
- The new text of `LSS_031` replaces up to the last `;` of the row: the old text had `;` inside it.
- `elm-format` also moved one import of `Compile.elm` (`TypeIntern`) into order.

**Checks at the plan's end (2026-12-26).**
- `elm-tests`: 23,549 passed, 0 failed. The 13 cases of `incremental-check.test.js` pass on Stage 1.
- The frozen source of the compiler after each of the 27 edits, from a clean build's caches, with a native
  compiler of this tree: all 27 bundles equal those of clean builds by the compiler of before the series
  (`local-dev/incremental-dev/logs/tier2-p02.txt`).
- Modules compiled, over the 27 edits: 1 in 23 of them. The others: `nl-e5` 31 (33 before), `x12-e4` 24 (24),
  `x13-e3` 152 (152) and `x13-e7` 152 (159), whose interfaces really change (part 06). The sum over the corpus
  falls from 790 to 382.

**Owed.** One run of `check-incremental-build.py --edits all` itself; the recorded phase timing after `nl-e1`
and `x12-e6`; and on the user's go `full`, `bootstrap` and the heap-validate run.

**The corpus gate (2026-12-27, the coordinator).** With a native compiler of the tree as it was after parts 01,
02, 03, 08, 09 (FP1 to FP4) and 04: `check-incremental-build.py --edits all --state-file` passes for all 27
edits (bundle and state file equal those of a clean build), and `--replay 20` passes all 20 steps
(`local-dev/incremental-dev/logs/gate-incr-edits-p04.txt`, `gate-incr-replay-p04.txt`).
