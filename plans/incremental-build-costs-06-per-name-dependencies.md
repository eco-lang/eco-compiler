---
status: partial
updated: 2026-12-27
remaining: "Built, and PN7 passes in full (incremental-build --edits all and --replay 20, elm-tests, run-compiler-io-tests); the timings are recorded. Owed, on the user's go: full, the bootstrap, heap-validate."
---

# Part 06: recompile an importer only when a name it uses changed

Part of `incremental-build-costs-00-master.md`.

Requires part 01 (interface hashes in each module's entry in `d.dat`) and part 02 (no solver indices in
interfaces). Lands after part 07.

## As built (2026-12-26)

PN1 to PN6 and PN8 are in the tree. PN7 is the coordinator's, and was run here for two edits alone and a short
replay. Machine of every number: Intel Xeon 6521P, 24 CPUs, 15 GB RAM, container. Single runs with other builds
on the machine, so the times are indicative.

**An entry's `imports`** is `Dict ModuleName.Raw Imported`, and `Imported` is
`{ interface : String, part : Maybe AskedPart }` with `AskedPart = { asked : I.Asked, hash : String }`.
`detailsFormatVersion` is 4. `RCached` carries a `Maybe Details.Local`, the refreshed entry. In `Build.elm`,
`compileAgainstAsked` makes the two attempts and `compareImports` compares.

**What was run.**
- PN1 on Stage 1 before the change: the seven cases marked "reused" and the turned case of part 02 fail,
  because `User.ecot` (or `Mid.ecot`) was written; the others pass. After PN6 all 48 cases of the file pass, on
  Stage 1 and, through a copy that starts a native `eco`, natively. No `todo` is left. Every build of the file
  that succeeds is asked for `ASKED fallback=0`.
- PN2 and PN3: 81 unit tests, run alone, pass.
- PN4 alone (a compiler without PN5 and PN6): bundles of the references with 325, 1 (`nl-e1`) and 152
  (`x13-e3`) modules compiled, as the compiler of before, and `fallback=0` in each. All 325 `.ecot` and 325
  `.eci` files of its clean build are byte for byte those of the compiler of before. The same holds for the
  final compiler.
- "Parse / check / build" of the clean self-build: 26.1 s before, 26.0 s with PN4, 27.3 s with PN5 and PN6.
  Differences of that size are within what single runs vary by.
- The final compiler on the compiler's source; every bundle is that of the reference, `fallback=0` in all six:

| Build | Modules before | Modules now | Parse / check / build now |
|---|---|---|---|
| clean | 325 | 325 | 27.3 s |
| nl-e1 | 1 | 1 | 0.15 s |
| nl-e5 | 31 | 2 | 0.31 s |
| x12-e4 | 24 | 21 | 10.4 s |
| x13-e3 | 152 | 2 | 0.15 s (17.0 s before) |
| x13-e7 | 152 | 3 | 0.25 s |

- `check-incremental-build.py`: `--edits nl-e1,x13-e3` is as expected, with 1 and 2 `.ecot` files written. So is
  `--edits x13-e3,x13-e7,nl-e5,x12-e4 --replay 6 --seed 1`, six steps of the edits that really change an
  interface, two of them taken back: 3, 2, 21, 2, 21 and 2 files written. All 13 of its builds have
  `fallback=0`. Three steps of a replay over all edits (`--seed 6`) were as expected too. It was stopped for the
  one above, since none of its edits so far had changed an interface.
- `cli-errors.test.js` on Stage 1: 25 of 25 pass.
- A small project built by the compiler of part 07 and then by this one: both modules compiled once, the right
  output, nothing compiled after that.
- `d.dat` of the self-build grew from 0.83 to 1.18 MB.

**The check that the count can fail does not work as the plan has it.** With `PCtor` left out of the walk the
gate script passes with `fallback=0`. The compiler imports no project module with `exposing (..)`, so each bare
constructor comes from a `T(..)` in an import line, which already asks for the whole type. With `PCtorQual` left
out the script fails as it should: `fallback=198` in the base build and 1 after `nl-e1`. The missing `PCtor` is
found by the check test (`fallback=1` in the case with a clash of constructors in a pattern). So the gate script
says nothing about names written without a prefix. The check test and `ImportUseTest` are what cover those.

