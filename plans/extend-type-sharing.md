---
status: done
updated: 2026-12-29
---

# Share more types: open aliases, extensible records and arrows

Follows `plans/typecheck-type-interning.md` (finished types in the solver, `.eci` format 2) and PR 64 (one rewritten copy per finished alias in `AssignMVarIds`). Both share only *finished* types: no type variable, no extensible record, no arrow. This plan extends the sharing to the rest.

Reviewed adversarially against the code and lowered on 2026-12-29. "What the review changed" is at the end.

## Overview: what this achieves

- **Step 1, a repair:** the interning already in the tree changed one kind of error message. It must be fixed whether or not the rest is built.
- **Part A, `AssignMVarIds`:** within one scope a type is rewritten once and then reused, even if it holds variables or arrows. Today every expression whose type is `Paged msg`, `{ a | x : Int }` or a record with a callback gets its own full copy.
- **Part B, the type checker:** a use of such an alias costs a few solver variables until something looks inside, as a finished alias already does.
- **What stays the same:** which programs compile, error messages, solved types, which arrows count as the same, and the generated MLIR, byte for byte.
- **What it is worth:** unknown until step 0. The large wins (4.7 to 1.6 GB, then 5.0 to 2.2 GB on the self-compile) are already taken. The compiler has few such aliases (roughly, of 518: 35 with parameters, 22 that mention an arrow directly, none extensible), so expect little there. Applications with a large `Config msg`, or a `Model` holding a callback, are where it could matter.
- **What it won't fix:** the first look inside a record still makes one variable per field. Pre-mono passes that copy types on purpose (`Fresh`) are untouched.

A and B are independent. Each phase lands alone, or is dropped on its own numbers.

## Terms

- **Finished:** no variable, no extensible record, no arrow. Held as `Vars.Ground id`.
- **Written body:** an alias's body as declared, in its own parameter names (`Can.Holey`).
- **Numbered arrow:** a `Can.TLambda` whose slot is `SolverRoot n`. Unnumbered: `NoArrow`.
- **Scope:** as in `AssignMVarIds`: one annotation, one global's node, one local definition, or one value of a `Cycle`.
- **Annotation path:** `Instantiate.fromSrcType` then `Solve.typeToVar`. It converts an argument afresh at **each place** the body uses it.
- **Foreign path:** `Open.fromCanType`, for imported names. The body uses the **same variables** as the arguments.

The last two differ today, and the difference is visible in error messages. Most of the review's findings come from there.

## Step 0: baselines and counts (go / no-go)

**Done 2026-12-29.** Counted on the self-compile (300 modules) and on Elm OS at `main` (703 modules with its packages, 600,000 lines; `LargeData` from its eco patch, and an entry point without its generated codecs).

`AssignMVarIds`, type nodes that PR 64 still left to build:

- Self-compile: 1.94 million, of which part A saves 43.8%.
- Elm OS: 6.87 million, of which part A saves 69.2%. Most of that is types with both a type variable and an extensible record.

(The first count said 15.0 and 40.5 million, and 93% and 95%. It was wrong: it counted the whole of a type under an alias that PR 64 already shares.)

Solver, share of all variables made (1.86 million; 3.75 million). Each is an upper bound: it doesn't subtract the variables made again when something looks inside.

- B1, finished arguments: 1.8%; 2.98%.
- B2, finished extensions: none counted on either.
- B3, open aliases its conditions accept: 0.05%; 0.85%. Refused by them: 1.6%; 1.5%.
- B4, closed with an arrow: 0.6%; 2.2%. With arguments, which needs B1: 0.3%; 1.0%.
- B5, open with an arrow, accepted: 0.01%; 0.3%. Refused: 1.2%; 0.7%.

**Decision by the rule below: build part A, drop all of part B.** (Confirmed by the trial recorded under part B.)

The counts also showed a gap in the plan for B3 and B5. The type of an imported value has every alias `Filled`, with its arguments substituted, so its written body isn't there to share. Such uses are counted as refused.

The plan was:

