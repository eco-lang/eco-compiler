# X13: a keyed fact database for the global phase, with early cutoff and stable names

**Status:** prototype, 2026-12-20. Code: `experiments/x13-factdb/`. Run with
`python3 experiments/x13-factdb/run_x13.py` (about 3.5 min; 17 naming configurations × 11 edits).
Output databases go to `/tmp/x13-factdb/`.

**Origin:** the "Cinch" metaprogramming design (Ian Duncan, 2026-12-07). It treats compiler
facts as tables with three rules:
1. keyed cells only grow, through a declared merge;
2. aggregates and negation wait until their inputs settle;
3. every table is materialized in canonical sorted order.

The questions here:
- Does that discipline, without a Datalog engine, give the global phase a checkable contract and
  early cutoff?
- Which of the compiler's minted identities need stable names for the cutoff to work (§5)?

## 1. What was built

**A fact database in SQLite** (`factdb.py`). Each derived table is a map `key → value` whose
values sit in a *declared lattice*:
- `BoolOr`;
- `MaxCap k`, which is cap-hoisting's `Budget n | Top`;
- `Const`, which turns a second, different write into a conflict.

The engine checks the rules instead of trusting them:

| Rule | Check |
|---|---|
| R1 grow-only, declared merge | The join laws (commutative, associative, idempotent, bottom is a unit) are checked exhaustively over each lattice's sample domain when a table is declared. Every write asserts `merge(new, old) == new`. |
| R2 strata | Each rule declares what it reads: `pos`, `neg` or `agg`. A `neg`/`agg` read of a table that is still written in the same or a later stratum is rejected when the rule is registered. |
| R3 canonical output | Tables are read back `ORDER BY key` and hashed over the sorted rows. `determinism_demo` re-solves with shuffled seeds and worklist order and compares the hashes. |
| R4 locality (§5) | A minted name must change only if its owner's input changed. `compare` diffs the `names` table between two builds and counts names that moved while their owner's source did not. |

**Facts.** The input is a source-level model of the compiler's own program (`elmfacts.py`):
- 341 modules, 9,411 top-level definitions, 42,455 reference edges;
- extracted from `compiler/src*`, with references resolved through imports (including Elm's
  implicit ones), aliases and exposing lists.

It works at **definition granularity**, and its edges are a syntactic superset (a local that
shadows a top-level name counts as a reference). The model has no types, so:
- **Generic** means the annotation has a type variable.
- **A generic definition gets one instance per requesting module** (requester ownership, 02;
  a nested request inherits its root requester). Real spec keys carry type arguments and
  lambda sets, so the model has fewer instances than the compiler.

| Stratum | Table | Lattice | Models |
|---|---|---|---|
| 0 | `module`, `def`, `ref`, `ext`, `imports` | base | the typed graph (cacheable per module) |
| 1 | `reach` | BoolOr, forward from `main` | Prune / back-end reach |
| 1 | `allocates` | BoolOr, backward over calls | the inverse of gc-leaf |
| 1 | `budget` | MaxCap 12, `+1` per call | cap-hoisting budgets; recursion climbs to Top |
| 2 | `gc_leaf` | `reach ∧ ¬allocates` (negation) | gc-leaf |
| 2 | `callers` | `COUNT` over reached callers (aggregate) | use counts |
| 3 | `inline_once` | `callers = 1 ∧ budget ≠ Top ∧ small` | the single-caller inline decision |
| 4 | `names`, `sym` | Const | the five minted identities of §5, each named by a counter or a stable key |
| 4 | `slice`, `slice_hash` | sorted rows | each owner module's codegen input |

**A slice** is everything a unit's later work reads:
- for each instance it owns: symbol, body hash, gc-leaf, budget, inline-once, its lambda names,
  its tail-function names, and its type ids if it uses `Debug.*` or `==`/`/=`;
- for each call: the callee instance's symbol, gc-leaf bit and covered bit (`budget ≠ Top`).
  If the callee is inlined, its body hash and the names of the lambdas in the inlined copy;
- for each external call: the external atom.

**Units:** the 311 owner modules plus a `<type-table>` unit, 312 in all. Foreign facts are
*projected*: a caller sees whether a callee's budget is covered, not its number (10 §2).

**Early cutoff:** a unit's post-type-check work re-runs if and only if its `slice_hash` changed.
Strata 1-4 are re-solved in full every build (the thin-link position, 10 §1): about 1 s here, in
Python.

