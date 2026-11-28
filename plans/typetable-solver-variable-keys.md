---
status: abandoned
updated: 2026-11-28
---

# TypeTable: find a type's id by its solver variable before hashing it

## 1. Goal

`IR/Typed/TypeTable.elm` writes each distinct type of a typed artifact (`.ecot`) once and lets the body refer to it
by id. To give a type its id, `intern` looks the whole type up in a `Data.HashMap (Can.Type Name) Int`: a `hashT`
walk of the type (with `hashName` per name) and, on a hit, a `==` walk against the stored type. Most filings are
hits (each expression's type, few distinct types), so most of that work finds a type already filed.

Every expression's `Meta` also carries `tvar`, the root solver variable its type was solved from
(`SolverRoots.normalizeNodeVars`, `Compile.elm` ~335). If expressions with one root variable always have equal
types, the first filing of a variable can record its id under the variable and every later filing with that
variable gets the id from an `Int` lookup, with no walk.

This plan adds that memo in front of the structural lookup. It does not replace the structural lookup: it is
still needed for the first filing of each variable, for `Meta`s without a variable and for graphs read back from
cache. It changes no `.ecot` byte (§3.2).

It competes with `plans/hashed-self-hashing-constructors.md` Phase 5 (the typed graph's types as `Hashed`, TypeTable
on `Kv`): both aim at TypeTable's walks, and this one migrates nothing. Its step 0 and that plan's 5.0 are one
counted run.

## 0. Outcome (2026-11-28)

- **Step 0** (one cold self-compile of the current compiler): 372,447 filings, 359,539 with a variable, 174,302
  repeats (46.8 %), **5,193 repeats whose type differs** from the variable's first type, 41.4 M nodes walked by
  `hashT`. The differences come from the solver's output itself, not only from `PostSolve` and LocalOpt: one variable
  typed `String` at one node and as the alias `Name` (of `String`) at another, and arrow types whose inner arrows
  carry different stamped roots. Step 1 cannot make the invariant true, so §3.1 is dropped: **a variable hit is
  verified with `==` against the variable's first type, and a mismatch takes the structural path** (§3.2's memo,
  `internMeta` in `TypeTable.elm`). The ids are exactly `intern`'s by construction, and step 2's debug check is not
  needed.
- **Done:** `TypeTable.internMeta` (`byVar : Dict Int ( Can.Type Name, Int )`), the 19 expression sites in
  `IR/Typed/Optimized.elm`; three `TypeTableTest` tests (a fuzz test that `internMeta` gives `intern`'s ids with
  variables that agree and disagree; a repeat; a disagreeing variable, the negative control). elm-tests 22,190 / 0;
  fixed point; `.ecot`/`.eci` byte-identical to the current compiler's.
- **Measured** (fe-opt-loop `ttvar`, side by side with the rewritten hashed Phase 5): **69.46 s vs 69.44 s, flat**;
  RSS -1.5 %; TypeTable hashing 2,054 -> 1,586 samples (-0.47 s CPU), below the wall's noise. A hit still walks the
  type once, in `==`. **Reverted (user, 2026-11-28):** it is only a cache in front of `intern`, which still needs
  `Data.HashMap` and `hashT` for about 55 % of filings, and it was flat. The tree is saved in
  `local-dev/typetable-var-keys/compiler-typetable-var-keys.tgz`.

## 2. Facts (checked 2026-11-28)

- **TypeTable's only user** is the typed-graph encoder (`IR/Typed/Optimized.elm`: `globalGraphEncoder`, the
  local-graph encoder; `nodeEncoderD`, `annotationEncoderD`, `typedNameEncoderD`, `typedLocatedNameEncoderD` call
  `TypeTable.intern`).
- **`tvar` is a root.** `Compile.elm` passes `rootedNodeVars` (each variable replaced by its root,
  `SolverSnapshot.resolveVariable`) to `TCanBuild.fromCanonical` and `optimizeTyped`; `TypedCanonical.toTypedExpr`
  pairs `exprTypes[id]` with `exprVars[id]`. Annotation variables are rooted too (`normalizeAnnotationVars`).
- **`tvar` is per module.** It is a point of the home module's solver store (`Optimized.elm` ~161) and is not
  encoded: a decoded `Meta` has `tvar = Nothing` (`Optimized.elm` ~731). A memo is valid within one module's
  encoding only, and a graph assembled from decoded modules (`globalGraphEncoder` over cached modules) has no
  variables.
- **The invariant is not guaranteed today.** Expressions with one root variable get their type from the same
  solved variable, and `stampArrowRoots` depends only on the type and that variable. But:
  - `PostSolve` overwrites single nodes' types by expression id (`arraySetJust`, 13 call sites, e.g. ~800, ~870:
    kernel argument and branch types) without changing their variable; another node with the same variable keeps
    the solver's type.
  - `LocalOpt/Typed` builds `Meta`s with a variable next to a type it derived (40 `tvar = tv` / `tvar = tvar`
    sites; for example `peelFunctionType` results, case result types, `&&`/`||` rewrites in `Expression.elm`).