- Copy the tree to `/tmp/type-sharing/base` and build it there with its own `ECO_HOME`. It is the "old" arm below. For error text and solved types, the reference is `/tmp/type-interning/base` (before any interning).
- Add temporary counters in a scratch copy, not in the repo:
  - `AssignMVarIds`: type nodes built, and how many of them repeat a type already rewritten in the same scope, split by variable / numbered arrow / unnumbered arrow.
  - Solver: for each alias use that is written out, the variables made, split by reason: finished arguments, extensible, open arguments, arrow. Count separately the uses that B3's conditions refuse.
- Run them on the self-compile and on one large application (Elm OS, if available).
- **Rule:** skip a phase whose share is under 3% of the nodes or variables made on both programs. Record the counts here.

---

## Step 1: repair the alias argument shown in errors

**Done 2026-12-29, with one correction to the text below.** It says an imported name's type is `Joined`. That holds only for constructors, whose types are written ones. The type of an imported *value* was solved in its own module, which gave each place in an alias's body its own type, so it is `Separate`. The same fault was there for imported values too, and the review had missed it.

An interface in normal form no longer shows which of the two a type was. So the constraint carries it: `CForeign` has a `Copies` argument, `Joined` for constructors and kernel intrinsics, `Separate` for values and operators. Under `Separate`, `Open.fromCanType` converts an argument again at each place of a `Holey` body.

Checked: the errors of 905 generated and earlier programs are the same as before any interning. Tests: `GroundTypeTest.elm`, and `AliasArgumentAnnotatedTest.elm` and `AliasArgumentImportedTest.elm` in `test/elm-compile-errors`.

**The fault.** `Open.open` builds the body of a finished alias with arguments over the argument variables, whichever path the type came from. On the annotation path today's reference keeps them apart. With

```elm
type alias Name = String
type alias Pair a = { first : a, second : a }
type alias Model = { p : Pair (List Name), n : Int }

f : Model -> Bool
f m = [ "x" ] == m.p.first && String.length m.p > 0
```

the error used to call `m.p` a `Pair (List Name)` and now says `Pair (List String)` (checked with both compilers). Accepted programs are unaffected, as aliases are transparent.

**The repair.** Let the content say which path it came from.

- `IR/Typed/TypeVars.elm`:

```elm
    | Ground Copies Int

type Copies
    = Separate   -- annotation path: each use of an argument is its own copy
    | Joined     -- foreign path: the body uses the argument variables
```

- `Ground.contentOf` takes the `Copies` and puts it in. `Solve.typeToVar` registers `Separate` for `GroundN`. `Open.fromCanType` gets a `Copies` argument: `Joined` from `Solve.srcTypeToVariable`.
- `Open.open` passes its own `Copies` on to every child. Case `ChildAlias`:
  - `Joined` with a source: `fromCanType Joined` over the argument variables, as now;
  - `Separate`: the body is `ground body`, the row with the arguments already substituted, so every place gets a new variable.
- `Unify`: equal ids still merge and keep the right-hand content, as `unifyAlias` does.
- **Tests:** the module above and the same with `Pair (List Name)` used directly, in `GroundTypeTest.elm` (render the error and compare the text); a foreign function with such a type, which must still say what the reference says.

---

## Part A: `AssignMVarIds`

**Built and kept, 2026-12-29.** It meets its rule: a gain of 3% or more in peak memory, and no build more than 1% slower. Measured on a quiet machine, every compiler built the same way, identical `.mlir` in every run. Medians of three, except Elm OS warm, the mean of two:

| | Before | Part A |
|---|---|---|
| Self-compile, cold, time | 43.1 s | 42.7 s |
| Self-compile, warm, time | 35.0 s | 35.2 s |
| Elm OS, cold, time | 175.9 s | 174.6 s |
| Elm OS, warm, time | 146.9 s | 145.8 s |
| Self-compile, cold, peak | 2.35 GB | 2.24 GB (-5%) |
| Self-compile, warm, peak | 2.11 GB | 1.95 GB (-8%) |
| Elm OS, cold, peak | 9.23 GB | 8.16 GB (-12%) |
| Elm OS, warm, peak | 7.99 GB | 7.09 GB (-11%) |
| Elm OS, warm, objects allocated | 585.0 million | 585.0 million |
| Elm OS, warm, objects promoted | 259.4 million | 246.8 million |