**Deviations.**
- `checkDeps` does not mark foreign interfaces. The hashes it returns are those of the project's imports only,
  so an interface with no hash is a package's.
- A type whose constructors are not exposed is left out of the part when only the name of one of its
  constructors is asked for. The text of "Functions" would keep its name.
- A module with no import from the project is compiled in one attempt.
- The cases are named (n) in the test file, 24 of them. "Change a value's type" is two cases, compiled again and
  a type error, and PN5's corrupt interface and PN6's refreshed entry are three cases together.
- `check-incremental-build.py` also asks for the count in the build of `--state-file`, not of `--reference`.
- `design_docs/theory/compiler/build-driver.md` describes the asked parts.

**Owed.** `check-incremental-build.py --edits all` and `--replay 20`; `elm-tests` and `run-compiler-io-tests`
as whole targets; the recorded timing; and on the user's go `full`, `bootstrap` and the heap-validate run.

**Checks at the plan's end (2026-12-27, the coordinator).**
- `elm-tests`: 23,835 passed, 0 failed.
- `run-compiler-io-tests`: 63 passed, 0 failed, 5 skipped (the JVM cases), with all 48 cases of
  `incremental-check.test.js` among those that pass and no `todo`.

**The corpus gate with the series as built (2026-12-27, the coordinator).** With the compiler of the
finished tree (all nine parts): `check-incremental-build.py --edits all --state-file` passes for all
27 edits (wall 5,151 s), `--replay 20` passes all 20 steps (wall 2,054 s), and `--edits all
--unit-cache verify` passes for all 27 edits (wall 2,969 s). Every build printed `ASKED fallback=0`.
The targets `unit-cache` and `state-file` pass in all their parts with the same compiler, and
`elm-tests` on the finished tree is 23,881 passed, 0 failed. The timings are in
`benchmarks/incremental-build-baseline.md`, "2026-12-27: parts 07, 06 and 05".

**Measured for the record (2026-12-27).** One run on an idle machine, against the compiler of part
07 or part 04. After `x13-e3` (an interface change seen by 151 importers) 2 modules are compiled
where 152 were, and the build takes 19.7 s where it took 38.5 s. After `x13-e7`, 3 modules where
152, and 19.0 s where 37.3 s. After `nl-e5`, 2 modules where 31, and 21.5 s where 30.9 s. After
`x12-e4`, 21 modules where 24, and 43.8 s where 44.8 s. Over the 27 edits the sum of modules
compiled is 51 where it was 382. These are the plan's gate counts.

## Aim

Today any change to a module's interface recompiles every module that imports it. Adding one exposed
function to `Compiler.Core.Name` recompiles its 151 importers in the self-build, of which only the one
edited to call it mentions it. After this part an importer is recompiled only when something it asks that
interface for has changed.

## What we know

Machine: Intel Xeon 6521P, 24 CPUs, 15 GB RAM, container; single runs. The workload is the compiler's
self-build with the edits of `test/incremental/edits/MANIFEST.tsv`. M = measured, R = read from code, E =
estimated. "Modules" and seconds are for parse, check and build, with part 02's fix in place. They come from
a replay whose roots also include `Common.Format.Render.Box`, an importer of `Compiler.Core.Name` that
`src/Terminal/Main.elm` does not reach. So x13-e3 and x13-e7 count one module more here than in the gate's
build.

| Edit | Real interface change | Modules (M) | Seconds (M) | Importers whose `.ecot` did not change (M) | Importers that ask for the changed name (M) |
|---|---|---|---|---|---|
| x13-e3 | `Name.isQualified` added | 153 | 17.3 | 151 of 151 | 0, besides the edited `Parse.Kernel` |
| x13-e7 | annotation of `Name.toChars` | 153 | about 17.5 | 150 of 152 | 2 |
| nl-e5 | constructor added to `Config.ParallelOpt` | 31 | 8.62 | 29 of 29 | 1, `Terminal.Make`, which is edited too |
| x12-e4 | field added to the alias `Ctx.FuncSignature` | 24 | about 10.5 | 3 of 23 | not counted |

The last column comes from a script that reads the source text and applies the rule under "What an
importer asks for". On x13-e7 it finds exactly as many importers as there are changed `.ecot` files. A
simpler rule, "the name occurs anywhere in the importer", finds 9, because other modules also have a
`toChars`.