## 2. Early cutoff results

Eleven edits to the real compiler source, each compared against the baseline build:

| Edit | Front end | Today | Fact rows changed | Dirty, counters | Dirty, stable |
|---|---|---|---|---|---|
| e1 comment in `Compiler.Core.Name` | 1 | 312 | 0 | 0 | **0** |
| e2 string literal in `Terminal.Main.outro` | 1 | 312 | 0 | 1 | **1** |
| e3 new exposed `Name.isQualified`, one call site | 147 | 312 | 8 | 252 | **2** |
| e4 `Debug.log` in gc-leaf `Types.ecoValue` (155 callers) | 1 | 312 | 14 | 17 | **14** |
| e5 `Doc.fromChars` gets a 2-deep helper (budget 2 → 3) | 1 | 312 | 43 | 287 | **7** |
| e6 second caller for inline-once `Name.splitDots` | 1 | 312 | 5 | 157 | **3** |
| e7 annotation only, `Name.toChars : String -> …` | 147 | 312 | 0 | 0 | **0** |
| e8 rename a parameter in `Mono.typeOf` | 1 | 312 | 0 | 1 | **1** |
| e9 a lambda in `Name.hasDot` | 1 | 312 | 0 | 214 | **2** |
| e10 `Type.ErrorType` becomes a requester of generic `Prelude.last` | 1 | 312 | 1 | 187 | **1** |
| e11 new type `Verbosity`, compared with `==` in `main` | 1 | 312 | 7 | 293 | **2** |

The columns:
- **Front end:** modules Elm recompiles (changed source, or an import whose interface changed).
- **Today:** every unit's post-type-check work re-runs, because mono, GlobalOpt and codegen are
  whole-program.
- **Counters:** every identity is minted from a whole-run counter.
- **Stable:** every identity is named by a stable key.

The contract checks reject two things by construction:
- **R1** rejects today's `enrichAnno` as a merge: `merge(Top, Partial) = Top` but
  `merge(Partial, Top) = Partial`. This is the order hazard 10 §3.3 flags as unverified. The law
  check finds it mechanically.
- **R2** rejects a stratum-1 rule that negates `allocates`.

**Reading the results:**
1. **Cutoff happens at every layer.**
   - e7 recompiles 147 importers in the front end, because the interface text changed, and
     dirties 0 post-type-check units.
   - e1 and e7 change no fact row at all. A keyed diff makes that a measurable `0`.
2. **Projection bounds ripples (e5).** The budget change moved 35 `budget` rows. It stopped where
   callers were already Top, and only 7 units saw a difference.
3. **A real fact change still propagates, and should (e4).** `ecoValue` stops being gc-leaf. The
   change climbs to the 6 callers that were gc-leaf through it and dirties the 14 modules that
   call any of them.
4. **Requester ownership keeps new instances local (e10).** The new `Prelude.last` instance
   belongs to `Type.ErrorType`, the only dirty unit. `Prelude` is untouched.
5. **Inlining puts the callee in the caller's slice (e2, e6, e9).** The caller sees the callee's
   body and its copied lambdas. That coupling is explicit and countable.

## 3. What this suggests for Eco (facts)

- **The format needs no engine.** Have each global pass write its result as sorted, keyed rows
  with a declared merge, e.g. an env-gated `ECO_FACTS=dir`. That gives:
  - the validate twin (10 §2) as a table diff;
  - G6 (incremental = cold) checked per fact instead of on MLIR bytes;
  - "why is f not gc-leaf / not inlined" answered with a query.
- **Merge declarations as tests.** Every lattice in LSS, borrow, AbiCloning's member meets, and
  the reach/cap/gc-free solves could carry a sample domain and pass the law check in a unit test.
  `enrichAnno` would have failed it.
- **Strata as the thin-link schedule.** TL1 → TL2a → sret → psplit → TL3 (10 §4.5) is a
  stratification. Writing each link's reads as `pos`/`neg`/`agg` makes ordering errors
  registration errors.

## 4. Limits

- Nothing here runs monomorphization or LSS. Instances are per (generic definition, requesting
  module), and the inlining, budget and allocation rules are models.
- Type-id use is approximated: a definition that uses `Debug.*`, `==` or `/=` is taken to embed
  ids for the types its annotation names.
