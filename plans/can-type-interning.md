---
status: partial
updated: 2026-11-27
remaining: "Phases 0-1 done (1.1 replaced by 1.1b, 1.3 skipped); Phase 2 implemented, measured (+2.0 % wall) and rolled back in favour of plans/hashed-self-hashing-constructors.md; Phase 3 depends on Phase 2 and is deferred with it; full gate for Phase 1 owed"
---

# `Can.Type` and TypeTable: cut the walks, then carry a hash per node

Outline plan, 2026-11-27; reviewed adversarially and lowered the same day (§0). The file name is kept from the
outline ("Interning `Can.Type`"), but the review found that a run-wide `Can.Type` interner is not allowed and not
needed; what remains is cheaper and comes first.

It follows `plans/kv-stores-and-interning.md`, where TypeTable on `Kv` lost 5-10 s in every rule-compliant form
(step 5.3) and TypeTable's `hashT` was kept as an accepted exception to hashing rule 1.

## 0. Adversarial review (2026-11-27)

Three read-only surveys checked the outline against the code. Findings, and what each changed:

| # | Finding | Verdict | Change to the plan |
|---|---|---|---|
| R1 | A run-wide table has no home. Each module is type-checked on its own forked thread with a fresh `IO.State` (`Compile.elm:266/323`, `Build.elm` fork `:279`, `IO.elm:86-99`). An off-heap kernel table is forbidden (CellStore removal, Oct 4: no mutable kernel stores, no state monads for perf; HEAP_047/KERN_007 retired). | **Outline wrong** | No run-wide interner. Any table is a per-module immutable value passed explicitly. |
| R2 | TypeTable is per module anyway: one `.ecot` per freshly compiled module, run from `writeTypedObjectsIfNeeded` (`Build.elm:2141`). Cached modules are only decoded, and the decoder already shares every type within a file (`TypeTable.elm:584-615`). | Confirms the scope | The work is per module, on the encode side. |
| R3 | A freshly compiled module walks its types **three** times, not two: the pre-pass (`prePassLocal`), `computeVarSupers` (`Optimized.elm:2245`, from `withComputedVarSupers`, `LocalOpt/Typed/Module.elm:164,219`, every typed optimize, even OneShot), and the ~53 `TypeTable.ref` sites. `computeVarSupers` builds a whole `TypeTable` only to collect strings. | **Missed by the outline** | Phase 1.1 removes the third walk without interning anything. |
| R4 | Each lookup hashes the whole subtree (`hashT` is a sequential fold, not compositional) and then deep-compares it with `==`. On a miss, `intern` rehashes every child's subtree again (`internChildren` calls `intern`), so a new type costs O(size × depth). | Confirms the cost | Phase 0 measures the split; 1.3 targets the miss path only if it matters. |
| R5 | The type checker shares equal types within a module (`canMemo`, `Type.elm:728`), but `SolverRoots.stampArrowRoots` (`Compile.elm:383-394`) rebuilds every node type with no memo, and PostSolve's `applySubst` copies too. So `==` on a hit seldom gets the runtime's same-object shortcut. | New fact | Restoring sharing is noted as an option (§6), not lowered: it needs the root index that stamping no longer has. |
| R6 | "Intern at the sources" means threading a table through the canonicaliser, checker, PostSolve, stamping and LocalOpt (all pure, ~630 constructor uses in 41 files). | **Too large for the gain** | Replaced by a per-node hash carried in the type (Phase 2): no table, no threading. |
| R7 | The `MVarId` consumers (`aliasMemo`, `groundLoads`, LSS member keys) live in monomorphization, a single-threaded whole-program phase with its own interner precedent (`Mono/Intern.elm`). They are a different problem from TypeTable. | Scope error | Out of scope (§7). Phase 2's per-node hash helps them for free. |
| R8 | The 5.4 % ceiling double-counts: `hashT` (5.91 % inclusive) sits inside both `internTypesFromLocalGraph` (4.62 %) and the `ref` path. The whole TypeTable cost is about 6 % (~4.3 s at 72 s), spread over three walks. | Correction | Phase 0 splits it per walk before any gate. |
| R9 | Changing the order in which ids are assigned changes `.ecot` bytes but not their validity: `TypedOptimizedCodecTest` checks round trips, not golden bytes, and the decoder needs only children-first rows. | Risk bounded | Phase 1.4 may change id order; it records that in its step. |
| R10 | Per-node hashing via `Hash.hash` or `Hashed` was measured slower in 5.3 (+4.7 s), but that hashed **per lookup**; Phase 2 hashes **once per construction**. Different trade-off, unmeasured. | Open | Phase 2 starts with decision D2 and a measurement. |