The same script gives the size of the data: 341 modules, 2,714 pairs of a module and a project module it
imports, 15,748 names asked for, 151 KB of text (M). No import in the compiler uses `exposing (..)`, so
the self-build does not exercise that case (M).

**Not shown.** No prototype of this part exists. The table shows how much there is to save, not that the
design below saves it.

## What an importer asks for

**One place reads interfaces (R).** When a project module is compiled, the interfaces of its imports are
read only by `Foreign.createInitialEnv` (`Compiler/Canonicalize/Environment/Foreign.elm:61`), called from
`Canonicalize.canonicalizeWith` (`Compiler/Canonicalize/Module.elm:112`). It makes tables of names. Every
later use is a lookup in those tables of a name written in the source: `findVar` and `findVarQual`
(`Compiler/Canonicalize/Expression.elm:1624`, `:1660`), and `findType`, `findTypeQual`, `findCtor`,
`findCtorQual` and `findBinop` (`Compiler/Canonicalize/Environment.elm:316-420`). What a lookup returns is
copied into the module's tree (`CANON_006`), so type checking, pattern checking and the optimizer never go
back to an interface.

So the compiled module depends only on its source and on the answers to the names it writes. "No such
name" is an answer too: with `exposing (..)`, a name added to one module can clash with the same name from
another.

**The asked set** of module X for an imported module D is computed from X's parsed source, for each
`import D` line with prefix P (the alias, or the full name):

| Written in X | X asks D for |
|---|---|
| `P.x`, `P.T`, `P.C`, in expressions, patterns and types | that name |
| `import D exposing (x, T, (+))` | each listed name |
| `import D exposing (T(..))` | `T` with all its constructors |
| `import D exposing (..)` | every name and operator X writes without a prefix |

Two import lines for one module give the union of their sets. Two modules under one prefix are both asked
for every name under it, so a new clash is seen. X's own names and local variables are not subtracted: that
can cost a needless recompile, never a stale one.

**The answer** for a name is the part of the interface that `createInitialEnv` can hand out for it:

| Kind | Compared | Why this is enough |
|---|---|---|
| Value | its annotation, variable names included | `number`, `comparable`, `appendable` and `compappend` are recognized by variable name |
| Type alias | the whole declaration | Uses copy the body. It also defines the record constructor. |
| Custom type, asked only as a type (also when a constructor has the same name) | the number of type parameters | `Env.Union` holds only that and the home |
| Custom type listed as `T(..)`, or any of its constructors asked as a constructor | the whole declaration | A constructor or pattern carries the whole type (`Env.Ctor`) |
| Operator | function name, annotation, associativity, precedence | `binopToBinop`, `Foreign.elm:337` |
| Private type or alias; constructors of an opaque type | nothing | `toPublicUnion` and `toPublicAlias` drop them (`Compiler/IR/Canonical/Interface.elm:298`, `:314`) |
| Any | the package of D | part of every home |

**Types inside an annotation.** An alias inside an annotation is stored expanded. If the alias changes, the
annotation changes with it, also when X does not import the alias's module: the module between them
asks for the alias, is recompiled, and its own interface changes. A custom type inside an annotation is stored
as a name and arguments only. X cannot look inside it without writing a constructor, and then it asks for
that constructor.

**Packages and kernel modules** are not covered and need not be. A change to a package or to the versions
makes `Details.load` rebuild `d.dat` with no module entries, so every module is compiled. So does a change of
`--kernel-package`, which part 01 records as `kernelPackage` in `DetailsData`. A kernel module
(`RKernelLocal`) already counts for nothing, because kernel names are not checked against an interface.

## Options

| | A. Hash the exposed part | B. Hash the asked part |
|---|---|---|
| Covers | private types and aliases, constructors of opaque types | those, and exposed names the importer does not ask for |
| Gain on the 27 edits | 0 edits (M) | x13-e3, x13-e7, nl-e5; a little on x12-e4 |
| Needs | one function on interfaces | also the asked set, two more fields in `d.dat`, and a comparison that may load an interface |
| Can miss a dependency | no | only if the asked set is wrong; see the next section |

**Recommendation: B.** A is not a useful first stage: B's function on interfaces includes it.

## Design

### A wrong asked set must not give a stale module