**Part of the peak gain comes from when major collections run**, so another program may gain less. With collections made frequent (`ECO_HEAP_CONFIG`: `major_gc_target_utilization` 0.80, `major_gc_initiating_occupancy` 0.88, `major_gc_garbage_fraction` 0.10) the peak follows what is live, and the warm gain was 1-2% on the self-compile and 4% on Elm OS. In those runs the old compiler was a larger binary (307 MB against 120 MB), which may flatter part A a little; they were not repeated.

As built, it differs from the text below in two ways. The record body of an alias is not looked up, since its alias just was. `assignIdsUnshared` does the same work without sharing, and `tests/Compiler/PreMono/SharedTypeTest.elm` compares the two.

All in `compiler/src/Compiler/PreMono/AssignMVarIds.elm`, plus tests.

### Why it is safe

Rewriting a type depends only on the type, the module, the global's scheme roots, the scope's `env`, and the id supplies. Once a type has been rewritten in a scope:
- every variable in it is in `env` or `rootEnv`, and neither drops an entry within the scope;
- every numbered arrow in it is in `arrowRootEnv`, kept for the whole run.

So rewriting it again gives an equal type and draws no id, **unless it holds an unnumbered arrow**, which draws a fresh `ArrowId` each time (LSS_027). Reuse therefore changes neither the output nor any later number. A type with no variable depends only on the module, so it can be reused across the module's scopes.

### A1. State

```elm
type alias Memo =
    Dict String (List ( Can.Type Name, Can.Type TypeIds.MVarId ))

-- Ctx gains:
    , scopeMemo : Memo
-- GlobalMVarState gains:
    , moduleMemo : Memo
    , memoModule : String      -- the moduleKey moduleMemo belongs to
    , variablesSeen : Int      -- type variables met so far
    , looseArrows : Int        -- arrows given a fresh ArrowId so far
```

- `scopeMemo` lives beside `env`: `Dict.empty` in `rewriteAnnotation`, in `rewriteNodes` and in `withFreshBinding`'s `bindingCtx`. `withFreshBinding` already restores the outer `Ctx`, memo included.
- `moduleMemo` is emptied when `ctx.moduleKey /= memoModule`. Keys sort as `module ++ "." ++ name`, so `Foo` and `Foo.Bar` can interleave and empty it more often. That costs some reuse, never correctness.
- `assignIds` returns both memos empty, as it does `rootEnv`.

### A2. The two counters

They tell, after a rewrite, what the type held, without a second walk:
- `ensureBinder` adds 1 to `variablesSeen`.
- `rewriteCanType`'s `TLambda` case adds 1 to `looseArrows` where it calls `freshArrowId` itself (not through `ensureArrowIdForRoot`).
- A hit in `scopeMemo` adds 1 to `variablesSeen`, because the enclosing type then holds a variable too. A hit in `moduleMemo` or `closedAliases` adds nothing.

### A3. Lookup

```elm
rewriteShared : String -> Can.Type Name -> (Ctx -> ( Can.Type TypeIds.MVarId, Ctx )) -> Ctx -> ( Can.Type TypeIds.MVarId, Ctx )
rewriteShared key tipe rewrite ctx
```

1. Look `key` up in `moduleMemo`, then in `scopeMemo`. In a bucket, take the first entry whose input `== tipe`.
2. Hit: return its output, with the counter rule above.
3. Miss: run `rewrite` and compare the counters before and after:
   - `looseArrows` rose: store nothing;
   - else `variablesSeen` rose: store in `scopeMemo`;
   - else: store in `moduleMemo`.
4. Store at the front of the bucket and keep at most 4 entries.

Keys: alias or named type: its name. Record: its first field name, or `"{}"`. Arrow: `"->"` and its slot number. Tuple: `"(,)"`.

**Cost.** A hit is cheap: types decoded from one `.ecot` are already shared, and `==` compares pointers first in both runtimes. A miss costs up to 4 compares per memo on top of the rewrite. The bad case is a large record whose only difference is a late callback field. The cap bounds it and the gate below measures it.