## 1. Problem (corrected)

- TypeTable (`IR/Typed/TypeTable.elm`) gives each distinct `Can.Type Name` in a module's typed graph an id and
  writes the rows once, children first.
- Per freshly compiled module, every type occurrence is walked three times (R3). Each walk hashes the whole
  subtree with `hashT` and compares it with `==` against the bucket. Distinct types are additionally rehashed per
  child on the miss path (R4).
- Cost: about 6 % of a cold self-compile (R8), in the parse/check/build phase.

## 2. Rules and constraints

- No mutable heap objects and no off-heap mutable kernel stores; state is passed explicitly (R1).
- Stage 1 must stay buildable with stock Elm.
- Hashing rules (user): no hash arithmetic in Elm, one 32-bit hash per value, `==` as every table's equality, hash
  once per distinct value, no hash-dependent order in the output. `hashT`/`mix` are an accepted exception
  (`kv-stores-and-interning.md` §11.4); Phase 1 keeps it unchanged, Phase 2 asks before extending it.
- The compiler's output (self-compile out.mlir) is byte-identical at every step. Typed artifacts are
  byte-identical except where a step says otherwise.
- **No hash and no run-wide id is ever serialized.** `Can.Type`s are built per module, written to `.eci`/`.ecot`,
  and read back by later modules and by the whole-program phases. Anything derived for lookup speed (Phase 2's
  stored hash, any future interned id) is rebuilt on decode by the smart constructors, from the decoded
  children. The only numbers a typed artifact holds are TypeTable's module-local row indices, the format's own
  back-references, which decoding resolves into shared objects. So the artifact format never changes because of
  this plan's hashing, and native and Stage 1 hashes may differ without consequence.

## 3. Phases

### Phase 0: split the cost (report-only)

**0.1 Profile split**
- **Where:** none (measurement). Cold self-compile per `benchmarks/fe-opt-loop.md` with
  `sudo -n perf record -F 499 -g`, then `perf report --children`.
- **Change:** record inclusive % for `TypeTable_intern`, `TypeTable_refMaybe`, `TypeTable_hashT`,
  `Optimized_computeVarSupers`, `Optimized_internTypesFromLocalGraph`, `Optimized_prePassLocal`,
  `Optimized_localGraphEncoder`, and `==` under each (`perf report --children -S <sym> -g caller`).
- **Output:** the three walk shares (pre-pass, varSupers, `ref`), and hash vs `==` within each. Write them into
  this plan as §3 "Measured".
- **Size:** S.

**Gate G0:** if the three walks together are under 3 % of samples, stop the plan here.

**Measured (0.1, 2026-11-27).** `eco-optKV5` (the pre-plan compiler), cold self-compile, `perf record -F 499
--call-graph=fp`, 57,126 samples over all threads (parse/check/build 29.2 s, mono 30.1 s). Shares are of all
samples, attributed by whether the call chain contains the frame:

| walk | inclusive | under `hashT`/`hashHome`/`hashName` | `HashMap` | other |
|---|---:|---:|---:|---:|
| pre-pass (`prePassLocal`) | 2.28 % | 2.11 % | 0.04 % | 0.13 % |
| varSupers (`computeVarSupers`) | 2.38 % | 2.23 % | 0.05 % | 0.10 % |
| `ref` (`refMaybe`, in the body encoders) | 1.41 % | 1.37 % | 0.02 % | 0.02 % |
| **all three** | **6.11 %** | | | |
| of which the miss path (`internChildren`) | 1.20 % | 1.10 % | 0.06 % | 0.04 % |

- Hashing is ~96 % of every walk. `hashHome` alone (three `Eco.Hash.string` calls per `TType`/`TAlias`) is 2.29 %,
  `hashT`'s own code 0.89 % self.
- `==` cannot be split out: `eqHelp` (2.32 % of all samples, the whole compile) has no usable frame chain, so
  its TypeTable share is unknown. It is at most 2.32 %, and the profile gives no sign that it dominates.
- `prePassGlobal` does not appear (no global graph is encoded in a self-compile); the TypeTable row
  `collectStrings` is 0.02 %.
- The miss path splits about evenly between the pre-pass and varSupers walks, so 1.1 removes about half of it.

**G0: passed** (6.1 % > 3 %).

### Phase 1: fewer and cheaper walks (no representation change)

