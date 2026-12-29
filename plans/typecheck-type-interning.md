---
status: done
updated: 2026-12-29
---

# Intern finished types in the type checker, and write each alias body once per `.eci`

Reviewed adversarially against the code and lowered on 2026-12-28. Built on 2026-12-28. `TypeTable` and `TypeIntern` moved from `Compiler/IR/Typed` to `Compiler/IR/Canonical`, because the interface format uses them and folders may not import each other in a cycle.

## Overview: what this achieves

- **Today:** every use of a type alias carries a full copy of its body, in the `.eci` file and again in the solver. Aliases that use an alias twice double in size per level.
- **Part A, files:** each `.eci` stores an alias body once and refers to it by number. A 100-field record used by 200 functions takes 2.26 MB today; the target is under 100 KB. Loading shares the one copy.
- **Part A, side benefit:** private edits stop changing the `.eci` through solver numbers (F-2 in `design_docs/incremental-builds/08`), so importers are recompiled less often.
- **Part B, memory:** a use of a large alias costs one solver variable until something looks inside. The 200-field, 3,000-function test peaks at 1,147 MB; the same test with a custom type peaks at 476 MB, which is roughly the best B can reach.
- **What stays the same:** which programs compile, their error messages, and the generated code.
- **What it won't fix:** field access, record literals and updates still open one level (200 variables for 200 fields). Monomorphization's own type walks are untouched. Elm OS has not been profiled.

A and B are independent. Do A first: it is smaller and gives the file-size win alone.

## Part A: one alias body per `.eci`

**A1. Normalise types in `Interface.fromModule`** (`compiler/src/Compiler/IR/Canonical/Interface.elm`)
- Add `normalise`, applied to values, binops, union constructor arguments and alias bodies, threading `Dict ( comparable home, name ) (Can.Type Name)`.
- Rules:
  - `TLambda _ a b`: slot becomes `NoArrow`. Importers never read it (`srcTypeToVar` and `fromSrcType` drop it).
  - `TAlias home name [] _`: becomes the memo's single `TAlias home name [] (Holey body)`.
  - `TAlias` with arguments: recurse, but keep `Holey` or `Filled` as it is.
- Fill the memo in this order, so the result doesn't depend on which use comes first:
  1. the module's own alias declarations, keeping field indices (they order record-constructor arguments);
  2. `Holey` uses of foreign aliases, field indices set to 0;
  3. `Filled` uses still missing, field indices set to 0.
- Guarantee: one body per zero-parameter alias per file. An inferred type using an alias with parameters may still hold one body per distinct set of arguments.

**A2. Interned walk with an alias memo** (`IR/Typed/TypeIntern.elm`, `IR/Typed/TypeTable.elm`)
- Plain `internType` walks the whole expanded tree, which is exponential for nested aliases even when the output is small.
- Add `internTypeShared`: as `internType`, but a zero-parameter alias found in a `Dict ( home, name, filled ) Int` returns its id at once.
- Add `TypeTable.internShared` (memo held in `Builder`) and `TypeTable.rows : Builder -> List Entry`. The `.ecot` path keeps using `intern`.
- Sound only after A1, which leaves one body per key. Say so in both docstrings.

**A3. Packed form and format 2** (`Interface.elm`)
- `type alias Packed = { rows : List Entry, home, values, unions, aliases, binops }`, with every type replaced by its row id.
- `pack : Interface -> ( Packed, Builder )`, always from an empty builder. `DependencyInterface.Private` gets the same treatment.
- Layout: version byte, string table, type table, then the body in today's field order, names as string indices and types as `TypeTable.reference`.
- Collect strings from `TypeTable.collectStrings` plus every name in the body. A missing one crashes, which is what we want.
- Decode with `StringTable.tableDecoder`, `TypeTable.decoder`, then `refDecoder`.
- `i.dat`, `d.dat`, `artifacts.dat` and `typed-artifacts.dat` embed interfaces through these same functions, one pair of tables per interface.