- The cost numbers (about 1 s per solve, about 25 MB per database) are for Python and SQLite on
  this model, not for a compiler implementation.

## 5. Where stable names are needed

### 5.1 The model: five minted identities, each with two schemes

Stratum 4 mints five kinds of identity, each in one of two ways (`globalphase.py`, `r_output`):

| Kind | Real counterpart | Counter scheme (today) | Stable scheme |
|---|---|---|---|
| `spec` (10,544) | SpecId | `M_f_$_<id>`, LIFO worklist from `main` | `M_f`, or `M_f@Requester` for a generic instance |
| `lambda` (6,456) | LambdaId | `_lambda_<uid>`, one counter in worklist order | (instance, ordinal) |
| `copy` (502) | InlineSimplify's re-minted closures | the same counter, continued | (instance, CopyOf callee, ordinal) |
| `tail` (79) | `_tail_<name>_<nextOpId>` | op counter over emission order | (instance, name, ordinal) |
| `typeid` (1,090) | type ids | first use in emission order | the type's (module, name) |

Emission order is SpecId order when specs are counter-named, and sorted stable names otherwise.

**The first ablation leaves one kind on its counter and makes the rest stable.** Each cell gives
the units dirtied and, in brackets, the names of that kind that moved although their owner's
source did not:

| Edit | spec | lambda | copy | tail | typeid |
|---|---|---|---|---|---|
| e3 new function | 252 (8,396) | 2 | 2 | 30 (72) | 2 |
| e4 gc-leaf flip | 14 | 14 | 14 | 36 (65) | 14 |
| e5 deeper helper | 287 (10,392) | 7 | 7 | 8 (2) | 7 |
| e6 inline flip | 154 (5,754) | 3 | 3 | 30 (72) | 3 |
| e9 new lambda | 2 | 221 (5,427) | 122 (502) | 30 (72) | 2 |
| e10 new requester | 187 (6,613) | 1 | 1 | 3 (2) | 1 |
| e11 new type | 293 (10,486) | 2 | 2 | 3 (1) | 8 (34) |
| **sum over 11 edits** | **1,191** | **252** | **153** | **142** | **39** |

Rows for e1, e2, e7 and e8 are left out: each is 0 or 1 in every column. With every kind stable,
the sum is **33**.

**The converse ablation makes one kind stable and leaves the rest on counters.** Sums over the 11
edits:

| Nothing stable | spec only | lambda only | copy only | tail only | typeid only | all stable |
|---|---|---|---|---|---|---|
| 1,409 | **342** | 1,325 | 1,386 | 1,403 | 1,409 | **33** |

**What the two tables say:**
1. **SpecIds first, and the rest are worthless without them.** Every other counter runs in
   emission order, and emission order is SpecId order. Fixing lambdas, tails or type ids alone
   leaves 94-100 % of the churn. Fixing SpecIds alone removes 76 %.