### A4. Where it is called

- `rewriteCanType`, `TRecord` and `TAlias` with arguments: through `rewriteShared`.
- `rewriteCanType`, `TAlias` without arguments: `rewriteClosedAlias` first, as now. Its "can't be shared" answer (`Just Nothing`) goes to `rewriteShared` instead of straight to `rewrite`.
- `rewriteCanTypeTop`: through `rewriteShared` **only if the outermost node is an arrow, a tuple or a named type with arguments**. Aliases and records are looked up inside `rewriteCanType`, and doing both would store them twice.
- Not for small nodes inside a type: a lookup costs as much as rebuilding them.

### A5. Tests (extend `tests/Compiler/PreMono/SharedAliasTest.elm`)

Elm cannot observe sharing, so test equality and numbering:
- In one scope, two uses of `Paged a`, and of `{ a | x : Int }`, are equal. In two scopes, unrooted `Paged a` gets different variables.
- With solver roots on, two uses of a record whose arrow has slot `SolverRoot 5` are equal; `SolverRoot 5` and `SolverRoot 6` differ; two `NoArrow` differ.
- The same slot number in two modules gives different `ArrowId`s.
- A type nested in another, where the inner one is a hit: the outer one lands in the right memo (looked up again in a second scope).
- More than 4 distinct types under one key still rewrite correctly.
- Over the standard test programs, the output graph and the supplies (`nextId`, `nextArrow`, `nextLam`) equal those of the walk without memo. Give `assignIds` a sibling `assignIdsUnshared`, marked as a test hook.

### A6. Gate

- Self-compile and application MLIR byte-identical to the old arm.
- Keep it if peak memory or CPU of a build with types already checked improves by 3% or more on either program, and neither gets more than 1% slower. Otherwise revert and record the numbers.

---

## Part B: the type checker

**Dropped, 2026-12-29.** The counts of step 0 ruled it out, and a trial confirmed it. B1 and B4 were built in a scratch copy, not in the repo; B0, B2, B3 and B5 were not built. In the trial B1 also took aliases that are already `Filled`. The `.mlir` was identical on the self-compile and Elm OS. On Elm OS:

| | Part A | A + B1 | A + B1 + B4 |
|---|---|---|---|
| Checking only, bytes allocated | 7.55 GB | 7.34 GB | 7.21 GB |
| Checking only, time | 22.6 s | 22.7 s | 22.7 s |
| Cold build, bytes allocated | 96.4 GB | 96.1 GB | 96.0 GB |
| Cold build, time | 174.6 s | 175.4 s | 174.6 s (two runs) |

Checking is about 23 s of a 175 s cold build, and a warm build skips it, so sharing more there can't show. The text below is kept in case a program turns up in which these types weigh more. Before building any of it, read the gap noted under step 0.

Order: B0 the test switch, B1 finished arguments, B2 finished extensions, B3 open aliases (which covers open extensible records), B4 arrows in finished aliases, B5 arrows in open aliases.

B4 needs only step 1, B0 and "Stamping" below. If step 0 says arrows dominate, build it before B1-B3.

### B0. A switch for tests

- `Ground.Table` gains `share : Bool`: `True` in `empty`, `False` in a new `Ground.disabled`. With `False`, every function that would answer `Just id` answers `Nothing`, so the solver writes everything out.
- `IO.unsafePerformIO` gets a sibling that takes the starting table.
- The old oracle in `tests/TestLogic/Type/StampAndIntern.elm` (`expected`, built with `stampArrowRoots`) stops being right once lazy types hold arrows. Replace it: solve each module twice, with `empty` and with `disabled`, and compare
  - node types and annotations, with arrow numbers and variable numbers renamed by first appearance, which also compares which arrows are the same;
  - scheme roots, renamed likewise;
  - errors, as rendered text.
- Run it over the standard programs. It becomes the main check of every phase below.

### B1. Aliases with finished arguments

Today `Pair Int` is shared inside a finished alias but written out when used directly, because only aliases without arguments are tried.