- **Today's cost.** TypeTable was 2.56 % of a self-compile's samples after can-type-interning 1.4 (memory
  `can-type-interning-impl`). The 2026-11-27 perf profile of the current compiler has `hashT` 405 and `hashName`
  156 samples at 999 Hz (about 0.56 s), plus the share of `Eco.Hash.string` (`stringWithSeed`, 1,381) that
  `hashName` drives and the `==` of hits (in `eqHelp`, not attributed).

## 3. Design

### 3.1 The invariant

**Within one module's encoding, every `Meta` filed with `tvar = Just v` has a `tipe` equal under `==` to every
other `Meta` filed with `Just v`.** Step 1 makes it true by construction, and the memo relies on it. A violation
gives a wrong id and so a wrong type in an `.ecot` file, a miscompile of every importer, so it is checked as well
as constructed (§4 step 2, step 4).

### 3.2 The memo

`Builder` gains `byVar : Dict Int Int` (root variable index to id; an `Array` indexed by variable if the counts
show the store is dense and small). A new `internMeta : Maybe Vars.Variable -> Can.Type Name -> Builder ->
( Int, Builder )`:

- `Just v`, `v` in `byVar`: return its id; the builder is unchanged.
- `Just v`, not in `byVar`: `intern` the type structurally as today, then record `v -> id`.
- `Nothing`: `intern` as today.

A variable's first filing takes the structural path, so the id it records is the one the structural lookup would
give every later filing with an equal type. Ids, rows and their order are therefore exactly today's, and so are the
`.ecot` bytes: the memo only skips lookups whose answer it already knows. `intern` itself and `hashT` stay.

## 4. Steps

0. **Count (no behaviour change; shared with hashed-self-hashing-constructors 5.0).** Behind `Compile.elm`'s
   `census` switch, have the encoder report per module and in total: filings; filings with a variable; distinct
   root variables filed; distinct types filed; filings that would be variable hits; nodes `hashT` visits; and
   **mismatches**: a variable filed with two types that differ under `==`, with the expression ids and which
   producer set each type (`PostSolve` id, `LocalOpt` site). Run it on a cold self-compile and on the E2E corpus.
   Record in `benchmarks/fe-opt-loop.md`.
   - **Gate:** go on if variable hits are a large share of filings (say 50 % or more) and every mismatch is
     explained by a site step 1 can fix. Otherwise stop and record why.
1. **Make the invariant true.** At every site step 0 or the audit finds that sets a type other than the solver's
   type for the node's variable, set `tvar = Nothing` for the encoder, or give the node the variable its new type
   was solved from:
   - `PostSolve`'s `arraySetJust` sites: when PostSolve replaces a node's type, it also clears that node's
     entry in the node-variable array that reaches `fromCanonical` (or it records the ids it changed, and
     `Compile.elm` clears them).
   - `LocalOpt/Typed`'s 40 sites that pass a variable with a derived type: audit each, and clear the variable
     wherever `tipe` is not exactly the type solved for it.
   - Before clearing, check what else reads `tvar` (`grep -rn "\.tvar" compiler/src`): if a later pass needs the
     variable of such a node, add a separate field for the encoder's key instead of clearing `tvar`.
2. **The memo** (§3.2): `internMeta` in `TypeTable.elm`; `nodeEncoderD`, `annotationEncoderD` (with the annotation's
   rooted variable) and the typed-name encoders call it. In elm-tests and in any build with checks on, a variable
   hit also compares the type with the type first filed under that variable and crashes on a mismatch, naming the
   variable.
3. **Tests.**
   - `TypeTableTest`: a variable hit returns the structural id; `Nothing` takes the structural path; two different
     variables with equal types get one id; the debug check fires on a planted mismatch (the negative control).
   - `.ecot` byte identity with the current compiler: `diff -r` of two cold `eco-stuff` trees excluding `d.dat`,
     and the package `typed-artifacts.dat` files compared with `cmp`.
   - elm-tests; the self-compile output is a fixed point.
4. **Measure** with three interleaved cold self-compiles, same session, against the current compiler (fe-opt-loop
   protocol); keep the step-0 census numbers next to it. Keep if at least flat: it only removes work.

## 5. What it does not do

- `hashT`, `Data.HashMap` and TypeTable's hashing-rule exception stay, for first filings, `Nothing` variables and
  decoded graphs. Removing them is hashed-self-hashing-constructors Phase 5.
- Graphs encoded from decoded modules (`globalGraphEncoder` over cached modules) gain nothing: they have no
  variables.
- No change to the solver, `Can.Type`, the `.ecot` format or the decoder.

## 6. Risks

- **A missed site** that pairs a variable with a different type gives a wrong id: a silently wrong type in an
  `.ecot` file. Step 0's mismatch count, step 1's audit, step 2's debug check and step 3's byte identity guard
  against it; the byte identity check is the strongest, since any wrong id changes the bytes.
- **Few variable hits.** If most filings are of types with distinct variables (every literal has its own), the memo
  saves little; step 0 decides before any change.
- **The memo's own cost** (a `Dict Int` lookup per filing) must be below the walk it skips; it is, for any type
  bigger than a leaf, but a table of mostly `Int`/`String` leaves could be flat.