**A4. Changed check** (`Builder/Build.elm`, `writeObjectsAndFinalizeCompile`)
- Replace `maybeOld /= Just ctx.iface` with a comparison of the two `Packed` values, each from **its own** builder.
- Never share a builder: the alias memo would give the new body the old body's id and hide a real change.
- Row numbers depend only on structure, so equal packed values mean equal interfaces.

**A5. Versions**
- `interfaceFormatVersion` 1 to 2, and `detailsFormatVersion` 1 to 2. Without the second, a readable `d.dat` beside an unreadable `.eci` can end in a corrupt-cache error.
- `V.compiler`: its docstring requires a bump for any cache format change. That moves `~/.eco/<version>`, so packages are fetched or rebuilt. See the question at the end.

**A6. Tests**
- Round trip of public and private interfaces, with fuzzed types (reuse `TypeTableTest`'s fuzzer).
- One row per zero-parameter alias, with annotated and inferred uses mixed.
- Rebuild: `A.Model` changes a field; M exposes `f : A.Model -> Int`; N imports only M. N must be recompiled.
- Rebuild: a private edit in M that adds a definition leaves M's `.eci` unchanged.
- Ten levels of doubling aliases encode, decode and compare without blow-up.
- A record constructor imported from another module keeps its argument order.

## Part B: finished types in the solver

**B1. The table**: new pure module `Compiler/Type/State/Ground.elm`. It must not import `State.IO` or `Type.Type`.
- `Table = { types : TypeIntern.Types, canTypes : Array (Can.Type Name), sources : Dict Int (Can.Type Name), aliases : Dict ( home, name ) (Maybe Int) }`
  - `canTypes` is indexed by interned id: push exactly when an id is new.
  - `sources` holds the `Holey` body of each interned alias that has arguments (used by B3).
- `internAlias : Canonical -> Name -> Can.AliasType Name -> Table -> ( Maybe Int, Table )`, memoised, including `Nothing`.
- It walks the body with an environment from parameter name to id:
  - gives `Nothing` for an arrow, a record extension, or a variable not in the environment;
  - for a `Holey` alias with arguments, interns the arguments, then the body with those bound; a `Filled` one with arguments gives `Nothing`;
  - for a zero-parameter alias, uses the memo.
- Store exactly what `variableToCanType` produces today: aliases `Filled` with arguments substituted, field index 0.
- `contentOf : Int -> Table -> Content` gives `Structure` for unit and argument-free named types such as `Int`, and `Ground id` for the rest.

**B2. New content, no producers yet**
- `Vars.Content` gains `Ground Int`. `IO.State` gains `ground : Ground.Table`, also in the literal at `Monomorphize/Solver/Engine.elm:3089`.
- Fix every reader. The compiler flags exhaustive matches; those marked (!) have a wildcard and would be silently wrong:
  - `Type.isIntVariable` (!): follow the table's aliases to `Basics.Int`. Missing this breaks wide integer literals behind `type alias Id = Int`.
  - `Unify.gatherFields` (!): see B3.
  - `Occurs`: no cycle. `getVarNamesAvoiding`: no names. `makeCopyHelp`: no children. `restoreContent`: nothing.
  - `adjustRankContent`: `Type.outermostRank`, as a zero-argument alias gives today.
  - `variableToCanTypeMiss`: `canTypes[id]`.
  - `contentToErrorType`: a pure `Can.Type -> ET.Type` for closed types; records are `ET.Closed`.
- The monomorphizer shares `Unify` but starts from an empty store with no producers, so it never sees `Ground`. Record that as an invariant and leave its wildcards alone.

**B3. Opening** (`Type/Unify.elm`, helper module `Type/Open.elm`)
- `openS : Variable -> List Variable -> State -> ( State, List Variable )` replaces a `Ground` content by one level, keeping rank, mark and copy:
  - alias without arguments: `Alias home name [] body`; named type: `App1`; tuple: `Tuple1`;
  - record: `Record1` with a fresh `EmptyRecord1` extension;
  - alias with arguments: make the argument variables, then build the body from `sources` with parameters bound to **those same variables**. Today's solver shares them, and separate copies could change the solved types.
- Children get `contentOf` their id. Add them all to the fresh-variable list; `introduce` then sets their rank as for any fresh variable.
- In `guardedUnifyS`, after reading both descriptors and before `actuallyUnify`:
  - both `Ground` with the same id: `merge`;
  - `Ground` against `FlexVar`: `merge`, keeping the `Ground`; against `Error`: `merge` as `Error`;
  - otherwise open the left side if it is `Ground`, else the right, then call `guardedUnifyS` again so both descriptors are re-read.
- Different ids don't mean different types (aliases are transparent), so never report a mismatch from ids.
- `gatherFields` becomes a `Unify` step so it can register opened children. It needs this for `Extensible Model`, where the extension is a `Ground`.

**B4. Producers**
- `Type.Type` gains `GroundN Int`; `Solve.typeToVar` registers `Ground id` for it.
- `Solve.srcTypeToVar` and `Instantiate.fromSrcType`: for `TAlias home name [] body`, call `internAlias`. `Just id` gives one variable; `Nothing` expands as today, and nested aliases still get their own chance.
- An alias with one callback field is therefore expanded one level, with its arrow-free alias fields still shared.

**B5. After solving**
- `Solve.runWithIds` also returns the table; `Compile.typeCheckTyped` passes it to `SolverRoots.stampAndInternNodes`, which starts from `table.types` instead of `emptyTypes`.
- `stampIntern`: if the root is `Ground id` **and** `canTypes[id] == canType`, reuse the id. Otherwise intern as today: PostSolve retypes string literals, so a node typed `String` can sit on a variable holding `Ground Name`.
- `stampArrowRoots`: a `Ground` root has no arrows, so return the type unchanged.
- `addTypeVarNames`: skip zero-parameter aliases, which can't contain variables.

**B6. Tests**
- `Ground` against each content kind, both ways round, including `number` and `comparable` through aliases.
- `Extensible Model`; an alias of an alias; `Pair Int` or `WebData` inside a closed record; an alias with one function field.
- Several mistakes on the same large record: the same errors, text and count, as before.
- `type alias Name = String` with a literal; a wide integer through `type alias Id = Int`.
- Solved node types equal with producers on and off, over the existing test programs (temporary switch, removed before landing).

## Order and gates

- 0: configure a build and record baselines (this checkout has no `build/`, and its git worktree link is broken, so fix that first).
- 1: A1-A6. 2: B1-B2. 3: B3 with unit tests. 4: B4-B5. 5: measure, then docs.
- After each step: `elm-tests` once. After 1 and 4: `full`, `bootstrap`, `benchmarks/incremental-cache-check.sh`, and `full-jvm`.
- Self-compile `out.mlir` byte-identical before and after. A difference is a bug until explained.
- `.ecot` may differ only in solver numbers (arrow slots, variables, scheme roots). Write a small comparer that renumbers them by first appearance.
- Speed, on an unloaded machine, three cold runs: self-compile no more than 2% slower, peak RAM no higher.
- Stop rule: if B4 doesn't bring the 200-field test under 700 MB, profile before going further.

## Docs and invariants

- `design_docs/invariants.csv`: amend ECOT_002 (it says `.eci` strings aren't interned). Add one invariant for the interface format and one for `Ground` (closed, arrow-free, type checker only, never merged by a shared builder).
- Update `theory/compiler/front-end.md` and `build-driver.md`, and mark F-2 cured in `incremental-builds/08` and `09`.

## What the review changed

- A4: one shared builder would have hidden real interface changes, leaving stale importers. Now one builder each.
- B5: reusing ids without checking the type would have written wrong types for string literals.
- A2, B5: several walks I had called linear were exponential for nested aliases.
- B1: the "no variables" test must run after substitution, or `Pair Int` would disqualify a whole model.
- B3: opened aliases with arguments must share their argument variables (found while lowering).
- The reviewer tried and failed to break the core claim: a `Ground` variable behaves as a lazily built copy of today's tree.

## Open question

- Has 0.3.0 shipped? If yes, bump `V.compiler` with A5. If not, I'd keep 0.3.0 and rely on the two format bytes.