- In `Ground.elm`, split `walk`'s last case (alias with arguments, `Holey` body) into: intern the arguments under the caller's `env`, then

```elm
useById : ModuleName.Canonical -> Name -> List ( Name, Int ) -> Can.Type Name -> Table -> ( Maybe Int, Table )
```

  which looks `( home, name, argument ids )` up in a new field `uses : Dict ( String, String, List Int ) (Maybe Int)`, and on a miss does what the case does today and remembers the answer, `Nothing` included.
- Add `internUse home name args aliasType table`: no arguments: `internAlias`. `Filled` with arguments: `Nothing`, as now. `Holey`: intern the arguments with an empty `env`; if all are finished, `useById`.
- `IO.elm`: `internUseS` beside `internAliasS`. Call it for every alias in `Open.fromCanType` and `Instantiate.fromSrcType`. On `Nothing`, continue as today.
- Opening needs no change: step 1 already builds the body the way each path does.

### B2. Finished extensible records

`Extensible Model` is finished once `Model` is, but `walk` refuses every `TRecord _ (Just _)`, so one such field makes a whole model unfinished.

- `walk`, `TRecord own (Just ext)`: look `ext` up in `env`; if missing, `Nothing`. Follow alias rows to a record row `sub`; if it is not a record, `Nothing`.
- **If `own` and `sub` share a field name, `Nothing`.** Unification lets the outer field win and conversion lets the extension win (`gatherFields`, `termToCanType`), so one merged record can't stand for both.
- Otherwise intern the closed record with both sets of fields.
- `Joined` opening rebuilds the real extension from `sources`. `Separate` opening gives the merged closed record, which unifies and prints the same.

### B3. Open aliases: `Paged msg`, `{ a | x : Int }`

**Idea.** Keep `Vars.Alias home name args real`, but let `real` hold a new content, *the body is not built yet*:

```elm
    | Unbuilt Copies Int (List ( String, Variable ))   -- written body id, the alias's arguments
```

The solver already treats an alias by its arguments alone for ranks (`adjustRankContent`), the occurs check, name collection, and unifying two uses of one alias (`unifyAlias`). When two uses of `Paged msg` meet, their arguments are unified and one body is dropped. That body would now never be built, which is where most of the gain is.

**The table.** `Ground.Table` gains `bodies : Array Body` and `bodyIds : Dict ( String, String ) (Maybe Int)`:

```elm
type alias Body =
    { written : Can.Type Name
    , namesConverted : List Name   -- parameters in the order conversion meets them
    , namesCollected : List Name   -- parameters in the order getVarNames meets them
    , arrows : Int                 -- 0 until B5
    }

internBody : ModuleName.Canonical -> Name -> Can.Type Name -> Table -> ( Maybe Int, Table )
```

It answers `Nothing`, remembered, unless **all** of these hold:
- the written body is a `TRecord` with at least 4 fields, or any `TRecord` with an extension;
- it holds no arrow at any depth, nested alias bodies included (B5 relaxes this);
- every nested alias use with arguments is `Holey`, and each argument is a parameter, `()`, or a named type without arguments. Otherwise the annotation path would have copied the argument at each place.

A record body also means the alias is never `Int`, a bare parameter (`type alias Id a = a`) or another alias.

**Producers.**
- *Annotation path.* `Instantiate.fromSrcType`, alias with `Holey` body, after `internUse` gave `Nothing`: convert the arguments. If `internBody` gives `id` and **every converted argument is `VarN`, `UnitN` or `AppN _ _ []`**, make the last field of `AliasN` a new `Type.UnbuiltN id`. Test the converted types, not the written ones: a written `a` may stand for a function.
- `Solve.typeToVar`, `AliasN`: if the last field is `UnbuiltN id`, register `Unbuilt Separate id argVars` with the argument variables it has just made.
- *Foreign path.* `Open.fromCanType`, same place: if `internBody` gives `id`, `real` is one variable holding `Unbuilt Joined id argVars`. No condition on the arguments: this path shares them already.

For arguments of those three kinds, sharing and copying cannot be told apart: a variable is shared on both paths, and the other two contain no alias name to lose.