If the asked set missed a name, an importer could be reused although that name changed. The result would be
a program that behaves differently from a clean build, or a type error that is not reported, and nothing
would say so.

The design rules this out by construction. A module is compiled **against the asked part itself**: each
project interface is first cut down to what the asked set names, and `createInitialEnv` sees only that. The
hash that is stored is the hash of that same cut-down interface. The compiler cannot use something that was
not hashed, because it was not given it. A name missing from the set is then "not found", at once and in
every build, clean ones included.

If compilation against the cut-down interfaces fails, for any reason, the module is compiled again against
the whole ones and that result counts. This gives error messages their full list of suggestions, and costs
time only for modules with errors. If the second attempt *succeeds*, the asked set was wrong. The module
is good, but it is stored without an asked part, so it is reused only when the whole interface is equal, as
after part 01. The build counts these cases, and the gate script and the check test
fail unless the count is zero (PN4).

One case is left, and the count cannot see it, because the first attempt succeeds: a clash that the cut-down
interfaces hide. Values, types, constructors and operators can each clash. It needs a name that is asked of
one module and not of another that also offers it. The rule rules this out, since both get the same names
from the same prefix or from `exposing (..)`; PN1 and PN2 test it for each of the four kinds.

### Functions

1. **`Compiler/Canonicalize/ImportUse.elm`** (new). `asked : Src.Module -> Dict ModuleName.Raw Asked`, with an
   entry for every import line. `Asked` holds five sorted lists: `values`, `types`, `ctors`, `openTypes` (the
   types listed with `(..)`) and `ops`. They are kept apart because a type and a constructor often share a
   name: 119 of the compiler's 438 types exposed with `(..)` have a constructor of their own name (M). The
   type `Asked`, its encoder and its decoder are defined in `Compiler/IR/Canonical/Interface.elm`, so that
   `IR` does not import a pass. The function walks the parsed module, in values, local definitions, unions,
   aliases and ports:

   | Syntax | List |
   |---|---|
   | `Var`, `VarQual` | `values` or `ctors`, by their `VarType` |
   | `PCtor`, `PCtorQual` | `ctors` |
   | `TType`, `TTypeQual` | `types` |
   | `Op`, `Binops` | `ops` |
   | `exposing` list: `Lower`; `Upper` without and with `(..)`; `Operator` | `values`; `types`, `openTypes`; `ops` |

   Every `case` lists all constructors, with no `_` branch, so new syntax does not compile until it is
   handled.
2. **`Interface.askedPart : Asked -> Interface -> Interface`** in `Compiler/IR/Canonical/Interface.elm`
   (`restrict` is taken there).
   - It keeps the values in `values` and the operators in `ops`.
   - It keeps a public alias if its name is in `types`, `openTypes` or `ctors`: an alias of a closed record
     defines a constructor of its own name.
   - It keeps an open union whole if it is in `openTypes` or one of its constructors is in `ctors`.
   - A union asked only through `types`, or a closed one asked in any way, becomes a `ClosedUnion` with its
     type parameters, no constructors and fixed `opts`. The type parameters keep their names, so renaming one
     recompiles; that is rare and harmless.
   - Everything else is dropped.

   The caller maps over the interfaces it was given, not over `asked`, so the result has an entry for each
   import. An import of which nothing is asked becomes an interface with its package and four empty
   dictionaries. `addImport` crashes on a missing entry (`Utils.dictFind`, `Foreign.elm:168`).
3. **The hash** is `Eco.Hash.bytes128` of the encoded asked part (`interfaceEncoder`, :407).

### `d.dat`: how this refines part 01

Part 01 gives each entry `interface`, the hash of the module's own `.eci`, and
`imports : Dict ModuleName.Raw String`, the `interface` each project import had when this module was
compiled. This part leaves `interface` alone and widens the value type of `imports`:

```elm
imports : Dict ModuleName.Raw Imported

type alias Imported =
    { interface : String                              -- part 01's hash, unchanged
    , part : Maybe { asked : Asked, hash : String }   -- Nothing: only `interface` may be used
    }
```

There is one hash for all names asked of one module, not one per name. The decision is the same, and
2,714 hashes are stored instead of 15,748.

The recorded imports and the project imports of this build must be the same modules; otherwise the module is
compiled again. Then, for each import, in this order:

1. `interface` equal to the import's current one: unchanged. No interface is read. This is the case for
   nearly every import.
2. `part` is `Nothing`: changed.
3. Otherwise take D's current interface, from memory if D was compiled in this build and through
   `loadInterface` (`Builder/Build.elm:1665`, which reads each file at most once) if not. Compute the asked
   part and compare the hashes. If the file cannot be read, the result is `DepsBlock`, as today when the
   interfaces of a changed import cannot be loaded. It never counts as unchanged.

If every import is unchanged, the module is reused. If step 3 was needed, its entry gets the new whole
hashes, so the next build stops at step 1. That is sound: compiling against the new interface would give
the same module, since its input is the same.

A module that fails to compile keeps its old entry (`addNewLocal`, `Builder/Build.elm:2315`), which
describes its last successful compilation, so its comparison keeps failing until it is compiled again. Part
01's marker for killed builds (`d.building`) is needed here for the same reason as there, and works
unchanged.

### Format

`detailsFormatVersion` (`Builder/Deps/Details.elm:2716`) goes from 3 to 4: it is 1 today, part 01 makes it 2
and part 07 makes it 3. A `d.dat` of the old format fails to decode, `load` makes the details afresh with no
module entries, and every project module is compiled once. Packages are not rebuilt. `.eci` and `.ecot` do
not change. Part 07 changes the time and path fields of the same entries, which this part does not touch.

### Invariants

`CANON_006` is what makes the asked set sufficient; it stays as it is. Part 01's `BUILD_001` says a module
is reused only when the interface hashes of its imports are equal; add "or, for an import whose hash
differs, when the hash of the part asked of it is equal (CANON_007)". New row:

> `CANON_007;Canonicalization;Cache;tested;A module of the project is compiled against the asked parts of its project imports (Interface.askedPart of ImportUse.asked), never against their whole interfaces, except to report errors or when that attempt fails. The entry in d.dat stores the hash of exactly those asked parts, so a module can be reused when they are equal. A pass that needs more from an import must widen ImportUse.asked and must not read the interface by another way.;Compiler/Canonicalize/ImportUse.elm|Compiler/IR/Canonical/Interface.elm|Builder/Build.elm`

## Steps

"The check test" is `test/scripts/incremental-check.test.js`, which part 01 creates (step SI1) and
`run-compiler-io-tests` runs.

**PN1. The tests, failing first.** Add to the check test small projects `Main` → `User` → `Lib`, where only
`Lib` is edited. Each case checks whether `User.ecot` was rewritten, and that the output, or the error text,
equals that of a build of the same sources without `eco-stuff`. Turn the last case of part 02's IF1 around:
`Mid` is now reused.

| Edit to `Lib` | `User` | Expected | Today |
|---|---|---|---|
| Expose a new value | does not write it | reused | recompiled |
| Change the type of an exposed value | does not write it | reused | recompiled |
| Add a private alias | - | reused | recompiled |
| Add a constructor to an opaque type | writes the type | reused | recompiled |
| Add a constructor to an open type `T = A Int` | writes only the type `T` | reused | recompiled |
| Add a constructor to an open type `T = T Int` | writes only the type `T` | reused | recompiled |
| Expose a new value | imports `Lib` and uses nothing of it | reused | recompiled |
| Add a constructor to an open type | has a `case` on it without `_` | missing-pattern error | same |
| Change a value's type | uses it | recompiled, or the type error | same |
| Change `a` to `comparable` in an annotation | uses it with a function | type error | same |
| Add a field to an alias | uses only a value of that type | recompiled | same |
| The same, with a module between `User` and `Lib` | does not import `Lib` | recompiled | same |
| Expose `x` | imports `Lib` and `Lib2` with `exposing (..)` and writes `x` from `Lib2` | ambiguous-name error | same |
| Expose a type `Z` | imports both with `exposing (..)` and writes the type `Z` of `Lib2` | ambiguous-name error | same |
| Add a constructor `Z` to an open type | imports both with `exposing (..)` and writes the constructor `Z` of `Lib2` in an expression | ambiguous-name error | same |
| The same | writes it in a pattern | ambiguous-name error | same |
| Expose `x` | imports both under one prefix `L` and writes `L.x` | ambiguous-name error | same |
| Expose `x` | imports both with `exposing (..)` and defines its own `x` | same output | same |
| Stop exposing a value that is only listed in `exposing (x)` | lists it | import error | same |
| Break `User` through `Lib`, then change something unrelated in `Lib` | uses the broken name | the error is still reported | same, after part 01 |