**1.1 Compute varSupers without a TypeTable** (R3)
- **Where:** `IR/Typed/Optimized.elm` `computeVarSupers` (`:2245`), `internTypesFromLocalGraph` (`:2024`),
  `internTypesFromNode`/`Def`/`Expr`/`Decider` (`:2043-2177`); `IR/Typed/TypeTable.elm` (new export).
- **Change:**
  - Generalise the walker: `foldTypesFromLocalGraph : (Can.Type Name -> acc -> acc) -> LocalGraph Name -> acc ->
    acc` (and the node/def/expr/decider helpers), visiting exactly the types the current walkers visit, in the
    same order. `internTypesFromLocalGraph` becomes `foldTypesFromLocalGraph TypeTable.add`; same for the global
    graph. One walker, so the pre-pass and varSupers cannot drift.
  - Add `TypeTable.collectStringsFromType : Can.Type Name -> StringTable.Collector -> StringTable.Collector`: a
    direct walk that adds exactly the strings `collectStrings` adds for that type's rows (TVar names, `TType`
    home + name, record field names and extension, alias home + name + argument names), with no hashing.
  - `computeVarSupers` folds `collectStringsFromType` over the graph's types instead of building a builder:
    `Set.foldl insertSuperOfName Dict.empty (StringTable.collected (foldTypesFromLocalGraph
    TypeTable.collectStringsFromType graph (collectStringsFromLocalGraph graph StringTable.collectSupers)))`.
- **Why output-neutral:** the collector is a set; the same strings reach it, so `varSupers` is the same `Dict`.
- **Test:**
  - New `TypeTableTest` case: for hand-written and fuzzed types, `collectStringsFromType t c` gives the same
    `collected` set as `collectStrings (add t empty) c` (the old path is the oracle).
  - `TypedOptimizedCodecTest` (constrained names), `tests/Compiler/LocalOpt/Typed/*`.
  - Self-compile out.mlir `cmp`; `diff -r` of `eco-stuff` (artifacts byte-identical).
- **Traps:** `collectStringsFromType` must also walk alias bodies (`Holey` and `Filled`), as rows do.
- **Size:** S, ~+60/−10.

**Outcome of 1.1 (2026-11-27): built, measured, FLAT, undone.** `eco-optCT1` was output-identical (fixed point,
`eco-stuff` `diff -r` empty), but the varSupers walk went from 2.38 % to 2.57 % of samples. Without a table every
type occurrence is walked in full, and the four `String.startsWith` prefix tests on every string (three home
strings per `TType`) cost what `hashT` did. The walk is per occurrence either way, so no rewrite of it gains much.

**1.1b (replaces 1.1, user decision 2026-11-27): delete `varSupers`.**
- **Finding:** `varSupers` had one reader, `AssignMVarIds.ensureMVarId` (`Dict.get name ctx.varSupers`), for type
  variables with no solver root. The map was `superOfName` applied in advance to every string of a module, and
  every name `ensureMVarId` can meet is a type variable of some module's graph (the only pass before it that adds
  types, `EntryPrep.insertDecoderFor`, builds the flags decoder type, which has no variables). So
  `Dict.get name varSupers == superOfName name` for every lookup.
- **Change:** `ensureMVarId` calls a private `AssignMVarIds.superOfName`. Deleted: `computeVarSupers`,
  `withComputedVarSupers`, the `varSupers` field of `LocalGraphData` and the fifth argument of `GlobalGraph` (all
  pattern sites), its encoder/decoder and string collection, `StringTable.collectSupers`/`isSuperName`,
  `OptimizedTest.elm`, `AssignMVarIdsHelpers.varSupersOfType` and the varSupers check of
  `TypedOptimizedCodecTest`. `typedGraphFormatVersion` 6 → 7 (old caches are rejected and rebuilt).
- **Invariants (user decision):** TYPE_SUPER_001 retired (a description of the design, not an invariant);
  FORBID_SUPER_NAME_001 now forbids name-derived supers after `AssignMVarIds`, which is the last place a name
  may decide one. Docs: `theory/compiler/front-end.md`, `monomorphization.md`, `local-optimization.md`,
  `monomorphization/design-recovery.md` (dated note).
- **Test:** elm-tests 22,187 / 0 (22,190 before, less the deleted `OptimizedTest` cases); out.mlir `cmp`
  against the pre-plan compiler on the same source.

**1.2 Measure** (fe-opt-loop entry `ct1`, fixed-input A/B against the pre-plan binary). Flag ≥ 5 % regression.