**Opening.** In `Open.elm`:

```elm
openBody : Vars.Variable -> Vars.Descriptor -> Vars.Copies -> Int -> List ( Name, Vars.Variable ) -> List Vars.Variable -> IO.State -> ( List Vars.Variable, IO.State )
```

It runs `fromCanType copies desc.rank (Dict.fromList args) written`, then puts the content of the variable that returns into `variable`, keeping rank, mark and copy. The returned variable is always new, because the body is a record. Nested open aliases become `Unbuilt` in turn, so opening costs one written body.

`Type.Type` must call this, and `Open` imports `Type.Type` for `noMark` alone. Define `noMark` in `Type/State/IO.elm`, let `Type.elm` re-export it as `noMark = IO.noMark`, and drop the import from `Open`.

**Readers of `Content`.** Those marked (!) have a wildcard, so the compiler will not flag them:
- `Unify.guardedUnifyS`: as `Ground`: merge with a `FlexVar` or `Error`, otherwise open and start again. Do **not** merge two `Unbuilt` with one id by unifying their arguments: an unused parameter would then have to agree where today it need not. Open them.
- `Unify.gatherFields` (!): open and continue. The `startAgain` cases in `Unify`: add `Unbuilt`.
- `Occurs`, `restoreContent`, `markedVarNamesHelp` (!): the arguments.
- `getVarNamesAvoiding`: the arguments, in `namesCollected` order.
- `adjustRankContent`: the highest rank among the arguments, starting from `outermostRank`, as for `Alias`.
- `makeCopyHelp`: copy the arguments and make `Unbuilt copies id newArgs`. The `Alias` copied them just before, so this finds the same copies.
- `Type.isIntVariable` (!): `False`.
- `Type.contentToErrorType`: `openBody`, convert, then put the `Unbuilt` content back, so rendering leaves no variable the pools don't know.
- `Type.variableToCanTypeMiss`: convert the arguments in `namesConverted` order, then `Ground.instantiate`, and `rememberCanType`.
- The monomorphizer never sees one, as with `Ground`; its wildcards stay.

**`Ground.instantiate : Dict Name (Can.Type Name) -> Can.Type Name -> Table -> Can.Type Name`** builds what converting the opened body builds:
- variable: from the environment. Arrow slot `NoArrow`. Field index 0.
- alias without arguments: if `aliases` has an id, the table's own object, so all uses share it. If not, `Filled` with its body instantiated.
- alias with arguments: arguments instantiated, then the body with those, `Filled`. It does not look in `uses`, which would need interning; the cost is one unshared copy.
- record with extension `ext`: `iteratedDealias` of the environment's type. If a record, `Dict.union` its fields over the own ones and take its extension. If a variable, that name.

**Scheme roots.** `walkTypeForBinders` must reach the variables inside a body that was never opened. Only definitions **without** a written annotation use it. So in `Solve.runWithIds`, before the conversions, open every `Unbuilt` reachable from their variables (`Open.openAll`, with a set of visited roots).
- `runWithIds` takes a new first argument, `annotated : Dict Name x`, the names to leave alone. `Compile.typeCheckTyped` passes `schemeBinderVars`.
- Other callers, all in `compiler/tests`: `TestLogic/TestPipeline.elm`, `Compiler/PackageCompilation.elm`, `Compiler/Type/TypeCheckErrors.elm`, `Compiler/Type/Constrain/Typed/ExpressionTest.elm`, `Compiler/Type/Constrain/KernelParityCheck.elm`, `TestLogic/Type/Constrain/TypedErasedCheckingParity.elm`, `TestLogic/Type/PostSolve/CompileThroughPostSolve.elm`. Those that don't look at scheme roots pass `Dict.empty`, which opens everything.

### Stamping: numbering the arrows of a type that was never opened

Needed by B3 (an argument can become a function: `msg := Int -> Int`), B4 and B5. All in `Type/SolverRoots.elm`. Build it with whichever of them comes first.