Operators cannot be declared in an ordinary project, so PN2 tests their clashes and PN3 their fields.
*Check:* run the file with `node --test`. The seven cases marked "reused" and the turned one fail, because
`User.ecot` (or `Mid.ecot`) was rewritten; the others pass. Read the messages, then mark the failing cases
`{ todo: "PN5" }`, as SI1 does with its cases: the file runs in `full`, which must stay green.

**PN2. The asked set.** `ImportUse.elm`, with `compiler/tests/Compiler/Canonicalize/ImportUseTest.elm`: one
case for each row of the first table above and for each place a name can stand, including names inside `let`
annotations, record updates, port types and nested patterns. Further cases: a type and a constructor of one
name go to different lists; an import with no use has an entry with empty lists; with two `exposing (..)`
imports, a bare value, type, constructor (in an expression and in a pattern) and operator is asked of both.
*Check:* `cmake --build build --target elm-tests`.

**PN3. The asked part.** `Interface.askedPart`, with a new test file
`compiler/tests/Compiler/IR/InterfaceAskedPartTest.elm`: one case for each row of the second table,
including each field of an operator, a type with a constructor of its own name, and an empty `Asked`.
*Check:* `elm-tests`.

**PN4. Compile against the asked part.** `Build.compile` (`Builder/Build.elm:1972`) cuts down the interfaces
of the project's own modules. Interfaces of packages (`RForeign`) stay whole, so `checkDeps` must say which
of the interfaces it returns are foreign. `compileOutside` (:2918) keeps whole interfaces: such a root is
compiled in every build. Nothing is reused differently yet, so this step can be judged alone.
- **The second attempt** wraps the calls of `Compile.compileTyped` (:2225) and `Compile.compile` (:2034),
  before the result handlers. So a documentation error causes none, and files are written once. It stays
  inside `withModuleStage`, so `build n=` counts the module once.
- **The count.** `Builder/Eco/FEStats.elm` gets a counter in `State` (:142), its place in `stateEncoder` and
  `stateDecoder` (:968), a function that raises it through `modifyState` (safe when modules compile in
  parallel), and, in what `prettyPrint` writes to standard error, a line of its own, `ASKED fallback=<n>`,
  starting in the first column and printed also when the count is 0.
- **What fails on it.** `test/scripts/check-incremental-build.py`: `build` adds `ASKED` to the pattern of
  counts it reads (`STATE|CACHE` today). A missing `fallback`, or one that is not 0, is a failure for the
  base, the warm and the clean build. Today the counts of the base and the clean build are thrown away; the
  base and the clean build are the ones that compile every module. The check test passes `--stats` and
  asserts `ASKED fallback=0` in every build that succeeds.

*Check:* the cold self-build writes the same bundle and the same `.ecot` files as before the step, and the
gate script passes with its default edit. To see that it can fail, leave `PCtor` out of the walk once: the
script must report the fallback. The CLI error tests (`node --test test/scripts/cli-errors.test.js`) give
the same texts; measure the build phase of the cold self-build once against the recorded baseline. The cost
should be well under a second of CPU time (E).

**PN5. Store and compare.** Change `imports` in `LocalData`, and `localEncoder` and `localDecoder`
(`Details.elm:3051`, `:3067`), which need an encoder and a decoder for `Imported`. Raise
`detailsFormatVersion` to 4. After part 01's step SI3 the check phase puts the current hashes into `imports`
before it calls `compile`; it now puts them there with `part = Nothing`, and `compile` fills in `part` when
the first attempt succeeded. `buildRNew` and `buildRSame` (`Build.elm:2189`, `:2170`) store it through
`CompileResultContext`. Replace the comparison that SI3 puts in `checkDepsHelp` (:1537) with the one above.
Add a case to the check test: change a value of `Lib` that `User` does not write, corrupt `Lib.eci` after a
build that compiled `Lib` but not `User`, and build `User`. The build must report a corrupt cache, and must
not reuse `User`. A second entry point that imports only `Lib` makes such a build. Take the `todo` marks
off.
*Check:* all cases of PN1 pass. A build over a `d.dat` of the previous format compiles every module once and
gives the right output.