**Measured (2026-11-27, fe-opt-loop entry `ct1b`, one run each, same source and session):** `eco-optCT1b` 70.14 s,
parse/check/build 23.8 s; `eco-optKV5` 74.87 s, 27.3 s (it also rebuilt package artifacts, +1.4 s of dependency
check, so like-for-like wall ≈ −3.3 s). Other phases flat; out.mlir byte-identical; bootstrap green.

**1.3 Miss path without per-child rehash** (only if 0.1 shows `intern`'s miss path above ~1 % of samples)
- **Where:** `TypeTable.elm` `intern` (`:170`), `internChildren` (`:223`).
- **Change:** split `intern` into the lookup (hash the whole type once, as now) and, on a miss, `internNew`,
  which interns each child with a lookup whose hash comes from a single bottom-up pass:
  - add `hashTree : Can.Type Name -> HashTree`, where `type HashTree = HNode Int (List HashTree)` mirrors the
    children in row order (record fields in name order, alias args then body), each `Int` equal to `hashType` of
    that subtree;
  - this requires `hashT` to be compositional: `hashNode tag fixedParts childHashes`. Rewrite `hashT` so the hash
    of a node is a function of its own fields and its children's hashes only, keeping every distinction it
    makes today (constructor tag, slot int, names, field order, extension, Holey/Filled);
  - `intern` computes `hashTree t` on a miss only; a hit keeps today's single `hashType`.
- **Why output-neutral:** ids are assigned in the same children-first order; only bucket hashes change, and no
  output depends on them (hashing rule 5).
- **Test:** `TypeTableTest` (19 cases incl. the three 5.3 cases: `NoArrow` vs `Arrow`, `refMaybe` on
  un-interned parents, children-first id order); artifact `diff -r`.
- **Traps:** the new hash must still separate `NoArrow`/`Arrow` exactly as today, i.e. not at all, with `==`
  deciding; do not "fix" that in this step.
- **Size:** S-M.

**1.3 skipped (2026-11-27):** with the varSupers walk gone, the miss path (`internChildren`) is 0.60 % of samples
(measured on `eco-optCT1`, whose pre-pass is unchanged by 1.1b), under the ~1 % condition.

**Gate G1:** re-run 0.1. If the remaining TypeTable cost is under 2 % of samples, stop here.

**G1 (2026-11-27): continue.** Remaining walks on `eco-optCT1`: pre-pass 2.26 %, `ref` 1.40 % (3.66 % > 2 %); 1.1b
leaves both unchanged. 1.4 is next; it can remove at most the `ref` walk (~1.4 %).

**1.4 One lookup per occurrence: intern while encoding** (R3, R9)
- **Where:** `Optimized.elm` `localGraphEncoder` (`:645`), `globalGraphEncoder` (`:588`), the ~53
  `TypeTable.ref` sites (`:730-1098+`), `prePassLocal`/`prePassGlobal` (`:1994-2020`).
- **Change:**
  - Encode in two stages. Stage A walks the graph once, in encoding order, interning each type as it is met and
    returning a deferred body: `type alias Deferred = StringTable -> Int {- ref width -} -> BE.Encoder`. Each
    former `TypeTable.ref tt t` becomes `\_ w -> TypeTable.refEncoder w id` with the `id` from that intern.
  - Stage B: collect strings (`collectStringsFrom*Graph` unchanged + `TypeTable.collectStrings tb`), build the
    string table, freeze the table, write header, string table, type table, then run the deferred body with
    `(st, width)`.
  - Expose `TypeTable.intern` and `refEncoder`; delete `ref`/`refMaybe` from production use (keep `refMaybe` as
    a test hook).
- **Why output-neutral:** the compiler's output is unchanged. **Typed artifact bytes change**: ids are now
  assigned in encoding order instead of pre-pass order (e.g. `Call`: pre-pass visits func, meta, args). The
  format is unchanged and old caches still decode (rows remain children-first). Record this in the step's
  fe-opt-loop entry; artifacts are compared old-vs-new by decoding both and comparing graphs, not bytes.
- **Test:** `TypedOptimizedCodecTest` (round trip and re-encode identical), `TypeTableTest`; a new test that
  decodes an artifact written by the old encoder and by the new one from the same graph and compares the
  decoded graphs with `==`; self-compile out.mlir `cmp`; `bootstrap`.
- **Traps:**
  - Allocation: one closure per type occurrence. Measure minor GC time, not only wall.
  - Every type the body writes must be interned in stage A; the crash at `TypeTable.elm:442` disappears, so add
    a test that every `Deferred` id is `< count`.
- **Size:** M-L, ~600 lines touched in `Optimized.elm`.

**Outcome of 1.4 (2026-11-27): done, KEPT (fe-opt-loop entry `ct14`).**
- Each body encoder became `xEncoderD : X -> TypeTable.Builder -> ( Deferred, TypeTable.Builder )`, with
  `type alias Deferred = StringTable -> TypeTable -> Bytes.Encode.Encoder`: it interns the types it writes and
  returns one closure per node holding the ids. `globalGraphEncoder`/`localGraphEncoder` prepare the body, collect
  strings (`collectStringsFrom*Graph` + `TypeTable.collectStrings`), freeze, then write header, string table, type
  table and body. Deleted: `prePassLocal`/`prePassGlobal`, `internTypesFrom*`, `TypeTable.ref` (and its crash).
  New exports: `TypeTable.intern`, `TypeTable.reference`; `add` and `refMaybe` are test hooks.
- **Better than planned: the bytes did not change.** A closure captures its id, so the order of interning is
  free of the order of writing. The encoders intern in the old pre-pass order (a `List` and a `TailCall` intern
  their own type first; a `Call`, an `If` and a `Tuple` after their first parts; descending-key field lists in
  ascending order), so ids, and every `.ecot` and package `typed-artifacts.dat`, are byte-identical to before.
- **Measured:** wall 69.36 → 67.61 s, parse/check/build 23.2 → 21.0 s (same source, same session, one run
  each); out.mlir identical; minor GCs +5.
- **Test:** `TypeTableTest` round trip through `intern`/`reference`; `TypedOptimizedCodecTest`; elm-tests
  22,187 / 0; `eco-stuff` `diff -r` and package artifact `cmp` against the pre-1.4 compiler.

**Gate G2:** after 1.4, re-measure. Phase 2 starts only if TypeTable is still over 2 % **and** the user takes
decision D2.

**G2 (2026-11-27):** TypeTable frames are 2.56 % of samples on `eco-optCT14` (6.11 % before the plan): `hashT`
2.41 %, of which `hashHome` 0.94 %; miss path 0.63 %. Over 2 %, so Phase 2 may start once the user takes D2.

### Phase 2: a hash carried in each composite `Can.Type` node

Each composite node stores its hash, computed once from its children when built, so every lookup hashes in O(1).
No table and no threading (R6). This is the `MonoType` pattern (`Mono.elm:58-66`).

**Side experiment (2026-11-27, `local-dev/hashed-bench`, 3M fresh type builds and interns, median of 3):**
- No stored hash (today's `hashT`): 2.59 s. Elm `mix` in an `Int` field (D2a): 2.48 s. `Hash.hash` of an
  all-Int tuple in an `Int` field (D2b without `Hashed`): 2.53 s. `Hashed Node`: 3.09 s, or 2.93 s with an
  inline chain for known constructors.
- So (a) and (b) cost the same: the intrinsic matches Elm arithmetic when its input is all Ints.
- A stored hash gains little now that 1.4 looks each type up once; hashing at construction moves the
  work rather than removing it.
- `Hashed` costs ~0.4 s more, from generic walking of list and `Maybe` fields and wrapper allocation. Two
  designs that remove the wrapper are outlined in `plans/hashed-unboxed-pair.md` and
  `plans/hashed-self-hashing-constructors.md`.

**D2 (user decision, before 2.1):** how the stored hash is computed.
- (a) Elm arithmetic with `mix` in smart constructors: extends the accepted `hashT` exception to rule 1.
- (b) `Hash.hash` over `(tag, fixed fields, child hashes)` once per construction: rule-compliant; one native call
  and a small allocation per construction. Measure on a micro-benchmark of the checker's conversion first (5.3
  measured per-lookup, not per-construction).

**2.1 Representation**
- **Where:** `IR/Canonical.elm:390-397`.
- **Change:** add a leading `Int` to the composite constructors: `TLambda Int ArrowSlot (Type id) (Type id)`,
  `TType Int ModuleName.Canonical Name (List (Type id))`, `TRecord Int (Dict ...) (Maybe id)`,
  `TTuple Int ...`, `TAlias Int ...`. `TVar` and `TUnit` stay as they are (their hash is computed on demand).
  Add smart constructors `tLambdaS`, `tType`, `tRecord`, `tTuple`, `tAlias` and `typeHash : Type id -> Int`. The
  existing `Can.tLambda` (`:444`) becomes the smart constructor with `NoArrow`. Document, as `Mono.elm` does,
  that a hand-built node carries a wrong hash.
- **Size:** S in this file; it breaks the build everywhere else, which drives 2.2.

**2.2 Migrate construction and pattern sites, compile-driven**
- **Order (each sub-step compiles on its own branch of the build; out.mlir `cmp` only at the end):**
  1. `IR/Canonical.elm` (port payload types `:712-745`, decoders `typeDecoderS` `:1001-1030`), `TypeTable.elm`
     (`entryDecoder` `:645-670` builds with smart constructors).
  2. Canonicaliser: `Canonicalize/Type.elm`, `LocalEnvironment`, `Environment/Foreign`, `Expression`, `Effects`.
  3. Type checker: `Type/Type.elm` (`variableToCanTypeMiss` `:786`, `termToCanType` `:865`), `PostSolve`,
     `SolverRoots`, `KernelIntrinsics`, `KernelTypes`.
  4. LocalOpt typed: `Port.elm` (~46 sites), `Expression`, `Module`, `Names`.
  5. PreMono: `AssignMVarIds.rewriteCanType` (`:1249`), `Fresh.copyType` (`:146`), `EtaExpand`,
     `InlineSimplify`, `TypedDebugValues`, `EntryPrep`.
  6. Monomorphize: `TypeSubst`, `Analysis`, `Solver/Translate`, `LssInfer`, `Specialize`, `Store`, `Engine`.
  7. `Nitpick/PatternMatches`, `Docs`, tests (`grep -rn "Can\.T\(Lambda\|Type\|Record\|Tuple\|Alias\)"`).
- **Mechanics:** a construction `Can.TType h n as` becomes `Can.tType h n as`; a pattern `Can.TType h n as`
  becomes `Can.TType _ h n as`. A site that rebuilds a node with the same children may reuse the stored hash.
- **Why output-neutral:** `==` now also compares the stored hash, which is a function of the compared fields, so
  equality is unchanged. No output prints the hash: check `Debug.toString` users and the `.eci`/`.ecot`
  encoders (they write the fields, not the hash) and decoders (they rebuild via smart constructors).
- **Test:** the whole elm-tests suite; `TypeTableTest`; `TypedOptimizedCodecTest`; Stage 1 stock-Elm build;
  `bootstrap`; self-compile out.mlir `cmp`; `diff -r` of `eco-stuff` (artifacts must be byte-identical: the hash
  is never written).
- **Traps:** a hand-built node (`Can.TType 0 ...`) is silently missed by every hash-keyed map. Add a test-only
  `checkHashes : Type id -> Bool` and run it over the self-compile's typed graphs once.
- **Size:** L, ~630 sites in 41 files.

**2.3 TypeTable reads the stored hash**
- **Where:** `TypeTable.elm` `hashType` (`:706`), `hashT`, `mix`, `hashName`, `hashHome`.
- **Change:** `hashType = Can.typeHash`. Delete `hashT`, `hashTypeElm`, `hashHome`; delete `mix` and `hashName`
  under D2(b). Remove the exception from `kv-stores-and-interning.md` hashing rule 1 under D2(b).
- **Test:** `TypeTableTest`; artifact `diff -r`.
- **Size:** S.

**2.4 Measure** (fe-opt-loop entry `ct2`). Revert Phase 2 if it is not a net gain over Phase 1.

**Outcome of Phase 2 (2026-11-27): implemented, measured at +2.0 % wall, ROLLED BACK (user).** The record
below is kept for the numbers and the migration method. The user rolled it back because a public `Int` field
cannot enforce the build pattern (Elm cannot export constructors for matching only) and exposes hash values to
user code; the goal is a typed `Hashed` representation with the `Int` field's cost, outlined in
`plans/hashed-self-hashing-constructors.md`, with `Can.Type` as its motivating client. The tree is back at
Phase 1: `hashT` and its hashing-rule exception stand.
- **D2:** (b), `Hash.hash` once per construction. The user chose the built-in hash even if a little slower, to be
  sped up later (`plans/hashed-unboxed-pair.md`, `plans/hashed-self-hashing-constructors.md`), with the decision
  open to revisit.
- **2.1:** the leading `Int` on `TLambda`, `TType`, `TRecord`, `TTuple`, `TAlias`; smart constructors `tLambdaS`,
  `tType`, `tRecord`, `tTuple`, `tAlias` (and `tLambda` = `tLambdaS NoArrow`); `typeHash`. Each node hashes
  `Hash.hash` of its tag, its own fields (arrow slot as `arrowSlotToInt`, home and name, field names and indexes,
  extension, alias argument names, Holey/Filled) and its children's stored hashes; `TVar` and `TUnit` hash on
  demand.
- **2.2:** migrated compile-driven rather than in the seven hand-ordered groups: stock `elm make --report=json` on
  `Terminal/Main.elm`, then on every test module mentioning `Can.`; each pattern-arity error got `_` at its
  position, and in a module with no pattern errors left, every remaining qualified use became the smart
  constructor. `Canonical.elm` and `Canonical/Alias.elm` (unqualified) by hand. Decoders build through the smart
  constructors; no encoder writes the hash. `checkHashes` is `tests/Compiler/IR/CanonicalHashCheck.elm`, used by
  `Compiler.IR.CanonicalTest` and over the pipeline's annotations in `TypedOptimizedCodecTest`.
  `GoldenConstraintTest` prints constraints with `Debug.toString`, which now shows the stored hashes; its
  fingerprint strips them (`withoutTypeHashes`), and all 13 recorded pairs still pass, so constraint generation is
  unchanged.
- **2.3:** `TypeTable.hashType = Can.typeHash`; `hashT`, `hashTypeElm`, `mix`, `hashName`, `hashHome` deleted;
  `kv-stores-and-interning.md` hashing rule 1 no longer excepts `hashT`.
- **2.4 (fixed input, 3 interleaved rounds):** `eco-optCT2` 69.26 s vs `eco-optCT14` 67.90 s median, +1.36 s
  (+2.0 %); parse/check/build 21.1 → 20.7 s. out.mlir and every `.ecot` byte-identical. Profile: construction-time
  hashing +~3 points of samples (short-name String hashing; the walker for `home` and the `Maybe` extension), the
  old TypeTable hashing −1.7 points, GC +~2.5 points from one more word per node (promoted +390 MiB, RSS +~330 MB).
- **Cheap follow-ups if the loss matters:** hash `home` from its strings instead of through the walker; give short
  Strings a cheaper hash; Phase 3's sharing of ground types would cut the extra memory.

### Phase 3 (optional): share ground types across modules in `AssignMVarIds`

Only after Phase 2 has landed and been kept: without the stored hash every probe here walks its type, the trap
that lost 5.3.

Cross-module sharing of decoded types is lost at `AssignMVarIds.assignIds` (`PreMono/AssignMVarIds.elm:239`), which
rewrites every `Can.Type Name` of the merged global graph into a fresh `Can.Type MVarId`. For most types the copy
is required: `rewriteCanType` (`:1249`) gives each type variable a scope-local `MVarId` (`ensureBinder`, `:358`)
and each arrow an `ArrowId` (one per solver root, otherwise fresh), and those ids are identities the solver
relies on. A subtree with no variable, no arrow and no alias is rewritten to the same structure every time, so
it can be one object for the whole program. `assignIds` runs once over the whole program, so its table is
run-wide, and it is passed explicitly in the existing state record.

**3.0 Count first (report-only, removed after)**
- **Where:** `rewriteCanType`, behind the existing census flag (`GlobalMVarState.stampCensusOn`), or a new
  report-only counter on `GlobalMVarState`.
- **Change:** count the ground subtrees rewritten (as defined in 3.1), the distinct ones among them, and their
  node totals; and, with perf, the inclusive share of `==` on `Can.Type MVarId` in monomorphization
  (`Utils_eq` under `Solver_*`, `TypeSubst_*`, `Store_*`).
- **Gate G3:** go on only if ground subtrees repeat heavily (distinct ≪ total) **and** either the duplicate node
  count is a visible share of the merged graph's type nodes or `Can.Type` `==` in monomorphization is over
  ~0.5 % of samples. Otherwise record the numbers here and stop.
- **Size:** S.

**3.1 Hash-cons ground results in `rewriteCanType`**
- **Where:** `PreMono/AssignMVarIds.elm`: `GlobalMVarState` (`:84`), its initial value in `assignIds`,
  `rewriteCanType` (`:1249`), `rewriteCanTypeList`, `rewriteFieldTypes`, `rewriteAliasType`.
- **Change:**
  - Add `groundMemo : HashMap (Can.Type MVarId) (Can.Type MVarId)` to `GlobalMVarState`, empty at the start of
    `assignIds`. It is keyed through Phase 2's stored hash (`HashMap.getHashed (Can.typeHash t) (==)`), not
    through `Kv`, whose own hash would walk the key.
  - `rewriteCanType` returns a groundness flag with its result, computed bottom-up from the children's flags:
    `TVar` → not ground; `TLambda` → not ground; `TAlias` → not ground (its parameter names go through
    `ensureBinder`, which may draw ids); `TRecord` with an extension → not ground; `TUnit` → ground; `TType`,
    `TTuple`, `TRecord` without extension → ground iff every child is. Keep the public shape by wrapping:
    `rewriteCanType ctx t = Tuple.first (rewriteCanTypeG ctx t)`-style, with the flag internal.
  - After building a ground composite result (`TType` with arguments, `TTuple`, `TRecord`), probe `groundMemo`.
    On a hit, return the stored object and drop the new one. On a miss, insert it. Children are canonical by
    then (they went through the same step), so the `==` on a hit compares children by identity and costs
    O(node), not O(subtree). Leaves and nullary `TType`s are not memoised (cheap to build, many hits for
    nothing).
- **Why output-neutral:** a ground subtree draws no `MVarId` and no `ArrowId`, so skipping nothing and sharing
  the result leaves every id supply, every census counter and every rewritten type `==`-equal to today's.
  Sharing never affects correctness, as in `Mono/Intern.elm`. Check: self-compile out.mlir `cmp`, `eco-stuff`
  `diff -r`.
- **Test:** `tests/Compiler/PreMono/AssignMVarIds*` and `FreshTest`; a new unit test that two definitions in
  different modules mentioning `Dict String (List Int)` get physically shared rewrites — not observable in Elm,
  so test instead that the memo's size equals the number of distinct ground composites in a small graph, and
  that the rewritten graph is `==` to the rewrite with the memo disabled; the whole `tests/Compiler/Monomorphize`
  tree; `bootstrap`.
- **Traps:**
  - Never memoise a subtree that contains a `TVar`, a record extension, an alias or an arrow: their rewrite
    draws or reads scope-local ids, and sharing them would merge distinct solver identities.
  - The memo must not be consulted with `rewriteCanType`'s input (a `Can.Type Name`); key it on the output.
  - Do not serialize the memo or anything derived from it (§2).
- **Size:** S-M, ~+80.

**3.2 Measure** (fe-opt-loop entry `ct3`): wall, mono time and minor GC time. Revert if not a net gain.

## 4. Measurement protocol

- Every measured step: `benchmarks/fe-opt-loop.md` cold self-compile, fixed-input interleaved A/B (median of 3)
  against the previous step's binary (`build/compiler/build-kernel/bin/eco` copied to `eco-optCT<n>`).
- Identity: out.mlir `cmp`; `eco-stuff` `diff -r` (except 1.4, see its step).
- Targeted tests per step as listed; the full gate (wipe, `full`, `elm-tests`, `bootstrap`, `run-aot-e2e`,
  `stress`) at plan end only.

## 5. Stopping points

1. G0: the walks are under 3 % → stop before any change.
2. G1: after 1.1 (and 1.3), under 2 % → stop; 1.4 and Phase 2 not done.
3. G2: Phase 2 only with D2 taken and TypeTable still over 2 %.
4. 2.4: revert Phase 2 if flat or worse.
5. Phase 3 only after Phase 2 is kept, and only past G3 (3.0); 3.2 reverts it if flat or worse.

## 6. Options considered and not lowered

- **Restore physical sharing (R5):** stamp arrow roots inside the checker's conversion, memoised by root
  together with `canMemo`, so equal types reach the graph as one object and `==` hits short-circuit. It moves
  `stampArrowRoots` into `Type.elm`'s IO scope and needs the solver snapshot there; worth a look only if Phase 0
  shows `==` dominating `hashT`.
- **A per-module interner with ids:** would need threading through every pure producer after the checker (R6)
  for a gain Phase 2 gets without a table.
- **Child-id keys / per-node `Hash.hash` at lookup time:** measured and lost in `kv-stores-and-interning.md` 5.3.

## 7. Out of scope

- The monomorphizer's `Can.Type MVarId` tables (`aliasMemo`, `groundLoads`, LSS member keys) (R7). Phase 2's
  stored hash makes their keys O(1) to hash with no further change; anything more belongs with the `MonoType`
  plans.
- `plans/mono-intern-noise-and-tiers.md` and a `MonoType` layout + annotation-vector decomposition.