**Rule today, which must be kept:** an arrow is numbered by the root of the variable it is matched with. Where that root is an alias of a function type, it is the **alias's** root. Fields that come from a record's extension, and an alias's arguments, are left unnumbered.

- `holder : SolverState -> Int -> ( Int, Maybe Content )`: follow `Vars.Alias` bodies from a root to the first root that is not an alias. It gives that root and its content. This is needed because opening an alias one level leaves `Alias Cfg [] body` with `body` still `Ground`.
- `StampIntern` gains `ranges : Dict Int Int` (holder root to its first arrow number) and `nextArrow : Int`, starting at `Array.length state.cells`, so a new number never equals a root. Nothing indexes by these numbers later: `AssignMVarIds` only keys on them, and `.ecot` writes them as varints.
- When `stampInternWalk` finds no structure (its `_ -> plain` cases for arrow, named type, record and tuple), ask `holder`:
  - `Ground _ id` with arrows: `stampFinished`;
  - `Unbuilt _ id args`: `stampWritten`;
  - otherwise `plain`, as now.
- Both walk the node's **own** type side by side with the table's description, never replacing it: `PostSolve` may have given a kernel reference a differently written type.
  - The holder gets a range the first time: as many numbers as its description has arrows, in the order the walk meets them.
  - The arrow at the very top gets `SolverRoot rootIdx`, the root the node itself is on. Any other arrow gets its place in the range.
  - Where the node's type stops matching, that part is left as it is, and the arrows it skips still use up their places.
- `stampWritten` keeps an environment from parameter to either a solver variable or a (written argument, environment) pair, for nested aliases. At a parameter it calls `stampIntern` with the argument's variable, so an argument that became a function keeps its own root.
- `stampInternMiss`: the shortcut that returns a `Ground` root's interned id applies only if the type holds no arrow.
- `stampAndInternNodes` also takes the annotations with their variables, stamps them after the nodes with the same state, and returns them. It replaces `stampArrowRootsInAnnotation` in `Compile.typeCheckTyped` **and** in `TestPipeline.stampLikeCompile`. Otherwise an annotation and its definition would disagree on arrows. `StampAndIntern.elm` and `StampAndInternTest.elm` follow the new signature.

### B4. Arrows in finished aliases: copy when needed

**Idea.** Let the table hold types with arrows, unnumbered. Each use still has its own solver variable, so its arrows are told apart by that variable. A copy is made only when needed:
- something looks inside: `open` makes a `Fun1` with new variables, one level at a time;
- solving ends: a use that was never opened gets its arrows numbered by "Stamping" above, once per solver root.

Two unopened uses that are unified become one root, so their arrows are the same, as today.

- `Ground.walk`, `TLambda _ a b`: intern `RLambda NoArrow a b`. `Table` gains `arrows : Array Int`, by id: how many arrows the type holds, alias arguments not counted.
- An alias with arguments is still refused if an argument holds an arrow. An extension that holds an arrow is refused too, because its arrows are unnumbered today.
- `Child` gains `ChildLambda Int Int`; `Open.open` turns it into `Fun1`.
- `groundToErrorType`: an arrow becomes `ET.Lambda`, merged with a function result as `termToErrorType` does.
- `variableToCanTypeMiss`: unchanged. It returns the table's object, with unnumbered arrows.
- `GroundTypeTest`'s "refuses an arrow" and "refuses an arrow inside a nested alias" now expect the opposite.

**Why instantiation agrees.** An arrow with no variable in it has rank `outermostRank` today, so instantiating a `let` never copies it. A `Ground` variable has the same rank and is not copied either.

### B5. Arrows in open aliases: `Config msg`

- `internBody` accepts a body with arrows only if **every arrow in it mentions every parameter** of the alias. Test this after replacing the parameters of nested aliases by what they are given: in `{ h : Handler msg }` with `type alias Handler m = m -> Int`, the arrow mentions `msg`. An arrow inside a nested alias without arguments refuses the body.
- Set `Body.arrows`. `openBody` and `stampWritten` need no change.
- **Why the condition:** instantiation copies a variable only if its type is generalized. In `{ label : Int -> String, onClick : Int -> msg }`, `label`'s arrow is shared by all instances today and `onClick`'s is not. An `Unbuilt` is copied whole, so it would separate the `label` arrows too.
- So a `Config msg` with only `... -> msg` callbacks qualifies. One with a formatter such as `Int -> String` is written out as today.