**PN6. Refresh the entries.** `RCached` (`Build.elm:1140`) carries an optional new entry, set when step 3
was needed. `handleCachedWithArtifactCheck` (:1302) makes it and `addNewLocal` (:2314) stores it; the
encoder at :3191 and its decoder follow the type.
*Check:* a case of the check test makes the first edit of PN1, builds, then builds twice more without edits:
`User.ecot` is not rewritten, and the entries in `d.dat` hold the new hash after the first of these builds
(seen as: a corrupted `Lib.eci` does not disturb the last one, since it is not read).

**PN7. The corpus.** `INCREMENTAL_ARGS="--edits all" cmake --build build --target incremental-build`, then
the same with `--replay 20`, which makes and takes back edits on top of each other; some stale entries need
more than one edit to show. Both need part 01's step SI2, which makes the clean build start without
`eco-stuff`. Without it the clean build reuses the `.ecot` files under test and hides a stale one;
`--no-cache` has the same fault, because it only stops writing.
*Check:* the script passes, which since PN4 includes `fallback=0` in every build; and the module counts under
Gates.

**PN8. Documents.** Add `CANON_007` to `design_docs/invariants.csv`; update the module comment of
`Builder/Build.elm` (:30-60, the rules for reuse) and that of `LocalData` in `Details.elm` (:318).

## Gates

| Edit | Modules compiled, now → expected | Seconds, now → expected (E) |
|---|---|---|
| x13-e3 | 152 → 2 | 17.3 → about 0.5 |
| x13-e7 | 152 → 3 | about 17.5 → about 0.7 |
| nl-e5 | 31 → 2 | 8.6 → about 1 |
| x12-e4 | 24 → 21 to 24 | about 10.5 → about 10 |
| The other 23 | unchanged | unchanged |

- "Now" is after parts 01, 02 and 07, for the gate's build of `src/Terminal/Main.elm`; the seconds are those of
  the replay. The counts are the rewritten `.ecot` files that the script prints for each warm build (SI2);
  the `build n=` line of each `-warm.log` must agree.
- Module counts are exact conditions, except x12-e4. Seconds are measured once and compared with the
  recorded baseline.
- All cases of the check test pass, and no `todo` is left in `incremental-check.test.js`; all 27 edits and
  the replay are equal to clean builds.
- Owed at the end, once, on the user's go: `cmake --build build --target full`, bootstrap, validate.

## Risks and open decisions

| Risk | What catches it |
|---|---|
| The asked set misses a name | The module does not compile against the asked part: `fallback` is not 0, and the gate script and the check test fail (PN4, PN7). The build stays correct, only slower. |
| Hidden clash between two imports | the ambiguity cases of PN1 for values, types and constructors, and those of PN2, which add operators. `fallback` cannot catch it, and the self-build cannot either: it has no `exposing (..)`. |
| A later pass reads an interface directly | It would have to be handed one: `compile` and `compileTyped` receive only the asked parts. `CANON_007`. |
| The asked part leaves out a field the environment uses | PN3 for each field. Compilation itself also uses the asked part, so PN4's comparison with the previous `.ecot` files shows it. |
| A type error costs a second compilation of that module | accepted; about 0.1 s for a module (E) |
| Cutting down and hashing 2,714 interfaces slows the cold build | PN4 measures it. If it matters, keep a cut-down interface per (module, asked set) in memory. |
| `d.dat` grows by about 0.3 MB (E: names plus hashes) | seen in PN5; it is read and written once per build |

Line numbers are those of today's tree. Parts 01 and 07 change `Build.elm` and `Details.elm` first, so the
functions will have moved and some will have other parameters; the function names are the anchors.

**Decisions for the user:**
1. B rather than A. I recommend B.
2. Compile against the asked part, rather than only hash it. I recommend it. It costs a second compilation
   for modules with errors, and turns a silent stale module into a visible count.

**Decided (user, 2026-12-26):** yes to both.

## Not in this plan

- Dependencies per definition inside a module: one changed name still recompiles the whole importer.
- Asked parts for package interfaces.
- Reducing the 20 real recompilations of x12-e4, which come from an expanded alias in many interfaces.