2. **Then every remaining counter still matters, each for its own kind of edit:**
   - **LambdaIds** (and InlineSimplify's copies, which share the counter): any edit that adds a
     lambda renumbers every lambda after it (e9: 221 units).
   - **Tail op ids:** *any* change to the amount of code ahead in emission order shifts every
     later `_tail_` name (e3, e4, e6: 30-36 units). Body edits that keep the size the same
     (e2, e8) are spared only by luck.
   - **Type ids:** only edits that use a type earlier in emission order than before (e11). The
     cost is small here because few compiler functions compare custom types. Programs that use
     `==` on records and unions more would see more, and the type table changes every time.
3. **Determinism is necessary but not sufficient.** With SpecIds stable, the other counters
   follow a canonical emission order, and every names table passes R3 (identical across shuffled
   derivation orders). Yet the converse table shows them dirtying 30-225 units per edit. A
   counter over a canonical order is reproducible but not *local*. R4, the names diff against the
   previous build, catches it. R3 does not.

### 5.2 The real compiler: every counter-minted identity

From a read-only audit of `compiler/src` (2026-12-20). Paths are relative to `compiler/src/Compiler/`.

**Class A: reaches symbol names, globals or emitted attribute values. Needs a stable or
owner-local name.**

| Identity | Minted at | Emitted as | Stable alternative |
|---|---|---|---|
| SpecId | `IR/Mono/Registry.elm:139-150` (`nextId`, LIFO worklist). Also extended by `MonoOpt/CafHoist.elm:760-791` and `MonoOpt/GlobalOptimize.elm:614-628`. | `<Mod>_<name>_$_<id>` (`GenerateMlir/Functions.elm:642-649`); `hoist_N_$_<sid>`; `<name>_caf` | Name from `SpecKey` (`IR/Mono.elm:3285`), once the key is counter-free (03 §5): see the chains below |
| LambdaId | `Monomorphize/Solver/Translate.elm:1560` (`lambdaCounter`). Continued through `nextLambdaIndex` (`IR/Mono.elm:3371`) by GlobalOptimize, EraseWrappers and InlineSimplify (`MonoOpt/InlineSimplify.elm:2891-2924` re-mints every closure in a copy). | `<home>_lambda_<uid>` (`GenerateMlir/Expr.elm:1309-1313`) | (owning spec, origin, ordinal): 03 §2.2 / §5 |
| `_tail_<name>_<opId>` | `GenerateMlir/Expr.elm:5700-5701`, `Context.nextOpId`, whole codegen | the func symbol, its `$cap` variant and `_fast_evaluator` | (enclosing spec, name, ordinal). The `<name>` can carry `mono_inline_N` (`MonoOpt/InlineSimplify.elm:2881`, whole pass) or `_piN` (`PreMono/InlineSimplify.elm:1848`), which must become per-spec too. |
| Type ids | `GenerateMlir/Context.elm:723-736`, `nextTypeId`, first use | `eco.type_table`, `eco.dbg` `arg_type_ids`, `eco.value.eq` `type_id` (`GenerateMlir/Intrinsics.elm:755`), port preamble | Already keyed by the MonoType layout key: per-unit tables merged at link, or content ids (03 §4) |
| AbiCloning kind ids | `MonoOpt/AbiCloning.elm:3097-3110`, whole pass | the `_closure_kind` attribute on `eco.papCreate`: unit content, not a symbol | Derive from the stable member key. **Open:** whether kinds must be distinct across units. |

**Class B: unit-local MLIR text only. Needs a per-owner reset at most.**
- **Names:** `mono_cse_N` (`MonoOpt/Cse.elm:476`), `$ka<N>` (`Monomorphize/Solver/Translate.elm:3168`),
  `_kvN` and `_etaN`, `mono_inline_N` as parameters or captures, SSA `%N`.
- **They don't reach bytecode** (X1). A cache keyed on bytecode can ignore them. One keyed on
  text MLIR needs their counters reset per spec, and several today run whole-pass.

**Class C: in memory only, but chained into class A.**
- **The chain:** SrcLambdaId (`PreMono/AssignMVarIds.elm`, one supply over the merged graph)
  goes into member keys `l|<raw>|…`. Those become LSS member ids (`Monomorphize/Solver/Engine.elm:2525`,
  seeded from `nextLam`), which go into `SpecKey`.
- **A loop:** a SpecId can itself enter a member key (`QualSpecId`, `Monomorphize/Solver/Engine.elm:537-539`),
  so SpecId → member → SpecKey.
- **When they need work:** none of these is emitted. They need stabilizing only when SpecIds
  are replaced by key-derived names, but then they are a prerequisite (03 §5, X7b's P2).

### 5.3 Recommended order

1. **SpecId → key-derived or owner-local names.**
   - **Prerequisite:** make `SpecKey` counter-free. That means structured SrcLambdaIds (03 §5)
     and dropping `QualSpecId`'s SpecId.
   - **Also covers** `hoist_N` and `_caf`.
   - **Model:** −76 % of churn on its own.
2. **LambdaId and InlineSimplify copies → (spec, origin, ordinal).** Thread one per-spec
   ordinal instead of `nextLambdaIndex`.
3. **`_tail_` → (spec, name, ordinal),** with per-spec `mono_inline_N` and `_piN`. Cheap, and
   it removes the size-sensitivity.
4. **Type ids → per-unit tables or content ids.** This also needs the `eco.value.eq` path, not
   only debug.
5. **AbiCloning kind ids:** settle the cross-unit uniqueness question first.

**Gate (R4).** Add a debug dump of every minted name as `(kind, entity key, owner, name)` rows.
Build before and after each edit of the X1/X12 edit set, and fail if any name changed while its
owner's input did not. That is `compare`'s `moved` column applied to the real compiler. It
catches what a reproducibility check (G6, or R3 here) cannot: counters that are deterministic
but not local.