### B6. Tests

Beside the two-way comparison of B0, in `tests/Compiler/Type/GroundTypeTest.elm` and a new `UnbuiltTypeTest.elm`:
- Each new content against each kind of content, both ways round, accepted and rejected.
- `Pair Int` used directly; an unused parameter unified at two types through different aliases.
- `Extensible Model` as a field; a field in both record and extension; an extension of an extension.
- `Paged msg` in a generalized `let` used at two types; with `msg` a function; with a rigid `msg`; `Paged (List Name)` and `Paged Handler` (`Handler = Int -> Int`), which must be written out on the annotation path.
- `Outer (Int -> Int)` where `Outer a = { p : Paged a }`.
- Arrow identity (B4), where `type alias Cfg = { f : Int -> Int, n : Int }`:
  - `g a b = if a.n > 0 then [ b, a ] else []`: `a`, `b` and the list entry agree on `f`'s arrow, though only `a` was looked into;
  - an alias that is itself a function; a kernel reference used at such an alias.
- Inferred definitions whose type holds `Paged a`: the same scheme roots.
- Several mistakes on one large open record: the same errors, text and count.
- Solver variables made by 100 functions passing on a 100-field `Paged msg`, and a 100-field callback record: under 5,000 each.

### B7. Gates, after each of B1-B5

- `elm-tests` once. `full`, `bootstrap`, `full-jvm` and `benchmarks/incremental-cache-check.sh` after B2, B3 and the last phase built.
- Error text identical to `/tmp/type-interning/base` over `test/elm-compile-errors` (`/tmp/type-interning/errcmp.py`) **and** over the new cases above. The existing programs did not catch the step 1 fault.
- Self-compile `.mlir` byte-identical.
- Synthetic tests (200 fields, 3,000 functions), one each for `Page msg`, `Extensible`, a closed record with a callback, and `Config msg`: peak no more than 1.5 times that of the finished record.
- Self-compile on an idle machine, three cold runs: no more than 1% slower, peak no higher.
- **Stop rule:** a phase that misses its synthetic target, or slows the self-compile by more than 1%, is profiled once, then dropped.

## Order

1. Step 1 (repair), landed on its own.
2. Step 0 (counts).
3. Part A.
4. B0, B1, B2.
5. B3 with Stamping.
6. B4.
7. B5.
8. Docs.

## Docs and invariants

- `design_docs/invariants.csv`: TYPE_008 (the `Copies` mark; from B4, arrows allowed and held unnumbered). New TYPE_009 for `Unbuilt`. LSS_027 and LSS_031 (reuse in `AssignMVarIds`; numbers past the store's end).
- `design_docs/theory/compiler/front-end.md`; module docstrings of `Ground`, `Open`, `SolverRoots`, `AssignMVarIds`.
- No cache format changes: `.eci` is in normal form already, and `.ecot` changes only in arrow numbers.

## What the review changed

- **Step 1 is new.** The first draft would have spread the fault to direct uses and open aliases.
- **B3's condition on arguments** tested the written type. It now tests the converted one, and refuses anything where a copy could be told from a shared variable.
- **Arrow numbering** missed aliases opened by only one level, functions behind an alias, and kernel references. It now follows aliases to the holder and walks the node's own type.
- **B2** refuses a field present in both record and extension.
- **An import cycle** between `Type` and `Open` is avoided by moving `noMark`.
- **Part A** looked large types up twice and claimed misses were free.
- **Tests:** the existing stamping oracle would have become wrong, so B0 replaces it. Callers and wildcard readers are now listed.
- **Tried and not broken:** Part A changes no numbering; one rank per `Unbuilt` is enough, also with parameters at different ranks; B5's condition is sufficient; new arrow numbers can't collide with roots.
- The corrections themselves have not had a second review.

## Open question

- None. Step 0 measured Elm OS, the program PR 64 was measured on.
