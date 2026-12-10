---
status: done
updated: 2026-11-27
---

# Key-value stores and interning for the compiler

Outline plan, 2026-11-26. It applies what a day of measurement found (a key-value store spike, a census of the
compiler's own tables, and three structure-hashing experiments) to the compiler's tables. The evidence is kept in
the appendices (A-E), so this file is the only record: the spike code, its result files and the experiment
scratch have been deleted. Every per-operation figure for the compiler comes from Elm mocks of its tables at
their measured self-compile sizes, so each phase is measured again on the real compiler (§6) before the next one
starts.

Order: see **Work order** below. In short: **Phase 0** fixes the defects the measurements found (done);
**Phase 1** adds one new container, a plain-key unordered store (`Kv`, in eco/system); **Phase 2** deletes the
write-only and report-only tables and the per-lookup key builds; **Phase 3** moves the String-, global- and
Int-keyed hot tables onto `Kv`; **Phase 4** replaces `MonoType`'s hand-written hash with one `eco.hash` per
canonical type, interns layout forms and moves the type-keyed tables onto `Kv`; **Phase 5** gives globals and
types dense ids and re-keys the tables that hold them.

Contents: work order · hashing rules · §1 relation to other plans · §2 Phase 0 · §3 Phase 1 · §4 Phases 2-3 ·
§5 Phases 4-5 · §6
measurement and gates · §7 not done, and why · §8 open investigations · §9 references · §10 survey of every
key-value field · §11 implementation-ready steps · appendices: A the compiler's tables · B container benchmarks · C hash-consing and interning · D
hashing · E decision table, API designs, corrections, traps and methods · F every key-value field.

---

## Work order

Each phase that changes the compiler ends with one cold `benchmarks/fe-opt-loop.md` self-compile (§2 of that
file), recorded as an entry and a summary row, compared with the previous phase's row. Within a phase each step
has targeted tests, including a `bootstrap` build after every step that moves a table onto `Kv` or changes a hash
(hashing rule 5); the full gate (`full`, `bootstrap`, `elm-tests`) runs once, at the end of the plan (§6). Every step is output-neutral unless it
says otherwise: the self-compile's out.mlir must be byte-identical to the previous step's.

| Phase | Steps (top-25 rank, §10.4) | Depends on | fe-opt-loop row |
|---|---|---|---|
| 0 (done) | §2.1-2.4, 2.6, 2.7 (#5's counter, #7, #19 `definedSsaVars`); §2.5's statistics deferred to Phase 5 | — | `kvbase` → `kv0-fixes` (76.23 s) |
| 1 (done) | `Kv` in eco/system (§3), with tests and benchmarks; no compiler change | — | none (no compiler code changes) |
| 2 (done) | Delete write-only and report-only tables, gate report-only tallies on the report flag, stop building a key String per lookup where the key is already at hand (#19 `decoderExprs`, #20, #21, #23, `AbiCloning` `siteFingerprint`, `Cse.unbind`; #3's per-op String build, the maps stay sorted) | 0 | `kv2` (77.28 s, flat; output-neutral) |
| 3 (done) | Hot tables whose keys are Ints, Strings or globals and whose equality is already `==` onto `Kv` or `Array` (#4, #5's `Kv`, #6, #11, #12-#15, #16 without `callMemo`, #17, #22-#25), keeping every order hazard of §10.5 | 1 | `kv3`: output-neutral, but the Phase 2+3 compiler is **+2.5 % slower** than Phase 0's on a fixed input (small tables: hash + generic `==` lose to `Dict`'s typed compare); revisit at plan end |
| 4 (done) | Names hashed once (§5.3) and dense global ids (§5.2): `toptNodes`, signatures, scheme memos and the spec tallies keyed by global id | 3 | `kv4`: output-neutral; fixed input +1.5 % vs Phase 0 (mono at parity; residue in parse/check from Phase 3's small tables) |
| 5 (done to 5.4; G5 failed) | (gated: 5.0-5.4 unconditional, 5.5-5.8 only if gate G5 passes, §11.4 "Risks and stopping points") `MonoType`: one `eco.hash` per canonical type; the spec form and the layout form as interned values of their own (§5.1); the hash-cons table, the registry `mapping`, every `SpecKeyMap`/`SpecMap`, `callMemo` and every `LayoutMap` on `Kv` keyed by those forms (#1, #9, #10, #16's `callMemo`, #18); TypeTable by id (§5.4, #2) | 4 | `kv5`: 5.2/5.4a/5.4 kept, output-neutral, −0.9 % vs KV4r (noise); 5.3 reverted (TypeTable on `Kv` +5-10 s in every form); 5.5-5.8 not done, G5 failed (§11.4 "Outcome") |

Rank numbers are the top-25 ranks of §10.4; §4's tables use Appendix A.1's numbers (marked "A.1 #").

Out of this plan: the elm-mlir bytecode tables (#8). `the-sett/elm-mlir` is a published stock-Elm package
(dependencies `elm/bytes`, `elm/core`, `j-maas/elm-ordered-containers`) and cannot import eco/system, so `Kv`
is not available there; the fix that fits is building each key String once, a change and release of that package.

---

## Hashing rules (apply to every phase)

Decided 2026-11-26. Every step below follows them; Appendix D is their evidence.

1. **No hash arithmetic in Elm code.** No `mixHash`, no packing of hashes into one `Int`, no hand-written mixers,
   no hash composition by the caller. Every hash comes from `Hash.hash` (the `eco.hash` op natively, eco/system's
   FNV kernel on JS, so Stage 1 has it too). The hash definitions, the mixing and the bounds stay private to the
   runtime (`design_docs/theory/runtime/value-hash.md`).
   **Accepted exceptions (2026-11-27, measured in Phase 5, §11.4 "Outcome"):** `MonoType`'s packed hash and
   `mixHash` (gate G5 failed, so 5.5-5.8 were not done), and TypeTable's `hashT` (every `Hash.hash`/`Kv` form of
   step 5.3 was 5-10 s slower on a self-compile). (`plans/can-type-interning.md` Phase 2 replaced `hashT`
   with a stored `Hash.hash` per `Can.Type` node on 2026-11-27, measured +2.0 % wall (and again as `Can.Type = Hashed (Node id)` in plans/hashed-self-hashing-constructors.md Phase 5: +3.2 %, reverted; the exception stays), and was rolled back; the
   exception stands until `plans/hashed-self-hashing-constructors.md`.)
2. **One 32-bit hash per value, never packed.** JS's 53-bit exact-integer limit then never matters. 32 bits is
   enough: on the compiler's real 381,542 canonical types a good 32-bit hash puts 28-46 entries in shared buckets
   (34 expected), against 194,886 for today's hand-written hash (D.1, D.3); ~0.2 % at 10M entries. A shared hash
   costs one extra `==`. 64-bit hashes are needed only where a hash stands in for equality (fingerprints,
   cross-run cache keys), and the compiler uses SHA-1 there.
3. **Every table's equality is `==`.** A table's hash must give equal hashes to keys its equality calls equal,
   so a second equivalence on the same values is expressed as **a second value** (a canonical form of the key,
   such as a type's layout form, §5.1), never as a second hash function.
4. **Hash once per distinct value.** Values are hash-consed bottom-up: a canonical node's children are canonical
   (`Hashed` or interned) and carry stored hashes, so `Hash.hash` of a node reads them instead of walking, at
   O(fields). (The walk's bounds differ by backend: natively 256 items and 16 levels; the JS kernel,
   `Eco/Kernel/FNV.js`, has no item bound and counts each list cell as a level, so on Stage 1 a long list is
   told apart only by its first ~16 elements and a wide value is walked in full.) Names inside hash-consed nodes
   are shared `Hashed String`s (a String under 32 units has no hash
   slot, HEAP_088, and would be rehashed on every use). Hashing happens at interning, not at lookups.
5. **No hash value and no hash-dependent order reaches the compiler's output.** Hash numbers differ between the
   native and JS backends, and the bootstrap compares output across stages built on both. `Kv.foldl`'s order
   follows the hash, so no caller may emit in that order (§3.2).
6. **The hash stays definition v5** (FNV-1a over 32-bit words, MurmurHash3's `fmix32` to finish, CRC32C for
   Strings and Bytes). Measured on the real corpus it is indistinguishable from an ideal random hash, the fastest
   candidate in JS and within 6 % of the fastest natively; vector instructions do not help (D.3, D.4).

---

## 1. Relation to other plans

- **`plans/intern-hashtable-and-global-ids.md`** (2026-09-30) is **superseded by this plan** (decided 2026-11-26):
  - its Track G (dense integer ids for `TOpt.Global`) is §5.2 here, with its findings carried over;
  - its Track C (`Data.HashMap` reimplemented as an insertion-ordered CHAMP) is overtaken: CHAMP measured equal
    to the simpler Hamt (B.1), and none of the tables concerned needs insertion order (A.3);
  - its Track H (an `Array`-backed chained hash table for `Intern`) was never measured; §4.1 keeps it as an
    alternative to compare against the `Kv` interner;
  - its §1.3 (`MonoType`'s hash near random, from a synthetic simulation) is contradicted by the self-compile
    measurement and the corpus reproduction (§2.5, D.1).
- **`plans/hashed-values-and-hash-consing.md`** (done): `Hash.Hashed`, `HashedDict`, `HashedSet.intern`; this
  plan uses them as they are (§3.3).
- **`plans/seq-data-structures-performance.md`**: SeqDict stays the ordered map; `Kv` is SeqDict's trie without
  the order index.

---

## 2. Phase 0: defects found by the measurements (DONE 2026-11-27)

Each step: expose the defect as a failing (or XFAIL) test first, fix it, measure it, record it. Done for §2.1-2.4,
2.6 and 2.7 (`benchmarks/fe-opt-loop.md` entry `kv0-fixes`: 80.67 → 76.23 s, −5.5 %); §2.5 is measured with
§5.1. What was done is recorded under each item.

### 2.1 O(n) `Dict.size` when minting an LSS family id

- **Where:** `compiler/src/Compiler/Monomorphize/Solver/Engine.elm`, in `lambdaMemberLayoutQualified`: each
  new family id is `CoreDict.size table1.families`, and elm/core's `Dict.size` walks the whole tree.
- **Cost:** 0.83 % of a cold self-compile's profile samples (A.1 #5).
- **Fix:** keep a counter beside `families` in `LssMemberTable` (ids unchanged, so output is unchanged).
- **Test:** the MLIR output stays byte-identical; a unit test that family ids still count up from 0.
- **Done 2026-11-27:** `LssMemberTable.familyCount`. Self-compile output byte-identical; the existing LSS tests
  cover the numbering (no new test: the ids are unchanged by construction).

### 2.2 Scope maps rebuilt in full for each new name

- **Type checker:** `compiler/src/Compiler/Type/Solve.elm` `CLet` does
  `Dict.union env (Dict.map (\_ -> A.toValue) locals)`; elm/core's `union` folds over its *first* argument,
  the whole scope. Self-compile: 52,957 rebuilds, scope median 29 (max 275), adding a median of 1 name: about
  2.4M `Dict` inserts. **Fix:** fold `locals` into `env` (Elm forbids shadowing, so precedence is moot; keep
  "env wins" if a test shows otherwise).
- **Canonicalization:** `compiler/src/Compiler/Canonicalize/Environment.elm` `addLocals` rebuilds `env.vars`
  with `Dict.merge`, each entry through a `ReportingResult` closure, at every lambda, case branch and let:
  40,228 rebuilds, scope median 91 (max 317), about 4.5M merge steps. **Fix:** fold the new names into
  `env.vars`, reporting shadowing errors as today.
- **Test:** the existing canonicalization and type-error tests (shadowing reports must not change); output
  byte-identical.
- **Done 2026-11-27:** `Solve.addLocalsToEnv` (env still wins) and a fold in `Environment.addLocals` that reports
  the same error as the merge did (the shadowing name with the highest key). elm-tests green, output identical.

### 2.3 `definedSsaVars` written for every SSA value, read in one place

- **Where:** `compiler/src/Compiler/GenerateMlir/Context.elm` inserts each new `"%N"` into a `Set String`
  (`freshVar`, `addVarMapping`): ~344k inserts per self-compile. Its only reader is a duplicate-name guard in
  `generateLetSingle` (`GenerateMlir/Expr.elm`).
- **Fix:** drop the set, or check the guard another way (the names come from a counter).
- **Test:** the guard's case, if any test exercises it; output byte-identical.
- **Done 2026-11-27:** the set, `resetDefinedSsaVars` and `ctxAfterBranchOp`'s result-name argument are gone;
  the guard asks whether the bound expression's ops define the placeholder (`isVarDefinedInOps`, top-level ops,
  as the neighbouring check already does). No test reaches the guard; output identical.

### 2.4 A `let` used only inside a returned lambda is recomputed on every call

- **Repro** (its scratch files are gone; this is the whole of it):

  ```elm
  expensive : Int -> Array Int
  expensive n =
      List.foldl (\i a -> Array.push (i * 3) a) Array.empty (List.range 0 n)

  makeLookup : Int -> (Int -> Int)
  makeLookup n =
      let
          arr =
              expensive n
      in
      \i -> Array.get i arr |> Maybe.withDefault 0
  ```

  Natively, `expensive n` is evaluated inside the lambda: 200 calls of `makeLookup 200000`'s result took
  1,432 ms. The control, identical except that `arr` is also used before the lambda is returned
  (`if Array.length arr < 0 then \_ -> 0 else \i -> ...`), took 16 ms. Correct results, repeated work: it can
  turn linear code quadratic. (Found when a mock's prepared table was rebuilt per lookup and a benchmark hung.)
- **First:** find the pass that moves the binding (Mono simplification or later; bisect with the inliner and
  let-rewriting switches, then the MLIR passes).
- **Fix:** a binding may move into a lambda only if it is cheap (a variable, a literal, a constructor of
  variables), or never into a lambda that escapes.
- **Test:** an E2E test that shows the work is done once (a timing-independent check, e.g. through structure)
  or a Mono-level unit test on the rewrite.
- **Done 2026-11-27.** Bisect: not the inliner (the repro is as slow with every inliner switch off). The cause
  is the let-boundary rewrite in `LocalOpt/Typed/NormalizeLambdaBoundaries.elm`, which turns
  `\n -> let t = e in \i -> b` into `\n i -> let t = e in b` for any `e`. It now removes a let boundary only
  when every binding is cheap (`isCheapDef`: literals, variables, lambdas, local functions, and tuples, lists,
  records and field accesses of those). Repro 1,434 → 16 ms. Tests: three cases in
  `NormalizeLambdaBoundariesTest` (the costly one failed first), `test/elm/src/LetBoundaryShareTest.elm`
  (`CHECK-MLIR-NOT` on the merged two-parameter function). The self-compile's own out.mlir shrank by 1,229 B.

### 2.5 `MonoType`'s hash collides heavily: measure it here, replace it in §5.1

- **Where:** `compiler/src/Compiler/IR/Mono.elm` builds each composite type's hash at construction (`mList`,
  `mTuple`, `mRecord`, `mCustom`, `mFunction`) in Elm arithmetic,
  `mixHash h x = modBy hashBase (h * 33 + modBy hashBase x + 7)` with `hashBase = 2^26`, and packs two of them, a
  layout hash and a spec hash, into one `Int` (`packHashes layoutH specH = layoutH * hashBase + specH`, 52 bits,
  under JS's 2^53). Names enter by **length** only (custom types: author, project, module and type name; records:
  each field name). `Eco.Hash.stringWithSeed` (eco/kernel) uses the same 26-bit scheme for names.
- **Why two hashes:** `MonoType` tables use two equalities. The spec key (`eqKeySpec`) tells arrows apart by their
  lambda sets: the hash-cons table, the registry, `callMemo`, every `SpecKeyMap`. The layout key (`eqKeyLayout`)
  ignores lambda sets: `LayoutMap` (`ctorShapes`, `printShapes`, `typeIds`, ...). Each needs a hash consistent
  with it, so one value carries two.
- **Measured** (D.1): the `Intern` table's 381,542 entries share 248,930 spec hashes; **194,849 entries (51 %)
  share a bucket; the largest bucket holds 1,986 types**; the 114,193 distinct layout forms have 42 % in shared
  buckets. An ideal 26-bit hash would put ~2,163 spec entries in shared buckets, a 32-bit one ~34. The low 5-bit
  trie chunk has chi² 3,144 (~31 for uniform). The cause is the mixing (`h * 33` is linear, and 33 = 1 mod 32
  leaves the low bits nearly unmixed) and names by length, not the width. The registry (`globalHash` hashes names
  by content) is near random: 49,938 entries, 49,263 hashes, largest bucket 8. Fed from the plan's word streams,
  every hash tried (v5 included) has 28-46 shared entries (D.3).
- **This step (deferred to Phase 5, before §5.1 starts):** measure the cost, to size §5.1: the per-probe scan cost (sum over buckets of size
  squared / entries, for spec- and layout-keyed tables), and which types collide (names of equal lengths?
  records? lambda-set variants? leaves: every `MVar` has leaf tag 7). Record the numbers here.
- **The replacement is §5.1, not a local fix:** under the hashing rules the fix is to hash canonical `MonoType`s
  with `eco.hash` and give the layout key a value of its own, which needs canonical (interned) children. A
  better hand-written mixer is ruled out.
- **Test (for §5.1):** these bucket statistics as the regression measurement; output byte-identical.
- **Measured 2026-11-27 (step 5.0's census, `ECO_MONO_HASH_CENSUS`/`ECO_MONO_FORM_CENSUS`, self-compile; the
  instrumentation was removed again after G5):**
  - `Intern`: 392,729 entries, 256,248 spec hashes, 200,876 entries in shared buckets, largest bucket 1,986, scan cost
    (Σ bucket² / entries) **45.2**. Layout: 83,456 distinct layout keys, 75,932 hashes, scan cost 1.29. This
    reproduces D.1 on a grown source.
  - Who collides, of 1,907,106 same-bucket pairs: **1,622,311 differ only in an `MVar` id** and 154,962 only in a ⊤
    code, 41,178 only `number` vs `Int`. Those 1.82 M pairs are equal under the spec key, so any hash consistent with
    the key puts them together; only a hash of the exact type (5.5-5.7) splits them. Pairs a better key-hash would
    split: 89,000 (41,590 custom types with equal-length names, 43,294 ⊤ codes, 2,204 constructors, 703 lambda
    sets, ...).
  - Probes: 10,438,500 `hashCons` probes of a composite, 96.24 % hits (392,729 misses); `widenSets` 426,717 probes,
    280,881 hits. The widen memo: 145,836 entries, largest bucket 3,344, scan cost 99.3. Probed sizes: 72 % of
    entries have 5-32 nodes; 10,954 have more than 256.
  - The other tables are healthy: the registry has a scan cost of 1.04 (51,399 entries), `callMemo` 1.17, and the
    instance maps 1.00 (1,577 maps of at most 16 entries). The post-mono `LayoutMap`s are small (`typeIds` 9,508
    entries, `ctorShapes` 4,288, `printShapes` 5,476, `erasedKeys` 1,068, `nullable` 554), with scan costs of
    1.2-1.7.
  - The form census found 0 mismatches between the forms and `eqKeySpec`/`eqKeyLayout` (8.6 M spec pairs, 10.1 M
    layout pairs), and 0 stale stored hashes.
  - Not countable natively (pure code, nothing to thread a counter through): smart-constructor calls outside the
    interner, and operations per post-mono table.

### 2.6 A fused bytes codec can bind a variable from an unrelated function

- **Where:** `compiler/src/Compiler/GenerateMlir/Expr.elm`, `findLetInInlineBodies` (~2879), reached through
  `Context.inlineBodies` / `BodyLookup`: for a variable of a fused bytes codec that is not in scope, it scans every
  inlinable body of the program in SpecId order and takes the first `let` with that name (survey §10.5).
- **Risk:** the binding can come from another function, so fusion can read the wrong decoder or encoder; and every
  such lookup walks the whole program.
- **First:** confirm with a test: two functions that both bind a `let` of the same name to different codecs, one
  of them fused through the fallback. If it miscompiles, fix the lookup to resolve within the function being
  compiled (or decline fusion); if it cannot happen, record why and drop the fallback's whole-program scan.
- **Test:** the repro as an E2E test (it must fail first), plus the existing bytes-fusion tests.
- **Done 2026-11-27: a real miscompile, pre-existing.** The fallback is reached only through the length-prefixed
  list encoder (`Reify.reifyMapBody` on a named item function from `BodyLookup`): the item body's lets are walked
  past, then its writes are compiled in the loop with the names unbound. Two item encoders both binding `w`
  encoded `[1, 2]` through `x + 100` as `[2, 4]` (the other function's `x * 2`). Fix: `Reify.inlineSpineLets`
  substitutes the item body's own spine lets before reifying it; `findLetInInlineBodies` is deleted. Tests:
  `test/elm-bytes/src/EncodeLetNameInTwoEncodersTest.elm` (failed first), `DecodeLetNameInTwoDecodersTest.elm`
  (decoders never reach the fallback; kept as a guard). `inlineSpineLets` was replaced 2026-12-10 by
  `Reify.letInNode`, which wraps each write in its let instead (plans/fused-encoder-item-bindings.md).

### 2.7 Two more O(n) `Dict.size` numberings

- `Compiler.GenerateJs.Mode` `addField` (the JS `ShortFieldNames`) numbered each new field name with `Dict.size` (quadratic in JS
  `--optimize` builds); `Monomorphize.RepresentationMeets` `Components` numbers new types the same way (test-only
  today). **Fix:** a counter beside each map, as §2.1. **Test:** output byte-identical; existing tests.
  **Done 2026-11-27** (both threaded through their folds).

---

## 3. Phase 1: a plain-key store, `Kv` (DONE 2026-11-27)

Done: `system-kernel-cpp/src/Kv.elm` (exposed), the API below plus `singleton`, `member`, `isEmpty`, `map`,
`fromList`; inline whitelist `Kv.get`, `member`, `insert`, `remove` (as SeqDict's: `update` is not whitelisted
there either). Tests: `test/eco-system/src/KvRandomizedTest.elm` and `KvCollisionTest.elm` (native),
`compiler/tests/Stage1/KvTest.elm` (JavaScript, in the stock-Elm test bundle). Workloads `kv-*` in
`examples/benchmarks` (`src/KvOps.elm`), against their `seqdict-*` twins, median ms, eco-js / eco-native:

| workload | SeqDict | Kv |
|---|---|---|
| int (200k) | 294 / 102 | 221 / 92 |
| string (130k) | 243 / 76 | 207 / 74 |
| tuple (150k) | 263 / 75 | 227 / 71 |
| custom (150k) | 308 / 91 | 269 / 85 |
| churn (300k) | 341 / 170 | 163 / 70 |
| update (300k) | 452 / 156 | 318 / 99 |
| intern (40k) | 1,423 / 317 | 1,763 / 335 |

`Kv` wins wherever SeqDict pays for its order array (churn 2.4x, update 1.6x natively) and by 4-10 % on plain
build-and-lookup natively; the intern workload is no faster (its cost is hashing whole type trees, the same in
both). The compiler's gain therefore comes from tables with removal and update traffic and from Phase 5's
canonical keys, not from swapping lookups alone. It hashes with `FNV.hash`, the kernel behind `Hash.hash`.

### 3.1 The structure

SeqDict's hash trie without the insertion-order index (the spike's `Hamt`/`PHamt`, E.5): a 32-way bitmap trie
over the 32-bit value hash, one slot array per branch (`Data` entry | `Sub` node), collision lists at full-hash
equality, **keyed by plain values** with each entry storing its key's hash.

Why this one (B.1, B.2, C.3): it ties or beats every alternative measured, with fresh or canonical keys; it is
1.5-2.5x faster per operation than `Data.HashMap` and `Dict String` on the compiler's shapes; CHAMP's split
arrays, Patricia, small-map front ends and sorted arrays gained nothing.

### 3.2 API

```elm
type Kv k v
empty  : Kv k v
get    : k -> Kv k v -> Maybe v
insert : k -> v -> Kv k v -> Kv k v
remove : k -> Kv k v -> Kv k v
update : k -> (Maybe v -> Maybe v) -> Kv k v -> Kv k v   -- one walk
size   : Kv k v -> Int                                     -- O(1), a stored count
foldl  : (k -> v -> b -> b) -> b -> Kv k v -> b            -- order unspecified
```

- No ordering, no structural equality (removal need not canonicalise), no `union`/`merge` family (SeqDict's
  job). `size` must be O(1): `Intern.entries` calls it after every interned node.
- `Kv` hashes every key itself with `Hash.hash` (inline `eco.hash`; typed chains for tuples and records,
  stored-hash loads for `Hashed` and interned keys) and settles hits with `==`. Callers never pass a hash (hashing
  rule 1): a key whose parts are canonical hashes in O(fields), and a canonical `Hashed` key in one load.
- **Where it lives:** eco/system, beside SeqDict, sharing its `JsArray2`/`Bitmap` primitives (decided
  2026-11-26). The compiler's Stage 1 (stock Elm) then needs it through the generated `src-stage1` copies, as for
  SeqDict.
- Inline whitelist: `get`, `insert`, `remove`, `update` (as SeqDict's wrappers are), so hash-once CSE applies.
- `foldl`'s order must not reach compiler output; callers that print or emit in table order sort first or
  keep their own order list (as TypeTable and the bytecode tables already do).

### 3.3 Supporting pieces

- **`Hashed` stays as it is** (`Hash.hash` of a `Hashed` = stored hash; `Hash.value` inline). Use it on the
  *parts* of hash-consed structures, not around whole keys (C.1).
- An interner hashes a new value twice (once to probe, once inside `Hash.hashed`). Reusing the probe's hash was
  measured at ~9 ns per new value, ~1-3 ns per probe at the compiler's 1-4 % miss rate (C.3); not worth exposing a
  hash-taking constructor (hashing rule 1).
- HashedDict / HashedSet stay: their value is the type-level guarantee that keys are `Hashed`, at SeqDict's
  speed (C.1). Keep `HashedSet.intern`/`lookup`, which return the stored canonical key.

### 3.4 Tests and benchmarks

- Unit tests in `test/eco-system`: randomized against `Dict`, collisions (constructed colliding Strings exist from
  the hash work), removal down to empty, O(1) `size`.
- Eco-only workloads in `examples/benchmarks` mirroring the seqdict-* ones, plus a `kv-intern` workload.

---

## 4. Phases 2-3: move the compiler's tables onto `Kv`

Numbers in the "A.1 #" column are Appendix A.1's, not the top-25 ranks; mock ns/op today → with `Kv` (B.2). Which
phase takes each row is the Work order's: the "Now" rows whose equality is already `==` in Phase 3, the
type-keyed rows in Phase 5.

**Phase 3-4 (keys are Strings or globals):**

| A.1 # | Table | Today | Change | Mock |
|---|---|---|---|---:|
| 9 | LSS member table `byKey` | `Dict String Int` | `Kv String Int` | 618 → ~290 |
| 11 | `specCountByGlobal`, `countByGlobal`, `nodeResolution`, `schemeMono`, `families` | `Dict String` | `Kv String` (until §5.2 removes the String keys) | 460 → ~213 |
| 10 | `toptNodes`, `lssSignatures`, `lssInProgress` | `Data.HashMap TOpt.Global` | `Kv TOpt.Global` (`Hash.hash` of the global; its name Strings are short, so better after §5.2/§5.3) | 185 → ~76-93 |
| 6, 7 | elm-mlir bytecode attribute/type and string tables | `Dict String Int` | out of this plan: elm-mlir cannot import eco/system; build each key once there | 322 / 302 |

**Phase 5, after §5.1 (keys are types: their hash must come from canonical children, hashing rule 4; spec-keyed tables on the spec form):**

| A.1 # | Table | Today | Change | Mock |
|---|---|---|---|---:|
| 1 | Mono hash-cons table (`IR/Mono/Intern`) | `Data.HashMap Canon MonoType` | `Kv` interner keyed by the canonical node | 623 → ~405 |
| 8 | Specialization registry `mapping` | `Data.HashMap SpecKey SpecId` | `Kv` keyed by (global, canonical type), or by ids (§5.2); `reverseMapping` stays an `Array` | 400 → ~227 |
| 14 | `callMemo`, `aliasMemo` | `Data.HashMap` | `Kv`, or `Array`s by type id | 157 → ~80-103 |
| 2 | `TypeTable.Builder` | `Data.HashMap (Can.Type Name) Int` | `Kv` once `Can.Type`s are hash-consed (§5.4), so `intern`/`ref` stop walking types | 287* → ~200 |

\* TypeTable's real cost today is higher than the mock's: the compiler walks the whole `Can.Type` per operation.

Left as they are: union-find stores (#3, #4: `Array` is best, B.2), scope maps and small per-unit maps (#12, #13,
#15: at most 1.2x, within noise; their defects are fixed in §2.2-2.3), `Dict` tables iterated in key order.
Today's type-keyed tables keep `Data.HashMap` and `MonoType`'s packed hash until §5.1 replaces both.

### 4.1 The hash-cons table first

- It is the hottest table (4.6 % of a self-compile) and the most reused. It moves to `Kv` as part of §5.1, when
  canonical types carry their `eco.hash`, so the measurement is not dominated by today's bucket scans.
- Optionally compare against an `Array`-backed chained hash table (the superseded plan's Track H) before
  committing to the `Kv` interner.
- Keep `Intern.entries` O(1) and `hashCons` returning the stored canonical value.

### 4.2 `Data.HashMap`

- Once every hot caller has moved, either retire `Data.HashMap` or reimplement it on `Kv` plus an order list for
  any caller that iterates in insertion order. Find those callers first (`HashMap.foldl`/`toList`/`values`).

---

## 5. Phases 4-5: interned values with dense ids

The large per-operation gains come from canonical keys and integer ids (C.2, C.3): a TypeTable-shaped lookup is
~200 ns with fresh keys, 34-46 ns with canonical keys, 28 ns keyed by id; a run-wide memo 47 ns as an `Array`
indexed by id.

### 5.1 Types (`MonoType`): one `eco.hash`, layout forms, dense ids

Replaces `MonoType`'s hand-written hashes (§2.5) under the hashing rules:

1. **Canonical types carry one `eco.hash`.** Hash each canonical `MonoType` in full with `Hash.hash`. The
   hash-cons table keeps **exact** `==` (`IR/Mono/Intern.elm` shares types by exact equality on purpose: Prune
   must still see an `MVar _ CNumber` to close it, MONO_028, and variable identity matters). So the spec
   equality is **not** the canonical node's `==`; it becomes a value of its own, as the layout key does (item
   2). For `Hash.hash` of a node to cost O(fields), a
   composite node's children must be canonical handles (`Hashed MonoType` or an interned handle) and its names
   shared `Hashed String`s (§5.3); otherwise `Hash.hash` walks the type (to the hash's bounds of 256 items and 16
   levels).
2. **The spec and layout keys become values of their own.** Give each canonical type a link to its **spec form**
   and its **layout form**, each interned as a canonical `MonoType` of its own, such that `==` on forms is
   exactly `eqKeySpec` / `eqKeyLayout` on the originals (`IR/Mono.elm`). The forms normalise leaves as
   `leafKeyTag` does: `MVar _ CNumber` as `MInt`, every `MVar _ CEcoValue` alike whatever its id, ⊤ whatever
   its provenance code; the spec form keeps annotations as `annoKeyEq` compares them (`LPartial` is **not**
   merged with `LSet` there, LSS_001; only `annoHash` and the comparable string merge them), the layout form
   also erases lambda sets. A form must be derived from the exact equalities, never from the hashes.
   Tables whose consumers read keys back (`Context.erasableOf`, `Monomorphize/Analysis.elm` `customTypes`,
   `EraseWrappers`, `KernelVisible`) must keep the first-inserted original type as the value beside the form
   key. Layout forms: the self-compile's 381,542 canonical types have **114,193 distinct layout forms** by a
   lambda-set-only erasure (D.1); the true count, with the leaf merges, is lower and is measured first. Intern that form once per distinct type, as a canonical `MonoType` of its own. Measured: the
   form count bounds the interning cost: at most one canonical node per distinct form (fewer, since a type that
   is already normal is its own form).
3. **Spec tables are keyed by the spec form and layout tables by the layout form, or by their interned ids.**
   Their hash is then `eco.hash` of the form and their equality plain `==`.
4. **Then delete** `mixHash`, `packHashes`, `hashBase`, `layoutHashOf`, `specHashOf`, `annoHash`, `eqKeyLayout`,
   `eqKeySpec`, and the hashes stored in composite nodes, plus `Eco.Hash.stringWithSeed`'s uses for type and
   global hashing; and the other hand-written hashes hashing rule 1 bans: `TOpt.globalHash` (`globalMixHash` and
   `Eco.Hash.string64`, the hash of `toptNodes` and `lssSignatures`), `Mono.globalHash`, `Store.elm`'s ground
   hashes, TypeTable's `hashT`/`mix`, and `Engine.AliasKey.hash`. (Those reached by Phase 4's global ids go
   there.)
5. **Dense ids:** give each canonical type a dense id at interning time, plus an `Array` from id to type. Re-key
   type-keyed memos (`aliasMemo`'s and `callMemo`'s type parts) as `Array`s or `Int`-keyed `Kv`s, and the
   registry by (global id, type id). Move the §4 type-keyed rows onto `Kv` here.

Design questions to settle before implementing:

- **Spec equality is not plain `==` today** and must not become the canonical node's `==` (item 1): the spec form
  carries it. Check every MONO_*/LSS_* invariant that names the keys, and test the forms against
  `eqKeySpec`/`eqKeyLayout` on the corpus (every pair the hash-cons table holds in one bucket) before any table
  moves.
- **Representation:** `MonoType` is used across the whole compiler; making composite children canonical handles
  changes its constructors' field types. Decide between `Hashed MonoType` children (enforcement by type, as
  `Hash.Hashed`) and an `Interned`-style handle with a dense id (E.2), and how much of the compiler builds
  `MonoType`s outside the interner today.
- **Cost:** `Hash.hash` of a custom-type node goes through the runtime walker: ~84 ns cold per node in the
  experiments (D.2), against a few arithmetic steps today; it is paid once per distinct type, at interning. A
  per-type hash chain would make it ~62 ns, ~8 % of an intern probe (D.2, §8); the walker's inline `resolveFast`
  ~77 ns (D.2). Both stay inside the compiler and runtime and expose nothing to Elm code.
- **Intern when a type is created, never at a lookup**: interning on arrival costs a fresh probe (~400 ns);
  reuse is where the gain is (311 ns interning per probe vs 45 ns canonical, in the TypeTable mock, C.3).

### 5.2 Globals

- Mint a dense id per `TOpt.Global` once, then key `toptNodes`, signatures, scheme memos, node resolution and the
  spec tallies by it (`Array` or `Int`-keyed `Kv`), removing the per-lookup `toComparableGlobal` String builds.
  (Carried over from the superseded `intern-hashtable-and-global-ids.md` Track G, steps G0-G3.)
- **Findings carried over** (from that plan's §1.5, as of 2026-09-30; line numbers drift, functions are named):
  - `TOpt.Global = Global ModuleName.Canonical Name` carries only Strings and no cached hash; `TOpt.globalHash`
    hashes the name on every probe. No global has an integer identity; every map keyed by an existing integer id
    (`MVarId`, `SpecId`, `LambdaId`, `ArrowId`, Point) is already a `Dict Int` or an `Array`.
  - Per translated global call: one `Env.annotations` lookup through `Data.Map` (`lookupAnnotation`), which
    rebuilds `TOpt.toComparableGlobal` (a 5-part String concat) and descends a `Dict String`; two `signatureFor`
    calls (`lssFastOk`, `instantiateLss`), each building the comparable key eagerly even on a memo hit (about
    10^6 String builds per run), then a HashMap probe; `declaredArityOf global 8` (`needsPapSlow`), one
    `toptNodes` probe per `Link` hop; on the fast path `cachedSchemeMono (TOpt.toComparableGlobal global)`,
    another String build and `Dict String` descent.
  - Per `enqueueSpecKeyed` (about 141 K per run): a 7-part `Mono.toComparableGlobal` build and a `Dict String`
    descent into `specCountByGlobal`. Per work item (about 43 K per run): a String build and a descent into
    `nodeResolution` (`resolveGlobalNode`).
  - Per walked call in inference (`applyCalleeAt`): another `Data.Map` annotation probe (`sigSourceTypeFor`), a
    dead comparable-key String build (bound and never read), and an `lssInProgress` probe.
  - Re-check all of these against the current tree before implementing.

### 5.3 Names

- Hash each distinct name once: names inside hash-consed nodes (custom-type homes and names, record field names)
  as shared `Hashed String`s. Measured equal to `Int` ids for hashing (38 vs 37 ns per node, against 65 for String
  names, D.2). Needed by §5.1 and by global hashing (`globalHash` hashes the definition name per call today,
  through `Eco.Hash.stringWithSeed` in `Mono.globalHash`, and through `Eco.Hash.string64` in `TOpt.globalHash`).

### 5.4 Type tables keyed by id

- With `Can.Type`s interned (or their hashes cached), TypeTable becomes a map from a type's global id to its
  module-local id: an `Int`-keyed `Kv` (28 ns in the mock, against ~200 with fresh keys, C.2).
- LSS member keys (`byKey`, #9) become structured ids (kind, global id, type id) instead of KB-long Strings.

### 5.5 Rules for the design

- One interner per program; two interners give equal but distinct canonical copies.
- Enforce canonical children by type where practical (constructors that take only interned children).
- Tables keyed by interned values use the id: `Array` when run-wide and dense, `Int`-keyed `Kv` when small or
  sparse; never a per-module `Array` over the whole id range (C.2).
- Do not combine the interner with a value table (measured +3 % at best, -11 % per module, C.2).
- Do not wrap a whole key in `Hashed`; it belongs on parts (C.1).
- Keep the handle small (an `Interned` wrapper costs ~11 ns per comparison over a bare canonical value, C.2).
- No global hidden intern table (a runtime weak table): it breaks the immutability rule, needs weak references in
  GC code covered by TLA+ models, and is single-threaded.

---

## 6. Measurement and gates

- **Per phase:** one cold self-compile under `benchmarks/fe-opt-loop.md` §2, recorded there (entry and summary
  row). **Per step:** the self-compile's out.mlir byte-identical to the previous step's (every step after Phase 0
  is output-neutral by design; a difference is a bug), checked with an untimed self-compile.
- **Hashing rule 5:** output byte-identical between native-built and JS-built stages (the bootstrap gate) after
  every step that changes a hash or moves a table onto `Kv`.
- **Phase 0 extras:** §2.5 records bucket statistics before §5.1 and after it, with the size-probe technique (E.5).
- **Targeted tests per step;** the full gate (`full`, `bootstrap`, `elm-tests`) once, at the end of the plan.
  Flag wall regressions of ~5 % or more.
- Elm-side tests for `Kv` in Phase 1; eco/system API changes need the docs synced.
- How the evidence in the appendices was produced, to repeat or extend it: E.5.

---

## 7. Not done, and why

Ruled out by the hashing rules (2026-11-26): hand-written hash mixers or packed hashes in Elm, a public
`Hash.mix`/`combine` primitive, a hash-taking `Kv` API (`getWithHash`) or `Hashed` constructor (`hashedWithHash`),
64-bit hashes (no exact 64-bit integers on JS; nothing to gain for tables that settle hits with `==`), a change of
hash algorithm (D.3).

Measured and rejected: CHAMP split arrays, Patricia beyond tiny maps, a small-map front end, sorted arrays (B.1);
frozen tables where keys are hashed per read (B.2); persistent open addressing (rejected on design); a combined
interner and table (C.2); an intrinsic for `Hash.hashed` alone, ~8 ns (D.2); unwrapping HashedDict, whose wrapper
is free, and whitelisting it for inlining (C.1); route C, node hashes computed in Elm (D.2; also ruled out by the
rules); SIMD or batched hashing, and prefetching in the walker (D.4).

---

## 8. Open investigations (not steps; pick up if a profile points at them)

- **Per-type hash chains (route B):** compiler-emitted hashing for custom types, a `case` on the constructor with
  fields at fixed offsets, computing exactly v5. Measured ~26 % on hashing and ~8 % on an intern probe (D.2), under
  the 15 % bar set for this plan; revisit if hashing grows as a share after the other changes.
- **The walker's inline `resolveFast` (route A):** -8 % on hashing (D.2), a one-line change; needs a re-audit row
  for the license-pinned `ValueHash.cpp`. Could ride along with §5.1.
- **GC cost of persistent tables:** ~28 % of an interner probe (C.4). How much is path-copying garbage, how much
  survivor copying of a growing table? Would a native trie with bulk-built nodes, or transient building inside one
  kernel call (`fromList`), change it?
- **The trie walk's cache misses:** ~23 % of a probe (C.4): a wider root, prefetching the next level, or keeping
  the hash and key pointer adjacent (CHAMP-style inline entries were no faster in Elm; a native layout might be).
- **Native kernel versions** of `Kv` and the interner: every number here is Elm on `JsArray2` intrinsics.
- **Memory per entry** for each structure, and peak RSS (not measured); **the JavaScript backend** for the
  containers (not measured; the hash was, D.3).
- **Key equality on hits:** ~8 % of a probe (C.4), generic `eqHelp`/`equalRespectingConstants`; a type-specialised
  or pointer-first fast path for canonical keys.
- **Short-String hashing in general:** a compiler-wide name table with cached hashes (the compiler's names are short
  Strings with no hash slot), relevant to `globalHash` and TypeTable's `hashName`.
- **Frozen tables for read-mostly tables** whose keys already carry hashes (layout maps, `toptNodes` after
  interning): reads were 2x Hamt's at 32k-1M entries (B.1).

---

## 9. References

- `plans/intern-hashtable-and-global-ids.md` (superseded by this plan), `plans/hashed-values-and-hash-consing.md`,
  `plans/seq-data-structures-performance.md`.
- `design_docs/theory/runtime/value-hash.md` (hash definitions), invariants HEAP_088, HEAP_089, CGEN_095, CSE_001;
  the MONO_*/LSS_* invariants that name the spec and layout keys (LSS_001 among them), to be amended by §5.1.

## 10. Survey: every key-value field in the compiler

Done 2026-11-26 to decide, field by field, where each table should go. Every row is in Appendix F.

**Method.** A script listed every record field, constructor argument and module-level value in `compiler/src` whose
type holds a container, resolving each module's import aliases (several modules import `Data.Map as Dict`) and
following the compiler's own container aliases (`SpecKeyMap`, `SpecMap`, `LayoutMap`, `LayoutSet`, `GlobalTypeEnv`,
...): 456 fields in 97 modules, plus 72 container-typed aliases (state that travels as function arguments, such as
the type checker's `Env`) and the four elm-mlir bytecode tables: **532 rows**. Seven reviewers then read each row's
build, read and write sites and tagged it (§10.1), estimated its size (Appendix A's measurements where it is one of
those structures), rated how hot it is and chose its best implementation from a fixed menu. A cold self-compile
profile with call stacks (2026-11-26, LSS report off; §10.3) checked the ranking.

### 10.1 Tags and menu

- Key: `int-dense-key` (Ints numbered densely from 0, or an Array indexed by position), `int-sparse-key`,
  `string-key`, `structure-key` (tuples, records, custom types, types); `hash-consed` (keys or values are canonical
  interned values).
- Size: `small` (under ~100 entries, or per scope / function / item), `large` (10^3 or more at once).
- Access: `build-read`, `read-mostly`, `read-write`.
- Order: `ordered-keys` (a consumer relies on sorted iteration: output, determinism, or an order-dependent fold),
  `ordered-insert` (relies on insertion order), `unordered`. Every `ordered-*` tag cites its consumer.
- Hot: 3 = per node / type variable / emitted op (millions of operations); 2 = per specialization / definition /
  call site (10^4-10^5); 1 = per module or phase; 0 = reports, debugging, tests, configuration.
- Best: `keep`, `Kv`, `KvSet` (`Kv k ()`), `Kv-by-id` (an Int-keyed `Kv` on a dense id the key can carry),
  `Array-by-id`, `SeqDict`, `Dict` (sorted order used), `BitSet`, `remove` (write-only or derivable), `fix-access`
  (the container is right, the access pattern is the cost).

### 10.2 Totals

| Best | Rows | | Hot | Rows | | Tag | Rows |
|---|---:|---|---|---:|---|---|---:|
| keep | 414 | | 3 | 39 | | small | 426 |
| Kv | 38 | | 2 | 154 | | unordered | 342 |
| Kv-by-id | 31 | | 1 | 155 | | build-read | 292 |
| fix-access | 19 | | 0 | 184 | | string-key | 277 |
| remove | 12 | | | | | read-write | 225 |
| KvSet | 7 | | | | | ordered-keys | 180 |
| Array-by-id | 5 | | | | | structure-key | 109 |
| Dict | 4 | | | | | large | 106 |
| BitSet | 2 | | | | | int-sparse-key / int-dense-key | 84 / 69 |
| | | | | | | hash-consed / read-mostly / ordered-insert | 28 / 15 / 10 |

Most of the compiler's maps are small, per scope or cold (the build driver, package handling, docs, the erased/JS
path, the non-default substitution engine, report-only censuses), and stay as they are: 414 `keep`. 97 rows are hot
(2-3) with a change to make.

### 10.3 Where a self-compile's map time goes

Cold self-compile, 2026-11-26 (85.7 s wall under `perf`): 23.3 % of samples have a container operation on the stack.
By container family (outermost container frame): `Data.Map` 5.7 %, `Dict.foldl` 4.8 % (mostly callback work),
`Data.HashMap` 3.3 %, `Dict.get` 2.4 %, `Dict.insert` 1.9 %, `Array.get` 1.0 %, `Dict.map` 0.9 %, `Dict.size` 0.8 %.
By the compiler function driving the container operation:

| Share | Function | Structure (row) |
|---:|---|---|
| 4.11 % | `IR.Typed.Optimized.internTypesFromLocalGraph` | TypeTable.Builder (#2) |
| 3.38 % | `IR.Mono.Intern.probe` | the hash-cons table (#1) |
| 1.30 % | `IR.Typed.TypeTable.hashT` | TypeTable's per-op type hash (#2) |
| 1.12 % | `PreMono.AssignMVarIds.rewriteNodes` | `rootEnv` / `arrowRootEnv` |
| 0.81 % | `Solver.Engine.lambdaMemberLayoutQualified` | `families` (§2.1) |
| 0.62 % | `Type.Type.rememberCanType` | `NameState.canMemo` |
| 0.58 % | `Type.SolverRoots.stampArrowRoots` | (a `Dict.map` per root stamp) |
| 0.39 % / 0.28 % | elm-mlir `AttrType.collectDictContents` / `StringTable.collectOp` | `attrKeys` / `strings` (#6, #7) |
| 0.35 % / 0.19 % / 0.19 % | `Type.UnionFind.getS` / `reprS` / `IORef.modifyIORefMVector` | the point store and rank pools (#3) |
| 0.34 % | `Type.Unify.unifyRecord` | record field maps (sorted, keep) |
| 0.31 % / 0.26 % / 0.15 % | `Analysis.collectCustomTypesFromMonoType` / `LssInfer.canTypeMentionsArrow` / `Translate.canTypeHasArrow` | record-field folds over types |
| 0.23 % / 0.11 % / 0.08 % | `Intern.widenSets` / `Mono.widenSets` / `Intern.putWiden` | the widen memo (#1) |
| 0.11 % | `Registry.getOrCreateSpecIdKeyed` | registry `mapping` (#8) |

### 10.4 The top 25, in order

Phase numbers are the Work order's.

| Rank | Structure (Appendix F rows) | Today | Best | Phase | Evidence |
|---:|---|---|---|---|---|
| 1 | Hash-cons table `IR.Mono.Intern` (`Intern`, `ReadOnly`, widen memo) | `Data.HashMap` | `Kv` interner after `eco.hash` of canonical types | 5 (§5.1) | 3.4-4.6 % of samples; mock 623 → ~405 ns; 51 % shared buckets today |
| 2 | `TypeTable.Builder` / frozen `TypeTable` | `Data.HashMap (Can.Type Name) Int` | `Kv` on hash-consed `Can.Type` (or a cached hash), then id → local id | 3 (§5.4) | 4.1 % + 1.3 % hash walk |
| 3 | `Data.Map` (`Dict.D`) and `Data.Set` (`EverySet`) users: `AnnotationsByGlobal`, `GlobalTypeEnv`, solver `Env.annotations`, `PackageTypedArtifacts.typeEnv`, `MergedTypedData` | projection String built per op + `Dict String` | **stay sorted** (folds thread MVar ids, set TypeTable ids, are encoded sorted, and are `union`ed: `AssignMVarIds.elm` ~398, `Optimized.elm` ~643/~2074, `GraphAssembly.elm` ~154/~213, `TypeEnv.elm` ~121); remove the per-lookup key String build only | 2 | `Data.Map` 5.7 % of samples |
| 4 | `AssignMVarIds` `rootEnv`, `arrowRootEnv` | `Dict (String, Int)` | `Kv`, or per-module Int tables | 2 | 1.1 % (`rewriteNodes`), per type-variable occurrence |
| 5 | LSS `families` | `Dict String Int` + O(n) `size` | counter (§2.1, done), then `Kv` | 0, 3 | 0.81 % |
| 6 | Type checker `NameState.canMemo` | `Dict Int` | `Kv-by-id` (Int `Kv`) | 2 | 0.62 % (`rememberCanType`) |
| 7 | Type checker scope `Env`, canonicalize `env.vars` | full rebuild per scope | fold the new names in (§2.2) | 0 | 2.4M + 4.5M steps |
| 8 | elm-mlir `attrKeys`, `typeKeys`, `strings` | `Dict String Int`, key String rebuilt per lookup | build each key once (in `the-sett/elm-mlir`; it cannot use `Kv`) | out of plan | 0.94 % + 0.42 % (A.1), 0.67 % here |
| 9 | Registry `mapping` (`SpecKeyMap`, `specKeyEq`), `countByGlobal`; other `SpecKeyMap` users | `Data.HashMap` / `Dict String` | `countByGlobal`: `Kv`, then by global id; `mapping` and `SpecKeyMap`s: `Kv` on the spec form | 3, 4, 5 | mock 1.76-2.16x |
| 10 | `EraseWrappers` `EraseMemo` | `Data.HashMap` | `Kv`, later `Array-by-id` on type ids | 2, 3 | per composite type in every rewritten node |
| 11 | `S.specParent` | `Dict Int` walked per created spec | `Array-by-id` (SpecId) | 3 | ~3-4x per hop on the ancestor walk |
| 12 | `LssMemberTable` `byKey` | `Dict String Int` (71,043) | `Kv String Int`, later structured ids | 2, 3 | mock 618 → ~290 ns |
| 13 | `LssMemberTable` `provisionalStandalone`, `sources`, `lambdaQualified`, `familyOf`, `rootLamOf`, `firstMint`; `specWidenedKeys`; `Env.lambdaFreeLocals` | `Dict Int` / `Dict (Int, Int)` | `Kv-by-id` / `Array-by-id` | 2 | per member of every set read back; per lambda mint |
| 14 | `Env.superStatic`, `S.superTable`, `AssignMVarIds.superVars` | `Dict Int` | `Kv-by-id` | 2 | per fresh type variable loaded |
| 15 | `Env.toptNodes`, `S.lssSignatures` | `Data.HashMap TOpt.Global` | `Kv`, later `Array` by global id | 2, 3 | mock 185 → ~76-93 ns |
| 16 | `S.specCountByGlobal`, `S.nodeResolution`, `MonoMemo.schemeMono`, `aliasMemo`; `callMemo` (a `SpecKeyMap`: `eqKeySpec`, and hits return the stored types) | `Dict String` / `Data.HashMap` | `Kv`, later by ids; `callMemo` in Phase 5 on the spec form | 3, 4; 5 | mock 1.5-2.2x; String key per call |
| 17 | `InlineSimplify` `inlineCandidates`, `specArities`, `loopifiables`; `CallGraph.isRecursive` | `Dict Int` on dense SpecIds | `Array-by-id` (`BitSet` for the set) | 2 | read per call site per fixpoint round; ~3.7x |
| 18 | `LayoutMap` family: `ctorShapes` (graph, `TypeRegistry`, `SretEnv`), `typeIds`, `printShapes`, `nullable`, `tagged`, `erasedKeys` | `Data.HashMap` on a 42 %-colliding layout hash | `Kv-by-id` on layout-form ids | 5 (§5.1) | per constructor op / emitted type; `NullableMaybe` candidate order must be preserved |
| 19 | `GenerateMlir.Context.definedSsaVars`, `decoderExprs` | write-mostly sets/maps | remove (§2.3) / write only when fusion needs it | 0, 1 | ~344k + ~10^5 inserts |
| 20 | Report-only tallies collected with reporting off: `InlineSimplify` `inlinedByCallee`, `inlineSourceSites`; `AbiCloningStats` (6 fields); `LssStats.kernelMissHist`; `AliasForward.byTarget`, `EtaExpand.byName`, `notCheapByName`; `lamLabels` | built per event, read only by reports | gate on the report flag / remove | 1 | String builds + Dict updates per inline / site |
| 21 | Write-only structures: `LocalOpt.Typed.Names` `fields` and the typed graphs' field counts; `NodeIdState.syntheticExprIds`; `InlineSimplify.RewriteCtx.whitelist` | built, never read on the native path | remove | 1 | per field access / per synthetic expression |
| 22 | `LocalOpt.Typed.Names` `deps` / `Tracker` | `Data.Set` on `toComparableGlobal` Strings | a `Kv TOpt.Global ()` set while tracking, converted to the sorted `EverySet` the node stores (it is encoded and traversed, `Optimized.elm` ~593-602); the set type is not named `KvSet` (taken) | 3 | String build per global reference |
| 23 | `PreMono.EtaExpand.Gate` `arity` / `cost` / `ctors`; `AliasForward.Ctx.aliases` | `Dict String` with a String built per lookup | one merged `Kv` on the global | 2 | ~2.2x + no String per call site |
| 24 | `Core.StringTable` `strToIdx` | `Dict String Int` | `Kv String Int` (numbering stays sorted) | 2 | one get per string written to an artifact |
| 25 | Codegen per-spec tables `ctorBySpec`, `sretPromoted`, `nullConsBySpec`, `nullWordBySpec`, `constThunkBySpec`, `constCtorBySpec` | `Dict Int` | `Kv-by-id`, the four arity-0 tables merged into one | 2 | probed per call site / arity-0 reference |

### 10.5 Defects the survey found (added to Phase 0 where they are bugs)

- **`GenerateMlir.Expr.findLetInInlineBodies`** (`Expr.elm`, ~2879): for a variable of a fused bytes codec not in
  scope, it scans every inlinable body in the program in SpecId order and takes the first `let` with that name, which
  can be a binding from an unrelated function (a likely miscompile) and costs a whole-program walk per lookup (§2.6).
- **`Compiler.GenerateJs.Mode` `addField`** (JS `ShortFieldNames`) numbered each field name with an O(n) `Dict.size` (quadratic in
  JS `--optimize` builds), the §2.1 defect again (§2.7).
- **`Monomorphize.RepresentationMeets` `Components`** (test-only) numbers new types with an O(n) `Dict.size` (§2.7).
- **Order hazards for moving tables off `Data.HashMap`** (insertion-ordered today): `SpecMap` instance lists decide
  the `$N` names (`Solver/Translate.elm` ~6565) and `MonoOpt/Cse.elm` threads a counter through `specMapFoldl`;
  `NullableMaybe` builds its null-word candidate list in `ctorShapes` order (`NullableMaybe.elm` ~417, ~196-206); the
  solver's `NumberMultiEntry.instances` order feeds instance ordinals (`Translate.elm` ~4617, ~4702). These must keep
  their order (SeqDict, or sort before folding) when they move.
- **More order hazards (review, 2026-11-27):** `ctorShapes` gets its insertion order from a `layoutMapFoldl` over
  `customTypes` (`Monomorphize/Analysis.elm` ~577), so `NullableMaybe`'s order depends on `customTypes`' order
  too; `Monomorphize.elm` ~2978 reports the first matching `lssSignatures` entry in fold order (report only).
  Every `layoutMapFoldl` / `specMapFoldl` consumer is to be listed and checked before its table moves
  (TaggedUnions, EraseWrappers, KernelVisible, `Pipeline/Steps.elm` ~563/~573 among them).
- **Must stay sorted:** the type checker's `CLet` header, `RecordN` fields and Unify's record structures (point
  numbering and sorted merges), `taken` names (they reach serialized `Can.Forall`), `MRecord` / `TRecord` fields,
  `Context.kernelDecls`, the eco/system manager registrations, the PreMono passes' graph traversal, every `Dict`
  encoded into an artifact or printed. `psplitPromoted`'s fixpoint compares maps with `==`, which `Kv` does not
  support.
- **Naming:** `Compiler.MonoOpt.KernelVisible` already defines a type `KvSet`; the new set type needs another name.

---

## 11. Implementation-ready steps

Lowered 2026-11-27 from §§2-5 and §10 against the tree of that day (line numbers drift; the function names are
what to look for). Each step lists where, what, why it is output-neutral, its test and its traps. **Identity check
("fixed point")** for every step: the previous step's compiler and the new compiler each build the *same* (new)
compiler source; the two out.mlir files must be byte-identical (an untimed self-compile in
`build/compiler/build-kernel`, never while a bootstrap is running).

### 11.2 Phase 2 steps

Verified against the tree on 2026-11-27. Line numbers are today's; they drift, so the function names are what to look for.

**Common gate for every step ("fixed point").** Every step is output-neutral, so each one gets an untimed fixed-point check (`benchmarks/fe-opt-loop.md` §2, one run): the previous compiler builds the new source into `ecoN.mlir`, `eco-boot-native` lowers it, the new compiler builds the same source, and `cmp` of the two out.mlir files must show them identical. Each step also runs the tests it names (elm-test-rs filtered to the module). Steps 2.10 and 2.13 also need a `bootstrap` (hashing rule 5). The full gate runs once, at the end of the plan.

**Report flags that exist today:** `Config.InlineConfig.report` (`inline.report`), `ecoConfig.mono.lss.report` (`s.env.lss.report` inside the solver), `mono.lss.stamp.census` (AbiCloning `census`), `cse.report`. All of them default to `False` (`Compiler/Config.elm` ~399, ~590, ~600).

---

**2.1 Delete `InlineSimplify.RewriteCtx.whitelist` (write-only)**
- **Where:** `Compiler/MonoOpt/InlineSimplify.elm`: the field at :1636 and its only write at :2830 (`whitelist = effectiveWhitelist`).
- **Change:** delete the field and the write. Keep `effectiveWhitelist`, because the candidate filter in `initRewriteCtx` reads it (:2735).
- **Why output-neutral:** no code reads `ctx.whitelist` (grep finds none in src or tests).
- **Test:** the compiler builds; `InlineSimplifyWhitelistTest`; fixed point.
- **Traps:** the saving is close to zero. This is a cleanup only.

**2.2 `LssInfer.signatureFor`: stop building the key String eagerly**
- **Where:** `Compiler/Monomorphize/Solver/LssInfer.elm` :124-138. `gkey = TOpt.toComparableGlobal global` is bound at the top. Its only read is the `EngineBug` message on the re-entry crash path (:138).
- **Change:** move the `toComparableGlobal` call into that crash branch. Check the rest of `signatureFor` for other `gkey` reads first (there are none today).
- **Why output-neutral:** the String is only used in a crash message. Elm is strict, so today it is built on every call, memo hits included. Plan §5.2 counts about 10^6 of these builds per run (`lssFastOk`, `instantiateLss`, `applyCalleeAt`). Of all #3's "per-op String builds", this is the one where the key truly was not needed.
- **Test:** LSS solver tests (`tests/Compiler/Monomorphize/Solver/*`); fixed point.
- **Traps:** none.

**2.3 `lamLabels` → a count (#20)**
- **Where:** `Compiler/PreMono/AssignMVarIds.elm` (field :88, inserts :147 in `freshLamId` and :167 in `mintLamId`, init :260). `Compiler/Monomorphize/Solver/Engine.elm` :1888 (`Env.lamLabels`). `Compiler/Monomorphize/Solver/Monomorphize.elm` :3526 (copy into the env) and :1392 (`Dict.size sFinal.env.lamLabels`, the only reader, in `renderLssReport`).
- **Change:** delete `lamLabels` from `GlobalMVarState` and from `Env`. In the env initialiser at :3526, add `lambdaTotal = Id.toComparable mvarState.nextLam - Id.toComparable TypeIds.firstSrcLambdaId`, exactly as `arrowTotal` is computed next to it. The report then prints `env.lambdaTotal`. Update the docstrings (AssignMVarIds :69, :128, :154; Engine :1872).
- **Why output-neutral:** every value in the table is `""`. Ids are drawn only through `freshLamId`/`mintLamId`, which insert `nextLam` and then advance it, so the keys are consecutive from `firstSrcLambdaId` and the size equals the difference. Only the report reads it.
- **Test:** the LSS report's lambda count must stay the same. Run any `Pipeline.runSolverMonoWithReport` fixture (e.g. `LayoutQualTest`) before and after, and add an assertion on the lambda-count label to one such test. Fixed point.
- **Traps:** `mintLamId` has no caller today. If one is added later, the formula still holds, because it uses the same supply.

**2.4 Gate `LssStats.kernelMissHist` on `lss.report` (#20)**
- **Where:** `Compiler/Monomorphize/Solver/Translate.elm` :2064 `recordKernelMiss` (called from `devirtKernelTarget` :2058). The only reader is `Monomorphize.elm` :1452-1460 (`kernelMissLine`, inside `renderLssReport`, which runs only `if lssConfig.report`, :181).
- **Change:** at the top of the function, `if not s.env.lss.report then s else …`. This follows the pattern in `Engine.elm` :1326 and nearby. Fix the docstrings (Engine :296 says dictionaries are report-only; this one now really is).
- **Why output-neutral:** the table is read only by the report. `devirtKernelTarget` returns `Nothing` either way.
- **Test:** a new case in an existing `runSolverMonoWithReport` test module: a program that calls a kernel not on the `KernelFacts` direct-call list must still show `kernel whitelist misses: <home.name>=…` with the report on. Fixed point.
- **Traps:** with the report off the table is now always empty. Nothing else may start reading it.

**2.5 Gate MonoOpt `InlineSimplify` `inlinedByCallee` / `inlineSourceSites` on `inline.report` (#20)**
- **Where:** `Compiler/MonoOpt/InlineSimplify.elm`: `recordInline` :1925-1947 and `recordInlineAt` :1895-1918 (call sites :5215, :5269, :5294, :5313). The readers are only in `Builder/Generate.elm` `renderInlineReportWith` (:1438, :1456, :1557, :1559), which `pruneAndReportInline` (:1085) calls only under `ecoConfig.inline.report`.
- **Change:** rename `RewriteCtx.reshapeCensusOn` (:1632, set from `inlineConfig.report` at :2826) to `reportOn` and update its comment. In `recordInline`, keep `inlineCount + 1` and `inlineCountThisFunction + 1` unconditional. Build `calleeKey` and update `inlinedByCallee` only `if ctx.reportOn`. `recordInlineAt` returns `recordInline specId ctx0` unchanged when the report is off. Update the `Metrics` docstring (:106-112): both maps are "filled only with `report` on".
- **Why output-neutral:** the maps are never read outside the report. `inlineCount` and the per-function budget, which do affect decisions, stay unconditional.
- **Test:** `InlineSimplifyTest` (MonoOpt): add a case that runs `optimize` with `report = True` and expects `inlinedByCallee` to be non-empty, and with `report = False` expects it to be empty, `inlineCount` to be unchanged and the graph to be `==` the report-on graph. Fixed point.
- **Traps:** `Builder/Generate.elm` :1289 reads the *PreMono* inliner's `inlinedByCallee`, a different module (see Dropped items). Keep `inlineCountThisFunction` outside the gate, or `maxInlinesPerFunction` changes the output.

**2.6 Gate the six `AbiCloningStats` report tallies on `lss.report` (#20)**
- **Where:** `Compiler/MonoOpt/AbiCloning.elm`:
  - writes: `declineByMember` and `memberReps` at :1511-1512 (the Decline branch); `multiSetMembers`, `memberReps` and `multiSetSiteHist` at :1630-1647 (`stampUnresolvedCall`, `LSet`); `topSiteShapes` at :1663 (`LTop`); `varSiteShapes` at :1686 (`LVar`).
  - readers: only `Builder/Generate.elm` `abiCensusLines` :1857-1890, printed inside `if lssReport` (:1760, :1804), where `lssReport = ecoConfig.mono.lss.report`.
- **Change:**
  - Add `report : Bool` to the pass's ctx record (beside `census`, :698) and a parameter to `abiCloningPass` (:714): `abiCloningPass : Bool -> Bool -> MonoGraph -> …` (census, report), or a `{ census, report }` record.
  - Thread it from `GlobalOptimize.globalOptimizeWithStats` (:196, :205) and `Pipeline/Steps.elm` `globalOptCore` :864 (`ecoConfig.mono.lss.report`).
  - Wrap each of the six writes in `if ctx.report`. In the `LSet` branch, skip the whole `statsMembers` fold when it is off. Keep `noteMultiSite` (census-gated already) and `bumpHost` unchanged.
  - Update the docstring at :128-141 ("Always collected as well" becomes "collected under `report`").
- **Why output-neutral:** no stamping decision reads these fields. The test files read only the plain counters.
- **Test:** update the four test callers (`AbiCloningPapFastPassTest` :532, `AbiCloningFlatPeelPassTest` :254, `AbiCloningFenceTest` :236, `PostSettleDevirtTest`) to pass `report = True`. Add one case to `AbiCloningFenceTest` checking that with `report = False` the six maps are empty and every Int counter equals the report-on run. Fixed point.
- **Traps:** do not gate on `census`. The census flag (`stamp.census`) is not what prints these six tables (`lss.report` does), and gating on it would empty the `lss census` lines of a plain `ECO_MONO_LSS_REPORT=1` run.

**2.7 Gate the PreMono tallies `AliasForward.byTarget`, `EtaExpand.byName`/`notCheapByName` (and the Strings they need) on `inline.report` (#20)**
- **Where:**
  - `Compiler/PreMono/AliasForward.elm`: `forwardedCall` :844-858, `forwardedKernelCall` :863-877, `forwardedValue` :882-895 (each one `tally`s a built String).
  - `Compiler/PreMono/EtaExpand.elm`:
    - `byName` at :544 and :978, `notCheapByName` at :479 and :954;
    - the attribution Strings: `who = TOpt.toComparableGlobal g`, set per node in `rewriteGraph` :283, and `calleeName` :1954-1966, called per call at :870.
  - readers: only `Builder/Generate.elm` `renderPreAliasForwardReport` / `renderPreEtaReport` (:1114, :1169, :1176), written through `writeReport`, which checks `ecoConfig.inline.report` (:877-883). Both `run`s already receive `cfg : Config.InlineConfig` (`Steps.elm` :195, :206).
- **Change:**
  - Add `reportOn : Bool` to both `Ctx` records (AliasForward :308, EtaExpand :187), set from `cfg.report` in `run`.
  - AliasForward: `tally` only when `ctx.reportOn`. `depsAdd` and the plain counters stay unconditional.
  - EtaExpand: in `rewriteGraph`, `who = if c.reportOn then TOpt.toComparableGlobal g else ""`. Make the four tallies conditional.
  - Split `calleeName` into `isNamedCallee : Expr -> Bool`, which decides whether arguments are expanded at :870, and the label, built only `if ctx.reportOn` (pass `""` otherwise).
- **Why output-neutral:** `who` and `callee` are read only by the tallies (`who` at :479/:544; `callee` at :954/:978). Whether expansion happens still depends only on whether the head is a global, cycle or kernel. The rewritten graph does not change.
- **Test:**
  - `AliasForwardTest`: one new case where `afwdConfig` with `report = True` gives a non-empty `byTarget` and with `report = False` an empty one, all other metrics and the graph being equal. (The test docstring at :81 lists `byTarget` as untested; update it.)
  - `EtaExpandTest`: the same for `byName`.
  - Fixed point.
- **Traps:** do not delete `calleeName`'s `Nothing` case for other heads: it is the "no expansion" decision for locals and lambdas. The cycle-member `who = name` at :379/:389 builds no String and can stay.

**2.8 `NodeIdState.syntheticExprIds`: record only when asked (#21, reshaped)**
- **Finding:** this is not write-only. `tests/TestLogic/Type/PostSolve/PostSolveNoSyntheticHolesTest` reads it through `constrainWithIdsDetailed` (`CompileThroughPostSolve.elm` :175). Production calls only `constrainWithIds` (`Compile.elm` :317), which drops it.
- **Where:** `Compiler/Type/State/IO.elm` :209-226 (type and `emptyNodeIds`), `Compiler/Type/Constrain/Typed/NodeIds.elm` :104-119 (`emptyNodeIdState`, `erasedNodeIdState`) and :150-158 (`recordSyntheticExprVar`), `Compiler/Monomorphize/Solver/Engine.elm` :2846-2850 (literal), `Compiler/Type/Constrain/Typed/Module.elm` :55-77.
- **Change:**
  - Add `trackSynthetic : Bool` to `NodeIdState`. It is `False` in all three literals, so `emptyNodeIdState` has it `False`.
  - `recordSyntheticExprVar` inserts into `syntheticExprIds` only when `state.trackSynthetic`; `mapping` is set unconditionally.
  - `constrainWithIds` calls `constrainWithIdsDetailedFrom NodeIds.emptyNodeIdState` directly.
  - `constrainWithIdsDetailed` starts from `{ NodeIds.emptyNodeIdState | trackSynthetic = True }`.
- **Why output-neutral:** nothing in production reads the set. The variable recorded in `mapping` does not change.
- **Test:** `PostSolveNoSyntheticHolesTest` must still fail on an orphan placeholder. Run it, plus `DeepSpineStackSafetyTest`; fixed point.
- **Traps:** `erasedNodeIdState` (`recording = False`) never reaches this function, so it needs no change beyond the new field.

**2.9 Remove the typed path's record-field counts (#21)**
- **Finding:** these really are write-only.
  - They are built in `Compiler/LocalOpt/Typed/Names.elm` (`registerField` :287, `registerFieldDict` :297, `registerFieldList` :327; the `fields` part of the tracker :114-123; `run` :140 returns `(deps, fields, value)`).
  - They are merged in `LocalOpt/Typed/Module.elm` (`addRecordCtorField` :373/:385, `mergeFieldCounts` :493, :621, :808), unioned in `Builder/GraphAssembly.elm` :153/:212, and carried through `TOpt.GlobalGraph`'s second argument and `LocalGraphData.fields` (`IR/Typed/Optimized.elm` :534, :547).
  - They are never encoded: decoded graphs hold `Dict.empty` (:67, :128). No reader exists. The JS backend uses the erased `Opt` graph and `LocalOpt/Erased/Names`, which is separate and keeps its own `fields`. **The typed counts reach neither the JS backend nor any artifact.**
- **Change:** in two commits.
  - (a) Make the three `registerField*` functions return `pure value`. Drop `fields` from the tracker record and from `run` (it returns `(deps, value)`), and fix its callers in `Module.elm` and `Port.elm`. Delete `addRecordCtorField` and `mergeFieldCounts`, and leave `LocalGraphData.fields = Dict.empty`.
  - (b) Optionally, delete the field from `LocalGraphData` and from the `GlobalGraph` constructor. That means editing every 5-ary pattern: AliasForward :373/:387, PreMono InlineSimplify :1186, TypedDebugValues :103/:117, EtaExpand :275/:293, AssignMVarIds :253/:278, EntryPrep :142, GraphAssembly :150/:170, `emptyGlobalGraph`, the encoder and decoder, and the tests `PackageCompilation.elm` :599/:603, `TestPipeline.elm` :1319 and `BinopSchemeTypeLeakTest.elm` :145.
- **Why output-neutral:** the counts are never read and never serialized, so `.ecot`/typed artifacts are unchanged. Check by `cmp`-ing one module's typed artifact before and after.
- **Test:** `tests/Compiler/LocalOpt/Typed/*`, `PortUnitCoverageTest`; fixed point; plus the artifact `cmp`.
- **Traps:** do not touch `Compiler/LocalOpt/Erased/Names.elm` or `Opt.GlobalGraph`'s fields: JS field shortening reads those.

**2.10 Cse `unbind`: skip the rebuild when nothing is removed**
- **Where:** `Compiler/MonoOpt/Cse.elm` :617-620. It is called per binder from `bodyAliases` (:626-648) and from `collect` (:725, :738). CSE runs by default in `HashOnly` mode (`hashMerge = True`), so this code is on the default path.
- **Change:** `unbind x aliases = if Dict.isEmpty aliases || not (Dict.member x aliases || dictAny (\_ ( root, _ ) -> root == x) aliases) then aliases else Dict.filter …`. Write `dictAny` as a `Dict.foldl` with no allocation.
- **Why output-neutral:** it returns an equal Dict. Elm Dicts are values, and the key order is the same.
- **Test:** `CseTest`; fixed point.
- **Traps:** the maps hold 0-10 entries, so expect about 0 on wall. Ship it as a deletion-class change.

**2.11 `Data.Map`: reuse the stored projected key in whole-map rewrites (#3)**
- **Where:**
  - Six folds rebuild a `Data.Map` of every node or annotation, inserting each entry with a freshly built `TOpt.toComparableGlobal`: AliasForward `rewriteGraph` :382, EtaExpand `rewriteGraph` :288, PreMono InlineSimplify `rewriteGraph` :1211, TypedDebugValues `run` :112, AssignMVarIds `rewriteAnnotationsByGlobal` :409 and `rewriteNodes` :493. About 14k entries each.
  - AssignMVarIds also looks up `allSchemeRoots` under the same projection inside both folds (:403, :478).
- **Change:**
  - Add to `Data/Map.elm` `mapAccumL : (comparable -> k -> a -> s -> ( b, s )) -> s -> Dict comparable k a -> ( Dict comparable k b, s )`, implemented as `Dict.foldl (\c ( k, a ) ( d, s ) -> let ( b, s1 ) = f c k a s in ( Dict.insert c ( k, b ) d, s1 )) ( Dict.empty, s0 )`.
  - Add `getProjected : comparable -> Dict comparable k v -> Maybe v`.
  - Rewrite the six folds with `mapAccumL`. In AssignMVarIds, use `getProjected c allSchemeRoots`.
- **Why output-neutral:** this is the same ascending fold and the same insertion sequence into an empty Dict, so the tree and the order are identical. This keeps the hazards in §10.4 #3 (MVar ids threaded in key order). The maps stay sorted.
- **Test:** add `tests/Data/MapTest.elm`. It checks, on a fuzzed key list, that `mapAccumL` agrees with a foldl+insert reference (same `toList`, same final state, same visiting order) and that `getProjected (proj k) == get proj k`. Also run the PreMono tests; fixed point.
- **Traps:**
  - `getProjected` is correct only when both maps use the **same** projection. `allSchemeRoots` and `annotations`/`nodes` all use `toComparableGlobal`; say so in a comment at each use.
  - Leave the hot per-call lookups (`lookupAnnotation`, `sigSourceTypeFor`, `lookupUnion`) alone: no key is at hand there (see Dropped items).

**2.12 AbiCloning: build `siteFingerprint` only when a site misses**
- **Finding:** the survey row (Appendix F) is wrong about order. `resolvePapSuffix` (:2360) scans `List.concat (Dict.values buckets)`, so the bucket **key order** decides which group a PAP match stamps. The `Dict String` must keep its String keys. Per site there is no repeated build to remove (`flattenedResolution` and `resolveStagedFirstStage` fingerprint different types).
- **Where:** `resolveRepresentative` :2162-2186 (exact path, :2181), `resolveInGroups` :2192-2213.
- **Change:**
  - On the exact path, first scan `List.concat (Dict.values memberInfo.buckets)` with `resolveInGroups`'s match predicate.
  - On the first group that matches, apply the same `charFree`/`unanimous`/`fpUnanimous` verdicts.
  - Only if none matches, compute `siteFingerprint fargs fret` and call `resolvePapSuffix` with `bumpShapeBucketMiss` if the key is absent or `bumpShapeLayout` if it is present. That keeps the counters exact.
  - Keep `:2223` and `:2315` as they are.
- **Why output-neutral:** `eqLayout a b` implies `shallowLayoutKey d a == shallowLayoutKey d b`. That holds because `shallowLayoutKey` reads only constructors, arities, record field names and custom-type names, and `eqLayout` requires all of them to be equal (`Mono.elm` :2266-2357, `eqFieldsBy` :754). Each group sits in the bucket of its representative's key. So every group that matches exactly is in the site's bucket, in the same relative order, and the first match is unchanged.
- **Test:** **first** add a property test in `tests/Compiler/IR/MonoTest` (or the existing Mono test module): over generated `MonoType` pairs, if `eqLayout a b` then the keys at depth 4 are equal (it guards the lemma). Then run the AbiCloning tests; fixed point.
- **Traps:**
  - If the lemma test ever fails (say, a future `shallowLayoutKey` change), this step must be reverted.
  - Measure it with `--stats`. If GlobalOpt time does not move, keep the code as it is (an optional step).

**2.13 EtaExpand `Gate` and `AliasForward.Ctx.aliases` on `Kv TOpt.Global` (#23)**
- **Where:**
  - EtaExpand: `Gate` :1432-1438, built in `run` :223-234 from `buildIndex` :1446, `buildAliasCost` :1621, `buildCtorSet` :587 and `buildPostArity` :1503. It is read in `cheapCallee`/`cheapGlobalCall` :1305-1353, `isCtorAlias` :577 and `calleeArity` :1927-1942.
  - AliasForward: `aliasMap` :168-195, `chase` :252-270, `Ctx.aliases` :309, and the reads at :397, :521 and :565.
- **Change:**
  - `import Kv`. Change `arity`, `cost` and `aliasCost` to `Kv TOpt.Global Int`, `ctors` to `Kv TOpt.Global ()` (or a `Bool` field), and `aliases`/`raw` to `Kv TOpt.Global Target`.
  - Insert with `g` (or `TOpt.Global home name` for cycle members), and pass the global itself to `cheapGlobalCall`/`capped` instead of a String.
  - Use `Kv.map` for the `CoreDict.map` at :226-227. `chase`'s `visited` can stay a String set: it is only used at build time.
  - Merge into one record table `{ arity, cost, aliasCost : Maybe Int, isCtor }` only after the one-for-one change passes the fixed point.
- **Why output-neutral:**
  - Keying by `Global` with `==` gives the same partition as `toComparableGlobal` (the String is injective: names have no `.`).
  - The builders fold the graph in the same key order, so a later insert under the same key still overwrites an earlier one the same way.
  - The only `foldl` over these tables (AliasForward `run` :333-344, target counts) is order-free. Nothing iterates the Gate.
- **Test:** `EtaExpandTest`, `EtaExpandStageCapTest` and `AliasForwardTest`; fixed point; **bootstrap** (the first table moved onto `Kv`, hashing rule 5).
- **Traps:**
  - This is the compiler's **first** `import Kv`. `src-stage1/GENERATED` says the build regenerates Stage 1 copies when the compiler's imports change. Check that the stock-`elm make` Stage 1 still builds (stage-1 rule) before timing anything.
  - `Kv.foldl`'s order must never reach the output (hashing rule 5).
  - Ordered last so that 2.1-2.12 do not wait on the Stage 1 check. If the Stage 1 check fails, fall back to `Data.HashMap` with `TOpt.globalHash`, as `toptNodes` does.

---

#### Phase 2: dropped items

- **#19 `GenerateMlir.Context.decoderExprs`: dropped.**
  - It is not write-mostly in the sense the survey meant. Reification reads values of every shape through it: `MonoCall` (`Reify.elm` :310, :1249), bare locals (:343, :1294), encoder lists (:646), and through `reifyLoop`'s `LoopEnv.lets` (:1679, `resolveLocal` :2426) tuple literals, empty lists, `Int` literals and local-to-local aliases.
  - A "can be a decoder" predicate on the bound expression would therefore have to admit nearly every shape. A type predicate is unsafe because erased and wrapped types and `List Encoder` also count.
  - There is no flag to gate on: decode fusion runs whatever `bytesFusion.enabled` says (`Expr.elm` :2784-2785).
  - The cost is about 10^5 inserts into a per-function Dict of 1-50 entries. Revisit only if a profile shows it.
- **PreMono `InlineSimplify.inlinedByCallee`: dropped.** It is documented as "always kept" (`PreMono/InlineSimplify.elm` :89-91), and its key `cand.name` is already a String (:1842), so nothing is built per inline.
- **#3 hot per-lookup String builds** (`Translate.lookupAnnotation` :7341, `LssInfer.sigSourceTypeFor` :259, `Analysis.lookupUnion` :368, `cachedSchemeMono` :2555): **deferred to Phases 3-4.**
  - At these sites the String is the table's real key. Each one is a single lookup with no second lookup on the same key at the site, so "compute once" saves nothing.
  - Removing the build means changing the key type (dense global ids, §5.2), and these tables are folded, encoded and `union`ed in key order.
  - The `Subst` engine sites (`Subst/Specialize.elm`, `Subst/Monomorphize.elm`) are not on the default path (`engine = EngineSolver`).
  - What #3 can do in Phase 2 is steps 2.2 and 2.11.
- **Survey corrections recorded:**
  - `AbiCloning.MemberInfo.buckets`' key order is used (2.12).
  - `syntheticExprIds` has a test reader (2.8).
  - The six AbiCloning tallies are read under `lss.report`, not `census` (2.6).
  - `Config.inline.report` is the exact gate for the PreMono and MonoOpt inline tallies (2.5, 2.7).

### 11.3 Phase 3 steps

Common to every step (not repeated below):

- **Import.** `import Kv exposing (Kv)` (eco/system module `Kv`, `system-kernel-cpp/src/Kv.elm`, listed in
  `system-kernel-cpp/elm.json`). Native: `build/compiler/build-kernel/elm.json` already lists `eco/system`.
  Stage 1: `compiler/scripts/make-stage1-kernels.js` scans every `import` in `compiler/src` and `compiler/tests`;
  `compiler/src-stage1/Kv.elm` (+ `Bitmap`, `FNV`, `JsArray2`) already exists because `compiler/tests/Stage1/KvTest.elm`
  imports it, and the CMake rule (`compiler/CMakeLists.txt` ~193) depends on all `compiler/src/*.elm`, so nothing
  to configure. No compiler module imports `Kv` today (`KernelVisible.KvSet` is unrelated); step 3.1 is the first.
- **API mapping.** `Dict.get/insert/member/remove/isEmpty/size/empty` -> the same names in `Kv`; `Kv.size` is O(1).
  `Kv` has no `filter`, `toList`, `keys`, `union`, `==`. A filter is
  `Kv.foldl (\k v acc -> if p k v then acc else Kv.remove k acc) t t` (order-free: the result is a set of entries).
  `update` is not on the native inline whitelist; on hot paths write `get` then `insert`.
- **Gates per step.** (a) untimed cold self-compile (`benchmarks/fe-opt-loop.md` §2, Phase 1.3 command) and
  `cmp` its out.mlir with the previous step's: must be byte-identical; (b) `cmake --build build --target bootstrap`
  (hashing rule 5: a native/JS fold-order leak shows up there); (c) the named elm-test files, run with
  `build/toolchain/bin/elm-test-rs --project build/compiler/build-xhr --compiler compiler/scripts/elm-stock-post-processed --fuzz 1 <files>`
  (keep the `--compiler` wrapper). Full gate only at plan end; one `kv3` fe-opt-loop row at phase end.
- **Global traps.** (1) `==` on a record holding a `Kv` is meaningless: before each commit grep the touched record
  types for `==`/`/=`/`Expect.equal` on the whole record (none found in the survey, re-check). (2) Never
  `Debug.toString` a `Kv` into a report. (3) Every `Kv.foldl` below is listed with why its order cannot escape; any
  new fold must build an order-free result (a set, a sum, a map keyed by an injective key) or sort first.
  (4) Helpers that grow arrays must not be two mutually recursive `let` functions (known miscompile).

Commits, cheapest/safest first: C1 = 3.1, C2 = 3.2-3.3, C3 = 3.4, C4 = 3.5, C5 = 3.6-3.8, C6 = 3.9, C7 = 3.10,
C8 = 3.11, C9 = 3.12.

---

#### 3.1 `Core.StringTable.strToIdx` (#24)

- **Where:** `compiler/src/Compiler/Core/StringTable.elm`: type `StringTable.strToIdx : Dict String Int` (:98);
  `disabled` (:114), `build` fold (:150-160), `string` lookup (:278), `tableDecoder` (:375).
- **Change:** `strToIdx : Kv String Int`. `Dict.empty` -> `Kv.empty` (:114, :156, :375); `Dict.insert s (Array.length a) d`
  -> `Kv.insert` (:152); `Dict.get s table.strToIdx` -> `Kv.get` (:278). Keep the `Dict` import if still used elsewhere
  in the module (it is only used here: drop it if the compiler warns).
- **Order and equality check:** keys are Strings, plain `==`. Never iterated: indices come from `List.foldl` over the
  sorted `Set.toList` (`sorted`), and `idxToStr` is the `Array` pushed in that order; `tableEncoder` writes
  `idxToStr` (:346). The numbering is untouched.
- **Why output-neutral:** same index for every string; the table's order lives in the sorted list and the Array.
- **Test:** `compiler/tests/Compiler/Core/StringTableTest.elm` (round trips; it already skips
  `strToIdx` in comparisons). Artifacts (`.ecot`/`artifacts.dat`) must be byte-identical: after the self-compile,
  `cmp` one package's `~/.eco/<ver>/.../artifacts.dat` built before and after (wipe the caches first, memory
  "E2E stale caches").
- **Traps:** first `Kv` import in `compiler/src`: confirm Stage 1 builds (`cmake --build build --target elm-tests`
  compiles it) before moving on.

#### 3.2 `Type.State.IO.NameState.canMemo` (#6)

- **Where:** `compiler/src/Compiler/Type/State/IO.elm:151` (`canMemo : CoreDict.Dict Int (Can.Type String)`), `:160`
  (empty); `compiler/src/Compiler/Type/Type.elm:728` (get), `:748` (insert in `rememberCanType`), `:1171` (reset);
  `compiler/src/Compiler/Monomorphize/Solver/Engine.elm:2844` (reset).
- **Change:** `canMemo : Kv Int (Can.Type String)`; the three empties -> `Kv.empty`; `Dict.get rootIdx` -> `Kv.get`,
  `Dict.insert rootIdx t` -> `Kv.insert`. Import `Kv` in IO, Type, Engine.
- **Order and equality check:** Int keys (union-find point index). Only get/insert; never folded, never compared.
- **Why output-neutral:** a memo: same hits, same values.
- **Test:** type-checker suites `compiler/tests/TestLogic/Type/**` (e.g. `NodeVarConstrainedTest.elm`,
  `PostSolve/PostSolveLambdaStructuralTypesTest.elm`) and `SourceIR/TypeCheckFailsCases.elm` (error messages print
  converted types: the memo must not change them).
- **Traps:** none beyond the record-literal sites above (the compiler lists any missed one).

#### 3.3 `PreMono.AssignMVarIds` `rootEnv`, `arrowRootEnv` (#4)

- **Where:** `compiler/src/Compiler/PreMono/AssignMVarIds.elm`: fields `:86`, `:90`; `ensureArrowIdForRoot`
  (:208 get, :220 insert); `assignIds` (:258, :262 empty; :279 reset to empty); `ensureMVarIdForRoot` (:352 get,
  :362 insert).
- **Change:** `rootEnv : Kv ( String, Int ) TypeIds.MVarId`, `arrowRootEnv : Kv ( String, Int ) TypeIds.ArrowId`;
  `Dict.*` -> `Kv.*` at those lines; update the docstring (:70) ("keyed by home module and root").
- **Order and equality check:** keys `( ctx.moduleKey, rootIdx )`, String and Int, plain `==`, no functions. Only
  get/insert and reset; never folded; tests never read them (grep: no hits in `compiler/tests`).
- **Why output-neutral:** ids are drawn from `nextId`/`nextArrow` on a miss; hit/miss is unchanged, so every MVarId
  and ArrowId is the same.
- **Test:** `compiler/tests/Compiler/PreMono/FreshTest.elm`, `AliasForwardTest.elm`, `EtaExpandTest.elm`,
  `TypedDebugValuesTest.elm`, `Compiler/Monomorphize/Solver/ArrowIdentityTest.elm`.
- **Traps:** `ctx.moduleKey` is a String rebuilt per global (`moduleKeyOf`, :417); a key String of 32+ units is
  hashed once per String object, so this is no worse than today's per-level compare. Do not "improve" it to a
  per-module `Dict String (Kv Int ..)` in this step (an extra lookup per call, no measured win).

#### 3.4 Super tables: `AssignMVarIds.superVars`, `State.MVarEnv.superVars`, `Env.superStatic`, `S.superTable` (#14)

They are one `Dict Int Vars.SuperType` value handed from module to module, so they move together.

- **Where:** `PreMono/AssignMVarIds.elm:85` (field), `:257` (empty), `freshMVarId` `:300` (insert);
  `PreMono/Fresh.elm:163`, `:290` (get); `PreMono/InlineSimplify.elm:404` (`CoreDict.member`);
  `Monomorphize/State.elm:114` (field), `initMVarEnv` `:121-124`, `freshMVar` `:143` (insert), `isNumberVar` `:161`
  (get), `taintNumber` `:179` (insert); every `State.initMVarEnv _ Dict.empty`: `Monomorphize/Analysis.elm:573, :597,
  :614`, `Monomorphize/Subst/Monomorphize.elm:550` (and `:82`, which passes `superVars`);
  `Solver/Engine.elm:1886` (`superStatic`), `:1927` (`superTable`), `harvestSuperTableExcept` `:3066-3112`
  (`CoreDict.insert` at the fold's two arms), `:3222` (get); `Solver/Store.elm:560` (get in `loadVarC`), `:2560`,
  `:3651` (get) and the `superStatic`/`superTable` parameter types of `loadTypeC`...`loadRecordFieldsC`,
  `zonkToMonoC`, `residualWithTaintC`, `zonkFlatC`, `zonkListC`, `zonkRecordFieldsC`, `zonkRecordExtC`;
  `Solver/Translate.elm:4997` (get); `Solver/Monomorphize.elm:3504, :3524` (pass-through).
- **Change:** type `Kv Int Vars.SuperType` everywhere above; `Dict.empty` -> `Kv.empty`; get/insert/member -> `Kv`.
  Tests: `compiler/tests/Compiler/PreMono/FreshTest.elm:158` (`Dict.get` -> `Kv.get`), `:296` (`Dict.insert` ->
  `Kv.insert`); `compiler/tests/Compiler/Monomorphize/KernelAbiTest.elm:142` (`Dict.get` -> `Kv.get`).
- **Order and equality check:** Int keys (`Id.toComparable` / `Engine.mvarIdKey`), values are an enum. No fold,
  `toList`, `keys` or `size` on any of the four (grep `superVars\|superStatic\|superTable`); `harvestSuperTableExcept`
  folds an `Array` (`revMemo`) in index order and only inserts into the table.
- **Why output-neutral:** pure lookups of the same key set.
- **Test:** `FreshTest.elm`, `KernelAbiTest.elm`, `compiler/tests/Compiler/PreMono/InlineSimplifyTest.elm`,
  `TestLogic/Type/NodeVarConstrainedTest.elm`, `Compiler/Monomorphize/Solver/E5KeyedDispatchTest.elm` (number
  defaulting reaches MLIR through `isNumber` checks).
- **Traps:** the subst engine (`Subst/*`) shares `MVarEnv`; it is not on the default path but must compile and its
  tests run. Do not split the type (one `Dict`, one `Kv`): the value is passed between the passes unchanged.

#### 3.5 Solver String-keyed tables: `families`, `schemeMono`, `specCountByGlobal`, `nodeResolution` (#5, #16)

- **Where:** `Solver/Engine.elm`: `LssMemberTable.families` `:461`, read `:930`, insert `:940` (count is already
  `familyCount`, §2.1); `MonoMemo.schemeMono` `:478`, empty `:488`, `lookupSchemeMono` `:3124`, `putSchemeMono`
  `:3136`; `S.specCountByGlobal` `:1922`, `specIdsForGlobal` `:141`, `enqueueSpecKeyed` `:2750` (get), `:2793`
  (insert); `S.nodeResolution` `:1935`. `Solver/Monomorphize.elm`: inits `:3512`, `:3555`; `resolveGlobalNode`
  `:4084` (get), `:4104` (insert).
- **Change:** each to `Kv String _`, keeping today's key Strings (`TOpt.toComparableGlobal`/`Mono.toComparableGlobal`;
  Phase 4 replaces them with global ids). `emptyMemberTable` (`:549`) `families = Kv.empty`.
- **Order and equality check:** String keys, `==`. None is folded, listed or sized (grep). `specCountByGlobal`'s
  `ids` list order is per key (cons on create) and is read by `Translate.elm:6837` unchanged. `families`' numbers
  come from `familyCount`, not from the table.
- **Why output-neutral:** same lookups; family numbers, which reach capture signatures and so member keys, are
  assigned by the counter in first-use order exactly as now.
- **Test:** `Solver/CaptureQualTest.elm`, `LayoutQualTest.elm`, `GroundAliasMemoTest.elm` (exercises `MonoMemo`),
  `EngineSpecWatchdogTest.elm` (`specCountByGlobal` drives the budget), `LssRegIdentityTest.elm`.
- **Traps:** `aliasMemo` and `callMemo` stay (see Dropped). `MonoMemo` keeps a `Data.HashMap` import for `aliasMemo`.

#### 3.6 `LssMemberTable.byKey` (#12)

- **Where:** `Solver/Engine.elm:452` (field), `:549`, `insertMemberKey` `:556`, `:845` (get), `internMemberKey`
  `:2276` (get). Folds/size in `Solver/Monomorphize.elm`: `varSuccPass` `:1162`, report `:1395` (`Dict.size`),
  `:1784` (report `memberKeyOf`), `multiSetCensusBlock` `:3456`, `lssMemberKinds` `:4448`, `buildMemberOrigins`
  `:4464-4512` (fold over `table.byKey`).
- **Change:** `byKey : Kv String Int`. `CoreDict.get/insert` -> `Kv`. Each `Dict.foldl (\k mid acc -> Dict.insert mid k acc)
  Dict.empty ...byKey` -> `Kv.foldl` with the same lambda (result stays a `Dict Int String`). `Dict.size` -> `Kv.size`.
  `buildMemberOrigins`: `Dict.foldl` -> `Kv.foldl` over `table.byKey`, body unchanged. Test:
  `compiler/tests/Compiler/Monomorphize/Solver/LssGroundingTest.elm:140` `Dict.size` -> `Kv.size`.
- **Order and equality check:** String keys, `==`. Every fold inverts the table into a `Dict` keyed by member id, or
  inserts one entry per member id: the mapping key -> id is injective (`internMemberKey` gives each new key a fresh
  `nextId`; `insertMemberKey` has one caller, `:2281`), so each target key is written once and the fold order cannot
  change the result. `globalOrigin` is pure.
- **Why output-neutral:** identical inverted maps and origins; ids unchanged.
- **Test:** `LssGroundingTest.elm`, `LssVarSuccTest.elm` (`varSuccPass`), `LssPapMembersTest.elm`, `MuTieTest.elm`,
  `CaptureQualTest.elm`; `compiler/tests/Compiler/MonoOpt/AbiCloning*Test.elm` (read `lssMemberOrigins`).
- **Traps:** a test that builds a table by hand and gives two keys one id would make the inversion order-dependent;
  only `internMemberKey` may write `byKey` (add that sentence to the `LssMemberTable` docstring, `:428`).

#### 3.7 `LssMemberTable` Int tables: `sources`, `lambdaQualified`, `provisionalStandalone`, `rootLamOf`, `firstMint`, `familyOf` (#13)

- **Where (all `Solver/Engine.elm` unless noted):** fields `:453-460`; `sources`: `:563`, `:571`, `:1179`, `:1535`,
  `:2322`, `:2330`, `:2345`, `:2358`, `:2491`, `:2503`, `Solver/Monomorphize.elm:4470-4497`; `lambdaQualified`:
  `:1203`, `:1259`, `:1263`, `Solver/Monomorphize.elm:3409` (`Dict.size`, report), `:3919`; `provisionalStandalone`:
  `:578`, `groundSetMembers` `:2411`, `:2422`, `:2440`; `rootLamOf`: `:698`, `:883`, `Solver/LssInfer.elm:235`,
  `Solver/Translate.elm:1433` (insert); `firstMint`: `:827`, `:922`; `familyOf`: `:932`, `:942`, `renderCaptureSig`
  / `annoToken` / `memberTokens` `:1061-1116` (get), `Solver/Monomorphize.elm:3940` (`capFamiliesSplit` fold).
- **Change:** `sources : Kv Int MemberSource`, `lambdaQualified : Kv Int ( Int, Int )`, `provisionalStandalone :
  Kv Int TOpt.Global`, `rootLamOf : Kv Int TOpt.Global`, `firstMint : Kv ( Int, Int ) ( Int, String )`,
  `familyOf : Kv Int Int`; parameter types of `renderCaptureSig`, `annoToken`, `memberTokens` follow. `capFamiliesSplit`:
  `Dict.foldl` -> `Kv.foldl` (it builds a `Dict fam count`, then filters and sizes it). `muTied` stays `Dict` (Dropped).
  Tests: `LssGroundingTest.elm:111, :115, :183, :184` (`Dict.get` -> `Kv.get`), `:350-351` (`Dict.insert` -> `Kv.insert`);
  `LssHonestSourcesTest.elm:228-231` (`Dict.insert` -> `Kv.insert`).
- **Order and equality check:** Int / `(Int, Int)` keys; values hold `TOpt.Global`/Strings, no functions. Only
  get/member/insert, plus `capFamiliesSplit` (a count: order-free) and one `size` (report).
- **Why output-neutral:** pure lookups; the count is commutative.
- **Test:** as 3.6, plus `LssHonestSourcesTest.elm`, `LssInstanceQualTest.elm`, `LssRootFoldTest.elm` (`rootLamOf`).
- **Traps:** member ids are run-wide but each table holds a sparse subset, so `Kv`, not `Array`.

#### 3.8 `LssMemberTable.specWidenedKeys` -> `Array` by SpecId (#13)

- **Where:** `Solver/Engine.elm:457`; `recordSpecWidenedKey` `:1270-1276`; `layoutQualKey` `:1158-1166` (get), called
  at `:881`; callers of `recordSpecWidenedKey`: `Engine.elm:2808` (`enqueueSpecKeyed`, on creation) and
  `Solver/Monomorphize.elm:3578` (`seedSpec`).
- **Change:** `specWidenedKeys : Array (Maybe String)`; empty `Array.empty`; record with a local
  `arraySetGrowing specId (Just wkey)` (copy the 10-line helper of `Solver/Monomorphize.elm:4628` into Engine;
  Engine cannot import Solver.Monomorphize); read `Array.get specId t |> Maybe.andThen identity`. `layoutQualKey`'s
  first parameter type changes accordingly.
- **Order and equality check:** SpecIds are dense registry ids from 0 (`reg.nextId`), recorded at creation, so
  writes come in near-ascending order (amortised push); specs created on other paths stay `Nothing` (holes), which
  `layoutQualKey` already handles as "no recorded key". A second record for one spec overwrites, as `Dict.insert`
  did. Never folded.
- **Why output-neutral:** `get` returns what the Dict returned for every SpecId, including misses (out of range ->
  `Nothing`).
- **Test:** `LayoutQualTest.elm`, `CaptureQualTest.elm`, `LssInstanceQualTest.elm` (keys are rendered into member
  keys, so any difference shows up as a different member set).
- **Traps:** do not pre-size with `reg.nextId` at init: the registry grows during the run.

#### 3.9 `S.specParent` -> `Array` by SpecId (#11)

- **Where:** `Solver/Engine.elm:1923` (field), `checkCreatedSpec` `:1604` (insert), `polymorphicRecursionFailure`
  `:1652`, `sameGlobalAncestors` `:1673-1696` (get per hop); init `Solver/Monomorphize.elm:3556`.
- **Change:** `specParent : Array (Maybe Mono.SpecId)`; insert via the Engine-local `arraySetGrowing` (3.8); in
  `sameGlobalAncestors` the `CoreDict.get specId parents` -> `Array.get specId parents |> Maybe.andThen identity`;
  its parameter type changes.
- **Order and equality check:** SpecIds dense from 0 (`Mono.SpecId = Int`); inserted once per created spec that has a
  creating spec; seeds and other creations are holes (`Nothing`), exactly the Dict's misses. Never folded.
- **Why output-neutral:** the ancestor chain is the same, so the same failure (or none) is reported.
- **Test:** `compiler/tests/Compiler/Monomorphize/Solver/EngineSpecWatchdogTest.elm`,
  `compiler/tests/Compiler/Monomorphize/SpecWatchdogTest.elm`, `SourceIR/MonoFailsCases.elm` (polymorphic recursion
  message text).
- **Traps:** fuel 100000 hops is unchanged; the walk must still stop at a hole.

#### 3.10 `Env.lambdaFreeLocals` -> `Array` by source-lambda id (#13)

- **Where:** `Solver/Engine.elm:1896` (field), `captureSigFor` `:1014` (get); built `Solver/Monomorphize.elm:3537-3542`
  from `FreeLocals.lambdaTable` (`compiler/src/Compiler/IR/Typed/FreeLocals.elm:49`).
- **Change:** field `Array (Maybe (List String))`. Keep `lambdaTable` returning its `Dict` (built once); convert in
  `initState`: `Dict.foldl (\k v acc -> arraySetGrowing k (Just v) acc) Array.empty table` (ascending keys, so each
  step is a push or a short pad); LSS off -> `Array.empty`. Read `Array.get raw ... |> Maybe.andThen identity`.
- **Order and equality check:** keys `Id.toComparable lam` >= 0 (`firstSrcLambdaId` is 0, ids from the dense
  `nextLam` supply). A duplicate id (a lambda copied by a PreMono pass) is resolved inside `lambdaTable` before
  conversion, so last-wins is unchanged. The `Dict.foldl` here is in key order and only fills slots.
- **Why output-neutral:** same entry or miss for every `raw`; capture signatures render identically.
- **Test:** `CaptureQualTest.elm`, `LayoutQualTest.elm` (`capMissing`/`capOpaque` counters).
- **Traps:** a `raw` from a lambda minted after PreMono is beyond the array: `Array.get` gives `Nothing`, as the Dict did.

#### 3.11 `Env.toptNodes`, `S.lssSignatures`, `S.lssInProgress` (#15)

- **Where:** `Solver/Engine.elm:1882`, `:1929`, `:1930`, `:1522`; build `Solver/Monomorphize.elm:3516-3520`
  (`DMap.foldl ... HashMap.insert`), inits `:3506-3507`; every `HashMap.get/member/insert/remove TOpt.globalHash (==)`
  in `Solver/LssInfer.elm` (:129, :137, :141, :148, :153, :404, :415, :416, :428, :441, :553, :1611, :1993, :1996,
  :2126), `Solver/Translate.elm` (:2128, :2147, :3756), `Solver/Monomorphize.elm` (:385, :1990, :2888, :3025, :4021,
  :4091, :4155, :4243, :4539); folds `Solver/Monomorphize.elm:1165` (`compGlobals`), `:1401` (trivial count),
  `:1893` (`varfixComparableGlobals`), `:2978` (report search); `:1398` (`HashMap.size`); signatures of
  `nodeAnnotationIds` `:4111`, `buildMemberOrigins` `:4464`, `globalOrigin` `:4518`, `ctorBackedGlobal` `:4533`.
- **Change:** `Kv TOpt.Global (TOpt.Node TypeIds.MVarId)`, `Kv TOpt.Global LssSignature`, `Kv TOpt.Global ()`; drop the
  `TOpt.globalHash (==)` arguments; build with `DMap.foldl (\g node acc -> Kv.insert g node acc) Kv.empty nodes`;
  `HashMap.foldl` -> `Kv.foldl`, `HashMap.size` -> `Kv.size`. Report search `:2978`: replace "first match in fold
  order" by "the match with the smallest `TOpt.toComparableGlobal kg`" (fold keeps `( bestKey, desc )`). Then delete
  `TOpt.globalHash` (`compiler/src/Compiler/IR/Typed/Optimized.elm:12, :106, :407-414`: no other user; hashing rule 1)
  and the `Data.HashMap` imports that become unused.
- **Order and equality check:** `TOpt.Global` = `Global ModuleName.Canonical Name`, Strings only, and today's equality
  is already `(==)`. Folds: `:1165`/`:1893` build `Dict comparableString -> global` (injective key: order-free);
  `:1401` is a count. `:2978` is the one order-dependent use: report-only (`lss.report`), made deterministic above.
  §10.5 lists it.
- **Why output-neutral:** MLIR uses only lookups. The `lss.report` line at `:2978` may name a different signature
  than today when two globals end in the same name (report text, not output; note it in the commit message).
- **Test:** whole `compiler/tests/Compiler/Monomorphize/Solver/` directory (every LSS test resolves nodes through
  `toptNodes`), plus `LssSigFlowTest.elm`, `LssVarSuccTest.elm`.
- **Traps:** a `TOpt.Global`'s Strings are short (< 32 units, no hash slot, HEAP_088), so each probe CRC-hashes them;
  measure in the `kv3` row, and do not wrap them in `Hashed` here (that is §5.3, Phase 4).

#### 3.12 `LocalOpt.Typed.Names` `deps` tracker (#22)

- **Where:** `compiler/src/Compiler/LocalOpt/Typed/Names.elm`: `Tracker` (:92-95), `TResultProps.deps` (:113),
  `tResult` (:121), `run` (:138-142), inserts `:177`, `:192`, `:212`, `:236`, `:273`, `loopHelper` (:436).
- **Change:** internal type `Kv TOpt.Global ()` in `Tracker`, `TResultProps`, `tResult`, `loopHelper`; each
  `EverySet.insert TOpt.toComparableGlobal g deps` -> `Kv.insert g () deps`; `run` starts with `Kv.empty` and returns
  `Kv.foldl (\g () acc -> EverySet.insert TOpt.toComparableGlobal g acc) EverySet.empty props.deps` (public signature
  unchanged: `( EverySet String TOpt.Global, ... )`). Do not name a set type `KvSet` (taken by `KernelVisible`).
- **Order and equality check:** the node stores the sorted `EverySet` (encoded and traversed, `Optimized.elm`
  ~593-602); the conversion inserts into a `Data.Map` keyed by `toComparableGlobal`, which sorts. `toComparableGlobal`
  (`home ++ "." ++ name`, value names have no `.`) is injective on `==`-distinct globals, so the set's contents are
  identical whatever order `Kv.foldl` takes.
- **Why output-neutral:** the same `EverySet` reaches every node; artifacts encode it sorted.
- **Test:** `compiler/tests/Compiler/LocalOpt/Typed/*` (e.g. `ExpressionTest.elm`, `LocalOptPathsCoverageTest.elm`),
  `TestLogic/LocalOpt/Typed/TypedOptimizedCodecTest.elm`; `cmp` an `artifacts.dat` as in 3.1.
- **Traps:** `Compiler.LocalOpt.Erased.Names` (JS path) keeps its `EverySet`; do not change it in this step.

#### 3.13 `MonoOpt.InlineSimplify`: `inlineCandidates`, `specArities` -> Array; `loopifiables` -> Kv; `CallGraph.isRecursive` -> BitSet (#17)

- **Where:** `compiler/src/Compiler/MonoOpt/InlineSimplify.elm`: `RewriteCtx` fields `:1628-1630`; built in
  `initRewriteCtx` `:2700-2772` (candidates), `:2779-2817` (arities), `:2819` (`buildLoopifiables`), metric
  `:2842` (`Dict.size`); reads `:5164`, `:4407`, `:2267`; `buildLoopifiables` `:2028-2080`; `residualTaxonomy` `:305,
  :312`; `CallGraph.isRecursive` `:1292`, built `:1403-1427`, read `:193-194`, `:2713-2714`.
- **Change:** both array tables are built by `Array.foldl` with a `specId` counter from 0 over `nodes`, i.e. one entry
  per index: rewrite as `Array.indexedMap (\specId maybeNode -> ...)` returning `Maybe`, giving
  `Array (Maybe ( List ( Name, MonoType ), MonoExpr, ( Bool, Maybe Int ) ))` and `Array (Maybe Int)`; reads
  `Array.get specId ... |> Maybe.andThen identity`. `loopifiables : Kv Int LoopifyInfo` (`buildLoopifiables` returns
  it; `Dict.insert` -> `Kv.insert`, `Dict.member` -> `Kv.member`, `Dict.size` -> `Kv.size`, `Dict.get` -> `Kv.get`; the
  inner `flatParams` stays a `Dict`). `isRecursive : BitSet` built with `BitSet.insertGrowing sid` from
  `BitSet.empty`; reads `BitSet.member specId callGraph.isRecursive` (out of range -> False, as a Dict miss).
- **Order and equality check:** SpecIds are the node array's indices (dense, holes are `Nothing` nodes). No table is
  folded; `Dict.size loopifiables` is a metric. The candidate predicate is per spec, independent of order.
- **Why output-neutral:** same answer per SpecId; the fixpoint visits the same sites in the same order.
- **Test:** `compiler/tests/Compiler/MonoOpt/InlineSimplifyWhitelistTest.elm`, `LoopifyLastRoundCaptureTest.elm`,
  `MonoInlineSimplifyPreserveSetsTest.elm` (all in `compiler/tests/Compiler/MonoOpt/`; `PreMono/InlineSimplifyTest.elm`
  tests the other inliner).
- **Traps:** `Array.indexedMap` must keep the exact admission logic, including the `isRecursive` skip and the
  blacklist/whitelist branches; a node beyond the array (a spec created later) reads `Nothing` as before.

#### 3.14 Codegen per-spec tables (#25)

- **Where:** `compiler/src/Compiler/GenerateMlir/Context.elm:302-310` (fields), `:395-403` (empties), setters
  `:196`, `:438`, `:446`, `:456`, `:464`, `:472`; builders `Backend.elm` `buildContext` `:97-140`, `buildCtorBySpec`
  `:1403`, `buildConstCtorBySpec` `:1444`, `buildNullWordBySpec` `:1470`, `buildNullConsBySpec` `:1513`,
  `buildSretPromoted` `:565-700` (incl. `sretFreshGreatest` `:695`, `sretFreshFixpoint` `:735`, `sretFreshTailOk`
  `:776`, `sretFreshDeciderOk` `:806`), `SretEnv`/`SretKey` `:434-504`, `sretCtorLeafOk` `:515`, psplit readers
  `:1076, :1192, :1201, :1347, :1372` and their parameter types; `ConstThunks.elm:66-67`, `build` `:105-126`, `:298`,
  `report` `:537`; readers `Expr.elm:806, :830, :843, :3404, :3413, :3624, :3674, :4928, :6617, :6781, :6825, :6907,
  :6913`, `TailRec.elm:538`, `Functions.elm:576-582`.
- **Change:** (a) `ctorBySpec : Kv Int Mono.CtorShape`, `sretPromoted : Kv Int Ctx.SretInfo` (also in `SretEnv`,
  `SretKey`, the sret fixpoints and the psplit functions' parameters). `Dict.filter` at `:633` -> the `Kv` filter idiom;
  `Dict.isEmpty` -> `Kv.isEmpty`. `psplitPromoted` stays a `Dict` (Dropped). (b) Merge the four arity-0 tables into one
  `arity0BySpec : Kv Int Arity0Ref` with
  `type Arity0Ref = NullWordRef Mono.NullWord | NullConsRef Int | ConstCtorRef | ConstThunkRef Mono.MonoExpr`, built in
  `buildContext` by inserting constant thunks, then const ctors, then null-cons, then null words (each later insert
  overwrites), which reproduces the precedence of `Expr.elm:806-847` exactly; `Expr.elm:806-847` becomes one
  `case Kv.get specId ctx.arity0BySpec of`. `ConstThunks.build`/`report` take `nullCons : Kv Int Int` and
  `constCtor : Kv Int String` (`Dict.member` -> `Kv.member`, `:298`); its `verdicts` stays a `Dict`, and `build`'s
  `Dict.foldl` over it now inserts into a `Kv`. Keep `buildNullConsBySpec`/`buildConstCtorBySpec` as separate
  builders (ConstThunks and `constThunkReport` `:1424` need them). Test: `compiler/tests/Compiler/GenerateMlir/AggPromoteTest.elm:144-160, :220`.
- **Order and equality check:** Int SpecId keys; all builders are `Array.foldl` in index order inserting one entry per
  spec; `ConstThunks.build`'s fold builds a map (order-free); the sret fixpoints test a `changed` flag, not `==`.
  No table is listed or sized into output.
- **Why output-neutral:** every lookup answers as before; the merged table gives the cascade's first hit.
- **Test:** `AggPromoteTest.elm`, `TestLogic/Generate/CodeGen/*`, `SourceIR/CovGenerateMlirCases.elm`,
  `SourceIR/CovCodegenBoundaryCases.elm`; E2E codegen subset `TEST_FILTER=codegen cmake --build build --target full`
  is optional here (the self-compile `cmp` already covers the native path).
- **Traps:** do (a) and (b) as two commits if (b)'s diff is large. A spec can be in both `nullWordBySpec` and
  `nullConsBySpec`; the insertion order in (b) is what keeps null words first. Ship (b) only if the self-compile
  is byte-identical.

---

#### Phase 3: dropped or deferred items

- **`MonoMemo.aliasMemo` (#16) and `ItemAux.groundLoads`: deferred to Phase 5.** The key `AliasKey` carries a
  hand-mixed `hash` (`Store.elm` `aliasKeyOf` ~3499, hashing rule 1) and `args : List (Can.Type MVarId)`; `Kv` would
  `Hash.hash` the whole record and walk every argument type per probe (bounded natively, unbounded on JS). It is a
  type-keyed table and belongs with §5.1's canonical forms (§4 already lists it in the Phase 5 table). Its equality
  (`aliasKeyEq`) is equivalent to `==` (the stored hash is a function of the compared fields), so the move is safe
  then.
- **`callMemo`:** excluded by the work order (`SpecKeyMap`, `eqKeySpec`, hits return the stored types).
- **`LssMemberTable.muTied`:** keep `Dict Int ()`; it becomes `MonoGraph.lssBlockedMembers`, a `Dict` in the graph
  record that ~15 test fixtures build, and is tiny.
- **`psplitPromoted`:** keep `Dict`; its fixpoint compares maps with `==` (`Backend.elm:1020`), which `Kv` does not support.
- **`ConstThunks` `verdicts` and `Env.nullCons`/`constCtor` as separate tables:** the verdicts stay a `Dict` (the report
  counts and filters them); the two env tables become `Kv` in 3.14 but are not merged (ConstThunks needs them apart).
- **`S.lssInProgress`:** moved in 3.11 for uniformity only (1-10 entries); no gain expected.
- **`Env.annotations` (Data.Map), `lamLabels`, `EtaExpand.Gate`, `AliasForward.aliases`:** not Phase 3 (#3 stays
  sorted; the others are Phase 2 items).

### 11.4 Phases 4-5 steps

Verified against the tree on 2026-11-27. Line numbers are as of that date. This file assumes the Phase 3 lowering
(`/tmp/kvsurvey/lower-phase3.md`) has landed. In particular, 3.11 already puts `toptNodes`/`lssSignatures`/`lssInProgress`
on `Kv TOpt.Global` and deletes `TOpt.globalHash`, and 3.5 puts `schemeMono`/`specCountByGlobal`/`nodeResolution` on
`Kv String`. Where Phase 3 has not landed, do its step first. Do not merge it into the Phase 4 step.

Common gates for every step (not repeated): (a) a cold untimed self-compile, with out.mlir `cmp`-identical to the
previous step's; (b) `cmake --build build --target bootstrap` after every step that changes a hash or moves a table
(hashing rule 5); (c) the named elm-test files through `elm-test-rs ... --compiler compiler/scripts/elm-stock-post-processed`.
Each phase ends with one fe-opt-loop row (`kv4`, `kv5`).

#### Claims checked

| Plan claim | Finding |
|---|---|
| §5.2: `signatureFor` builds the comparable key eagerly even on a hit | **True**: `LssInfer.elm:125-127` binds `gkey` in a strict `let` and uses it only in the crash branch `:138`. |
| §5.2: `applyCalleeAt` builds a dead comparable String | **Gone**: `LssInfer.elm:1605-1611` builds no String. Only `sigSourceTypeFor` (`:259`, a `Data.Map` probe) and the `lssInProgress` probe are left. |
| §5.2: `lookupAnnotation` goes through `Data.Map` with a String build | True: `Translate.elm:7339-7341`, and again at `LssInfer.elm:259`. |
| §5.2: one String per `enqueueSpecKeyed` / work item | True: `Engine.elm:2745-2747`, `Solver/Monomorphize.elm:4079-4084`, `cachedSchemeMono (TOpt.toComparableGlobal global)` `Translate.elm:2555`. |
| §5.1: all composites are built by smart constructors | **Not quite.** `Mono.peelArgs` (`Mono.elm:4074`) rebuilds `MFunction n anno (List.drop k argTypes) result` and keeps the hash of the longer arrow, so its result has a **stale hash**. Its one caller is `GenerateMlir/Expr.elm:2186`. Tests build `Mono.MList 0 …` / `MCustom 0 …` by hand (`IntrinsicsListConsTest.elm:67…`, `IntrinsicsJsArray2Test.elm:22,27`). |
| §5.1: the spec key is not plain `==` | True, and it is subtler than the plan says. `eqKeySpec = (a == b) || eqKeyWith True a b` (`Mono.elm:637-669`). `annoKeyEq` has no `LPartial` case (`:714-730`), so **any type with an `LPartial` anywhere is spec-equal only to `==` copies of itself**. All of its leaves keep their ids, and its ⊤ codes are not merged. |
| §5.1: `eqKeyLayout` is the layout equality | It is `layoutHashOf a == layoutHashOf b && identicalOr False a b` (`:650-655`). The **hash guard is part of the equality**, so a stale hash (`peelArgs`) changes the answer. A form-based table would merge pairs that today stay apart. |
| §10.5: order hazards | Confirmed, plus more fold sites than listed (see (d)). `SpecKeyMap` has **no fold API** (`Mono.elm:959-998`), so the registry `mapping` and `callMemo` are order-free. |
| Registry `mapping`/`countByGlobal` only get/insert | True (`Registry.elm:94-118,135,146,175,208`; emptied at `Prune.elm:369-371` and `Subst/Monomorphize.elm:278`). The registry is shared by **both** engines (subst is still selectable; the solver is the default at `Config.elm:605`). |
| TypeTable is Phase 5 (§5.4) | The Work order says Phase 5 and §10.4 #2 says Phase 3. The cheap part, a `Kv` swap, does not depend on anything (step 5.3). |

Kv/Hash availability: neither is imported by `compiler/src` yet. `src-stage1` (generated) already has `Kv.elm`,
`Hash.elm`, `FNV.elm` and `SeqDict.elm`, and the generator scans imports, so nothing needs configuring.

#### Design decisions

### (a) Global ids

- **Minted once per solver run, in memory only.** A new module `Compiler.Monomorphize.Solver.GlobalIds` mints them:
  `{ byGlobal : Kv Mono.Global Int, globals : Array Mono.Global }`. At `initState`
  (`Solver/Monomorphize.elm:3496-3520`) it is seeded by folding the program's `nodes` (`DMap … TOpt.Global`, sorted by
  `toComparableGlobal`), so id = rank in sorted order, the same on both backends. A global outside `nodes` gets the
  next id the first time it is met (`GlobalIds.mint`, threaded in `S`; `inferUnit` already returns `S`). Such
  globals are a handle without a node, a kernel global or an `Accessor`, and `resolveUnit`
  (`LssInfer.elm:441-443`) gives them a body-less member and a memoised placeholder (`:428`).
- **Keyed by `Mono.Global`**, not by `TOpt.Global`: `Accessor` needs an id for `specCountByGlobal`, which
  `enqueueSpecKeyed` keys by `Mono.Global`. `TOpt.Global` goes through `toptToMonoGlobal` (`Translate.elm:7346`).
- **Not across modules or artifacts.** `TOpt.Global` is serialized inside every cached typed graph
  (`Optimized.elm:533`, `globalGraphEncoder` `:623`). Giving it an id field would change artifacts and every `==`
  on globals, and two runs would disagree about the ids. So a `TOpt.Global` does not carry its id. Each reference
  **looks up its id once** (one `Kv` probe, one hash of four short Strings) at the top of the per-call path, and
  passes a `GlobalRef = { g : TOpt.Global, id : Int }` down.
- **Ids never reach output.** Every id-keyed table is get/insert/member only. The two report folds over
  `lssSignatures` (`Solver/Monomorphize.elm:1401` counts, `:2978` takes the "first match") iterate `0..n-1` over
  `globals`, which is sorted order and needs no hash order. `Mono.Global` values stay in `reverseMapping`, `SpecKey`
  and `MonoGraph`. The registry is shared with the subst engine and keeps `Mono.Global` keys
  (`countByGlobal : Kv Mono.Global Int`), not ids.
- **Expected gain is small.** A.1 rows 10-11 are "small" and `getOrCreateSpecIdKeyed` is 0.11 %. The only
  measurable win is removing ~10^6 String builds per run. Phase 4 is cheap, low-risk cleanup, not a speed lever.

### (b) The `MonoType` representation

- **Construction outside the interner is widespread.** Smart-constructor uses by file: `Mono.elm` 59,
  `TypeSubst` 30, `Solver/Translate` 29, `Subst/Specialize` 21, `Solver/Monomorphize` 19, `Store` 14,
  `EraseWrappers` 12, `KernelAbi` 11, `Zonk` 7, and 13 more files with 1-5 each. That is 22 modules, ~250 uses.
  `hashCons` is called only from `TypeSubst` (8), `Zonk` (7), `Engine` (1) and `Store` (1). Every MonoOpt pass,
  `KernelAbi`, the subst engine and codegen build types with **no interner in scope**.
- **Constructor mentions are many.** There are 692 constructor mentions (mostly patterns) in 44 `src` files, plus
  246 in `tests`.
- **Stored hash and who reads it.** Every composite stores one packed `Int` (`layoutH·2^26 + specH`,
  `Mono.elm:363-633`). Its readers are `layoutHashOf`/`specHashOf` (the bucket hash of every
  `LayoutMap`/`SpecMap`/`SpecKeyMap` and of `Intern`), the `eqKeyLayout` guard, `Intern.eqExactAgainst` (`ha == hb`
  first), and `==` itself (it is a field).
- **Decision: composite children become `Hashed MonoType`, and the packed `Int` field is deleted.** Example:
  `MList (Hashed MonoType)`, `MFunction LambdaSetAnno (List (Hashed MonoType)) (Hashed MonoType)`,
  `MRecord (Dict Name (Hashed MonoType))`. The reasons:
  1. `Hash.hash` of any node is then O(fields) (HEAP_089: a `Hashed` part counts as its stored hash). That is
     hashing rule 4, without banned arithmetic.
  2. `==` stays **structural**, which the compiler relies on: `Registry.elm:183` (`storedType == storeType`),
     `identicalOr`, `Intern.widenEq`, and tests. An id field (an `Interned` handle) would make an interned copy and an
     equal non-interned copy unequal. Non-interned copies are built in the 18 modules that have no interner.
  3. A `Hashed` can be made anywhere (`Hash.hashed`). An `Interned` cannot be made outside the interner.

  The interner returns the canonical `Hashed MonoType`. Interner-aware builders reuse canonical handles, so they pay
  no `Hash.hashed` on a hit. Plain builders pay one `Hash.hashed` per child (~100 ns natively, D.2).
- **Dense type ids live only inside the interner** (`Array` id → canonical handle, forms by id). Getting a type's id
  costs a probe, so id-keyed side tables pay only where the id is reused. The E.2 variant with the id in the
  `Hashed` object's `reserved` u32 would change the runtime (HEAP_089) and is not proposed.
- **Names stay `String`** at first. Each node hash then CRCs up to four short Strings (no slot under 32 units,
  HEAP_088). `Hashed` names (§5.3) are optional step 5.10.

### (c) Spec and layout forms

- **Definition.** Forms are computed by two new functions in `Mono.elm`, wrapped in opaque types so that a form
  cannot be used as a type. `SpecForm` and `LayoutForm` each wrap a `MonoType`; they are built only by
  `specFormOf : MonoType -> SpecForm` and `layoutFormOf : MonoType -> LayoutForm`.
  - **specFormOf t** = `t` unchanged if `t` contains an `LPartial` anywhere (the `annoKeyEq` gap above). Otherwise
    it rebuilds `t` with:
    - `MVar _ CNumber` → `MInt`;
    - `MVar _ CEcoValue` → `MVar 0 CEcoValue`;
    - every `LTop _` → `LTop 0`;
    - `LVar`/`LSet` kept.

    The two cases cannot collide: an unchanged `t` contains an `LPartial`, and a rebuilt form never does.
  - **layoutFormOf t** makes the same leaf merges, replaces every annotation by `LTop 0`, and needs no `LPartial`
    case.
- **Caching: in the interner, not on the node.** On a miss the interner computes the canonical type's forms from
  its children's cached forms in O(fields), interns each form as a canonical type of its own, and stores them in
  `formsById : Array Forms`. A form is at most one node per distinct form, 114k layout forms at most (D.1).
  `Intern.formsOf : MonoType -> Intern -> Maybe Forms` answers for canonical types. Any other type falls back to the
  walk.

  Fields on the node were rejected: they would cost 2 `Hash.hashed` per construction on every one of the ~10^7
  constructions (A.1: ~10^7 probes, 99 % hits), against ~1 % misses for the interner cache.
- **Outside mono there is no interner.** That covers `LayoutMap` ops in MonoOpt/codegen: `ctorShapes`, `typeIds`,
  `printShapes`, `nullable`, `tagged`, `erasedKeys`. Each op computes `layoutFormOf` by a walk, which costs O(type
  size) plus a `Hash.hashed` per rebuilt node. The option is to carry the frozen `Intern.readOnly` in
  `MonoGraph.repr` so that canonical keys hit the cache, but EraseWrappers/Staging rebuild types, and those miss.
  **This is the main unknown cost; 5.0 measures it.**
- **Corpus test** (step 5.1). There are two parts.
  1. A fuzz/unit test, `tests/Compiler/IR/MonoKeyFormTest.elm`, with generators biased to collide:
     - MVar ids {0,1};
     - CNumber/CEcoValue/MInt;
     - LTop codes {0,7};
     - LVar/LSet/LPartial over {1,2};
     - the record field-name run-together case from the `eqKeySpec` docstring;
     - nested arrows.

     It asserts, for all pairs, `eqKeySpec a b == (specFormOf a == specFormOf b)` and the same for layout.
     `MonoLPartialTest.elm`'s cases are reused as regressions.
  2. A self-compile census, `ECO_MONO_FORM_CENSUS=1`, report-only on stderr, run at the end of mono over the live
     `Intern` table. For every bucket (equal `specHashOf`) it checks the equivalence for all pairs. Then it builds a
     `Kv SpecForm (List MonoType)` and checks that each form class lies inside one bucket and is pairwise `eqKeySpec`
     (this covers pairs across buckets, because equal keys imply equal hashes). It does the same for layout, by
     `layoutHashOf`. It also counts **stale-hash pairs**: `eqKeyWith` True but different stored hashes. Each such
     pair is a place where moving to forms changes output. The expected count is 0 after 5.2.

### (d) Order when tables move

| Table (family) | Folded/listed? | Target |
|---|---|---|
| `Intern` map + widen memo (`Intern.elm`) | no (`size` only) | `Kv MonoType (Hashed MonoType)`, `Kv MonoType MonoType` |
| Registry `mapping`, `callMemo`, `Prune` reset (`SpecKeyMap`) | no fold API exists | `Kv ( Mono.Global, SpecForm ) v` |
| `aliasMemo`, `ItemAux.groundLoads` | no | `Kv { home, name, args } v` |
| Every `SpecMap` (instances `State.elm:349,379`, `Engine.elm:2100`; Cse/CseCensus/CafCensus/CafDedupe/CafHoist buckets) | yes: `Translate.elm:4617,4639,4914,5250,6572` (`$N` order), `Specialize.elm:1036,1369,3326,3443,3573`, `Engine.elm:2910`, `Cse.elm:366` (counter), `CseCensus.elm:455`, `CafDedupe.elm:158`, `CafCensus.elm:595` | **SeqDict** |
| Every `LayoutMap`/`LayoutSet` | yes: `Analysis.elm:577` (→ `ctorShapes` order → `NullableMaybe.elm:417`), `Context.elm:561` (`erasableOf`), `CtorCensus.elm:166`, `Steps.elm:563,573`, `TaggedUnions.elm:73,141,265,303,340`, `KernelVisible.elm:91,189`, `EraseWrappers.elm:191,658,730,756,970,1129,1208,1565`, `NullableMaybe.elm:402,417` | **SeqDict** |

- **Mechanism.** `LayoutMap v` and `SpecMap v` become **opaque** wrappers in `Mono.elm`:
  `LayoutMap (SeqDict LayoutForm ( MonoType, v ))`. This changes no consumer, because every consumer already goes
  through `Mono.layoutMap*`/`specMap*`.
- **Semantics to keep**, from the `Data.HashMap` contract in its module docstring:
  1. Iteration is in insertion order.
  2. Replacing a present key **keeps its place and the first-inserted key**.
  3. A removed and re-inserted key goes last.

  SeqDict keeps the index on a replace and **replaces the key object** (`SeqDict.elm:291-293`). The form is the
  SeqDict key, so that does not matter. The original type lives in the value, and `insert` is written as
  `SeqDict.update form (Maybe.map (\( orig, _ ) -> ( orig, v )) >> Maybe.withDefault ( key, v ) >> Just)`. Rule 3
  follows from SeqDict (remove then push).
- **Read-back consumers** get the stored original from the value: `erasableOf`, `Analysis.customTypes`,
  EraseWrappers and KernelVisible.
- **Later downgrade.** A table proven get-only may move to `Kv` in a separate step.
- **Making the wrapper opaque comes first**, as step 5.4a. Today `LayoutMap` and `SpecMap` are the same alias, and
  the docstring says that mixing them up goes unnoticed (`Mono.elm:778-800`).

#### Phase 4 steps (implementation-ready)

**4.1 `GlobalIds` module**
- **Where:** new `compiler/src/Compiler/Monomorphize/Solver/GlobalIds.elm`, and a new test
  `tests/Compiler/Monomorphize/Solver/GlobalIdsTest.elm`.
- **Change:** `type alias GlobalIds = { byGlobal : Kv Mono.Global Int, globals : Array Mono.Global }`, with:
  - `fromSorted : List Mono.Global -> GlobalIds`;
  - `idOf : Mono.Global -> GlobalIds -> Maybe Int`;
  - `mint : Mono.Global -> GlobalIds -> ( Int, GlobalIds )` (get or append);
  - `globalAt : Int -> GlobalIds -> Maybe Mono.Global`;
  - `size`.

  No caller yet.
- **Why output-neutral:** unused.
- **Test:** ids are dense and stable, and `mint` is idempotent. Fuzz `idOf (mint g)`.
- **Traps:** none of the helpers may be a pair of mutually recursive `let` functions (known miscompile).
- **Size:** S, ~120.

**4.2 `Env.globalIds`, `toptNodes` by id**
- **Where:** `Engine.elm:1882` (Env), `Solver/Monomorphize.elm:3516-3520` (build), and every `toptNodes` probe listed
  in lower-phase3 3.11: `LssInfer` ×6, `Translate` ×3, `Solver/Monomorphize` ×9.
- **Change:** the Env gains `globalIds` (seeded from `DMap.keys nodes`, which are sorted) and
  `nodesById : Array (TOpt.Node MVarId)`. Add `Engine.nodeOf : TOpt.Global -> Env -> Maybe Node` (idOf + `Array.get`)
  and `nodeOfId`. Replace the `Kv TOpt.Global` probes. The two folds at `:1165` and `:1893` (`compGlobals`,
  `varfixComparableGlobals`) become a fold over `nodes` (the DMap), giving the same Dict.
- **Why output-neutral:** each lookup returns the same `Maybe Node`, and the folds produce a sorted Dict whatever the
  order.
- **Test:** `compiler/tests/Compiler/Monomorphize/Solver/` (all of it: every LSS test resolves through `toptNodes`),
  `LssSigFlowTest`, `LssVarSuccTest`.
- **Traps:** `Link` hops (`LssInfer.elm:1993-1996`, `Solver/Monomorphize.elm:4021,4155`) now cost two probes; pass the
  target's id once it is known. `toptNodes` has ~14k entries, so a dense `Array` is fine.
- **Size:** M, ~150 changed.

**4.3 Annotations by id**
- **Where:** `Translate.elm:7339-7341` `lookupAnnotation`, `LssInfer.elm:259` `sigSourceTypeFor`, and the Env
  (`annotations` stays: check other readers with `grep env.annotations`).
- **Change:** `annotationsById : Array (Maybe (Can.Annotation MVarId))`, built at `initState` by `idOf` over
  `DMap.toList annotations`. An annotation whose global has no node id is minted into the seed: extend the seed list
  to `nodes ∪ annotations` keys, both sorted, merged.
- **Why output-neutral:** the same `Maybe Annotation`.
- **Test:** the Solver test directory, `TypedOptimizedAnnotationsTest` if present.
- **Traps:** the `Data.Map` must remain wherever it is folded or `union`ed (§10.4 #3). Only the probe moves.
- **Size:** S, ~60.

**4.4 `lssSignatures`, `lssInProgress` by id; resolve once per reference**
- **Where:**
  - `Engine.elm:1929-1930` and `:1522` (`memoizedSignatureTrivial`);
  - `LssInfer.elm:123-155` (`signatureFor`), `:398-428` (`inferUnit`), `:553`, `:1611`;
  - `Solver/Monomorphize.elm:1398-1410` and `:2888`, `:2978-2997`;
  - the callers `Translate.elm:2343-2357` (`needsPapSlow`, `lssFastOk`) and `instantiateLss`.
- **Change:**
  - Both tables become `Kv Int`. Add `signatureForId : GlobalRef -> S -> ( Sig, S )`, and have the call path resolve
    the ref once.
  - Move the `gkey` String into the crash branch (it is strict today).
  - `inferUnit` mints ids for its members and for placeholder globals.
  - The report folds iterate over `List.range 0 (size-1)`. The "first match" at `:2978` becomes the match with the
    lowest id, which is the lowest `toComparableGlobal`, and so deterministic.
- **Why output-neutral:** the same memo semantics (`==` on globals ⇔ equal ids). Only report text can change, and only
  when two globals share a name suffix; say so in the commit.
- **Test:** `LssSigFlowTest`, `LssRegIdentityTest`, `CaptureQualTest`, the Solver directory, `bootstrap`.
- **Traps:**
  - Placeholders for globals that have no node need ids, so use `mint` (threaded `S`), never `idOf`.
  - `memoizedSignatureTrivial` is pure; there, `idOf` returning `Nothing` means "no signature yet", which is what it
    means today.
- **Size:** M, ~200.

**4.5 `schemeMono`, `nodeResolution`, `specCountByGlobal` by id**
- **Where:** `Engine.elm:478/488/3119-3136`, `:1922`, `:1935`, `:139-147` (`specIdsForGlobal`, whose callers pass
  `gkey`), `:2745-2796` (`enqueueSpecKeyed`); `Solver/Monomorphize.elm:4078-4104`; `Translate.elm:2500-2555`.
- **Change:**
  - The three tables become `Kv Int`.
  - `cachedSchemeMono`, `computeSchemeMono`, `lookupSchemeMono`, `putSchemeMono`, `specIdsForGlobal` and
    `resolveGlobalNode` take the id.
  - `enqueueSpecKeyed` mints the id of its `Mono.Global` (it covers `Accessor`).
  - Delete the `toComparableGlobal` builds at these sites.
- **Why output-neutral:** an injective key replaces an injective key, and these tables are get/insert only.
- **Test:** `EngineSpecWatchdogTest` (budget via `specCountByGlobal`), `GroundAliasMemoTest`, `CaptureQualTest`,
  `LayoutQualTest`.
- **Traps:** `specCountByGlobal.ids` order is per key and unchanged (read at `Translate.elm:6837`). It is kept only
  with LSS on.
- **Size:** M, ~120.

**4.6 Registry `countByGlobal`**
- **Where:** `Registry.elm:94-118,148,208`, `Prune.elm:371`, `Subst/Monomorphize.elm:278`.
- **Change:** `Dict String Int` becomes `Kv Mono.Global Int`. Add `Mono.SpecializationRegistry`'s field type.
  Delete `bumpCountByGlobal`'s String build.
- **Why output-neutral:** get/update only.
- **Test:** `RegistryTest`/`SpecBudget*` tests (grep `createdCount`), and the `ECO_MONO_ENGINE=subst` E2E smoke
  (both engines share this).
- **Traps:** the subst engine compiles against the same record, so build both.
- **Size:** S, ~30.

**4.7 Delete the leftovers**
- **Where:** grep `TOpt.toComparableGlobal` and `Mono.toComparableGlobal` in `Solver/`.
- **Change:** remove the builds whose only purpose was a table key. Keep:
  - LSS member keys (`"g|"`/`"c|"`), which `varSuccPass` parses back (`Solver/Monomorphize.elm:1161-1168`);
  - port keys (`Translate.elm:1048-1087`);
  - census and report strings.

  `TOpt.globalHash` is already gone (3.11). `Mono.globalHash` and `stringHash` stay until 5.6 (`specKeyHash` uses
  them).
- **Why output-neutral:** deletion only.
- **Test:** compile, plus the Solver directory.
- **Size:** S.

Phase 4 stop: nothing in Phase 4 is large. The §5.3 "names hashed once" item does **not** apply to globals without
changing `TOpt.Global` in artifacts. It reduces to "one hash per reference" (4.4, 4.5). Record `kv4`; expect ≤ 0.5 %.

#### Phase 5 steps (implementation-ready)

**5.0 Measure first** (§2.5, and the gate for 5.5-5.8)
- **Done 2026-11-27:** numbers in §2.5. The census was removed after G5 (it lives in
  `/tmp/kvsurvey/p5-census-removed/` for this session only).
- **Where:** an instrumented stock-Elm copy (E.5 method), or an env-gated census in `Intern.elm` and the
  `layoutMap*`/`specMap*` wrappers, reported on stderr.
- **Change:** record the following.
  1. The per-probe scan cost `Σ bucket² / entries` for `Intern`, the registry, `callMemo`, the instance `SpecMap`s,
     `ctorShapes` and `typeIds`.
  2. Which types collide: names of equal lengths, records, lambda-set variants, `MVar` leaves.
  3. `hashCons` probes and hits.
  4. **Smart-constructor calls per module, inside the interner and outside it.**
  5. The tree-size histogram of probed types (capped at 256).
  6. **Post-mono `LayoutMap`/`SpecMap` ops per table, with key tree size.**
  7. The stale-hash pairs of (c).

  Write all of it into plan §2.5.
- **Why output-neutral:** report-only.
- **Test:** none; check the numbers reproduce D.1 (248,9xx spec hashes, 194,8xx sharing).
- **Traps:** do not mutate the live tree during a timed triple. Remove the instrumentation before 5.1.
- **Size:** S (throwaway).
- **Gate G5:** go on to 5.5 only if `#probes × ~220 ns` (623→405) plus the projected table gains clearly exceed
  `#non-interner constructions × children × ~100 ns` plus `#post-mono map ops × form-walk cost`.

**5.1 Forms and the oracle**
- **Done, then removed 2026-11-27:** `SpecForm`/`LayoutForm` and `MonoKeyFormTest` were built and the census found
  0 mismatches, but with G5 failed nothing would use them, so they were deleted with the census (stop point 4).
- **Where:** `Mono.elm` (new `SpecForm`, `LayoutForm`, `specFormOf`, `layoutFormOf`), a new `MonoKeyFormTest.elm`,
  and the `ECO_MONO_FORM_CENSUS` hook in `Intern.elm`.
- **Change:** as in (c). Production code does not use the forms yet.
- **Why output-neutral:** unused.
- **Test:** the fuzz test, and the census over a self-compile, which must report 0 mismatches.
- **Traps:**
  - The `LPartial`-anywhere rule: the form is the **exact** type.
  - `Dict` `==` compares contents.
  - A record's field set must be compared in full (`eqFieldsBy` checks the size).
- **Size:** S-M, ~250 including tests.

**5.2 Make stored hashes honest**
- **Done 2026-11-27:** `peelArgs` rebuilds with `mFunction`; out.mlir unchanged, so no XFAIL was needed. The
  regression test is in `tests/Compiler/IR/MonoTest.elm`.
- **Where:** `Mono.elm:4058-4074` (`peelArgs`), and the hand-built `MList 0`/`MCustom 0` in tests.
- **Change:** `peelArgs` rebuilds with `mFunction anno …`. Tests use the smart constructors.
- **Why output-neutral:** expected identical. If out.mlir changes, the stale hash was making a layout/spec lookup miss
  at `Expr.elm:2186`, which is a bug. Per the project rule, expose it as an XFAIL test first and commit the fix
  separately.
- **Test:** census stale-pair count = 0; `IntrinsicsListConsTest`, `IntrinsicsJsArray2Test`.
- **Size:** S.

**5.3 TypeTable on `Kv`; delete `hashT`/`mix`**
- **Measured and reverted 2026-11-27: `hashT` stays, as an accepted exception to hashing rule 1.** Every
  rule-compliant form was slower on a fixed input (KV4r and the kept `hashT` build: 73.6-74.2 s wall, parse/check/build
  27.3 s):
  - `Kv (Can.Type Name)`: 84.3/82.9 s, parse/check/build 37 s. The bounded native walk makes large types that share a
    long prefix (functions over one big record, expanded aliases) collide, and `==` then compares them.
  - `Kv` keyed by the row with child ids (children interned first): 81.3/81.6 s. One `Kv` lookup per node on every
    `ref`.
  - One `Hash.hash` per node over the child hashes, with the old `HashMap`: 79.9/79.0 s. A native call and a small
    allocation per node costs more than `hashT`'s inlined arithmetic.

  All four were output-identical. The real fix is still §5.4 proper (`Can.Type` interning), out of this plan.
  `fe-opt-loop.md` `kv5` has the table. `TypeTableTest` gained three tests from this work: `NoArrow` vs `Arrow`,
  which the row writes as the same slot number; `refMaybe` on a type whose children are all present; and the
  children-first id order.
- **Where:** `IR/Typed/TypeTable.elm:126-197` (Builder/`intern`), `:380-425` (`TypeTable`, `refMaybe`), and
  `:700-812` (`hashType`, `hashTypeElm`, `mix`, `hashName`, `hashHome`, `hashT`).
- **Change:** `ids : Kv (Can.Type Name) Int`. Use `Kv.get`/`Kv.insert` instead of `getHashed`/`insertNew`, and delete
  the hash code (~110 lines).
- **Why output-neutral:** ids come from `count`, in intern order, and the rows come from `rev`. The artifact bytes are
  unchanged.
- **Test:** `TypeTableTest`, typed-graph round-trip tests, and a cold build comparing `~/.eco` artifact bytes for a
  small package plus self-compile out.mlir.
- **Traps:**
  - Natively, `Hash.hash` reads only 256 items and 16 levels, so big record types collide more than with `hashT`
    (a full walk). On JS there is no item bound. Measure `internTypesFromLocalGraph` (4.1 %) and `hashT` (1.3 %)
    before and after.
  - The real cost (two full lookups per type occurrence: pre-pass plus `ref`) remains. §5.4 proper, an id from a
    hash-consed `Can.Type`, needs `Can.Type` interning across the type checker, canonicaliser and decoders, and is
    **out of reach here**.
- **Size:** S, -110/+20.

**5.4a Opaque `LayoutMap`/`SpecMap`/`SpecKeyMap`**
- **Done 2026-11-27.** `MonoGraphIntegrity` read the registry through `HashMap`, so `specKeyMapToList` and
  `specKeyMapIsEmpty` were added for it.
- **Where:** `Mono.elm:778-1071`, and any consumer that touches `HashMap` on them (none found: all go through the
  wrappers).
- **Change:** make each a distinct opaque type, still over `Data.HashMap`.
- **Why output-neutral:** types only.
- **Test:** compile both engines.
- **Size:** S.

**5.4 Small type-keyed memos: `aliasMemo`, `groundLoads`**
- **Done 2026-11-27:** both on `Kv Engine.AliasKey`; `AliasKey.hash`, `aliasKeyHash`/`aliasKeyEq`, `Store.mix` and
  `groundHash` are deleted (`isGroundNoArrow` keeps the old eligibility). Mono time unchanged.
- **Where:**
  - `Engine.elm:478-542` (`AliasKey`, `aliasKeyHash`, `aliasKeyEq`, `putAliasVerdict`);
  - `Store.elm:3363-3510` (`mix`, `groundHash`, `groundHashList`, `aliasKeyOf`);
  - `Store.elm:429-434` (`groundLoads`).
- **Change:**
  - Drop `AliasKey.hash`. The tables become `Kv AliasKey v`, whose `==` equals `aliasKeyEq`: the same fields,
    compared with `==`.
  - `groundHash` becomes `isGroundNoArrow : Can.Type -> Bool` (the same `-1` conditions).
  - Delete `Store.mix` and `aliasKeyHash`/`aliasKeyEq`.
- **Why output-neutral:** the same equivalence. The verdict is the interned type, as before.
- **Test:** `GroundAliasMemoTest`.
- **Traps:** `args` is walked per probe (bounded natively, unbounded on JS). These tables hold ~1k entries, so this is
  fine.
- **Size:** S, -90/+30.

**5.5 Spec- and layout-keyed tables onto forms (still the old `MonoType`)**
- **Where:** the `Mono.elm` wrappers only.
- **Change:**
  - `SpecKeyMap` becomes `Kv ( Global, SpecForm ) v` (it has no fold).
  - `SpecMap`/`LayoutMap`/`LayoutSet` become SeqDict wrappers as in (d).
  - Delete `specKeyHash`, `specKeyEq`, `Mono.globalHash` and `stringHash`.
- **Why output-neutral:** the 5.1 census proves form `==` ⇔ key equality on the run's own types, 5.2 removed the
  stale hashes, and the order semantics are those of (d).
- **Test:** the whole `tests/Compiler/Monomorphize`, `tests/Compiler/MonoOpt`, `MonoCtorLayoutIntegrity`,
  `MonoGraphIntegrity`, both engines, `bootstrap`.
- **Traps:**
  - Each op now walks its key to build the form. That is **expected to be slower** until 5.7. Record the cost and
    do not stop here.
  - `layoutSetUnion` folds `b` into `a`, so the order is kept.
  - `NullableMaybe`'s candidate order comes from `Analysis.elm:577` via `customTypes`. Diff the
    `ECO_STAGING_REPORT` and `nullable` lists (`Steps.elm:563`) before and after.
- **Size:** M, ~250.

**5.6 Interner on `Kv`**
- **Where:** `IR/Mono/Intern.elm` (all of it).
- **Change:**
  - `Intern = Intern (Kv MonoType MonoType) (Kv MonoType MonoType)`, with exact `==` on both.
  - Delete `Canon`, `canonOf`, `eqExactAgainst` and `eqFieldsAgainst`. Keep `eqExact` as `==` for the test hook.
  - `size` and `entries` use `Kv.size`, which is O(1).
- **Why output-neutral:** the same exact-equality sharing. Sharing never affects correctness (module doc).
- **Test:** `MonoComparableKeyEncodingTest`, the Intern tests, self-compile.
- **Traps:** with plain children, `Hash.hash` walks the whole type (up to 256 items) per probe, so this can be
  **slower** than today. Land it together with 5.7, or measure it alone only to size 5.7.
- **Size:** S, ~-150/+60.

**5.7 The representation change: `Hashed` children, no stored hash** (**L**)
- **Where:**
  - `Mono.elm`: the type, the smart constructors, `decompose`, `peel`, the join/overlay/widen walkers, `typeNodes*`
    and `toComparable*`;
  - every pattern site: 692 in 44 `src` files and 246 in tests;
  - the interner-aware builders in `Zonk`, `TypeSubst`, `Store`, `Engine` and `Intern.widenSetsGo`.
- **Change:**
  - Constructors as in (b).
  - Smart constructors take plain children and wrap them with `Hash.hashed`. Add `mListH` and the like for
    canonical handles.
  - `hashCons : MonoType -> Intern -> ( Hashed MonoType, Intern )`.
  - Add accessors (`listElem`, `fnArgs`, `fnRet`, …) to keep pattern churn mechanical.
  - Delete `hashBase`, `packHashes`, `mixHash`, `layoutHashOf`, `specHashOf`, `annoHash` and `leafKeyTag`. The leaf
    rules move into `*FormOf`.
  - Keep `eqKeySpec` and `eqKeyLayout` only as the oracle inside `MonoKeyFormTest`, moved to the tests tree.
- **Why output-neutral:** `==` is still structural (`Hashed` `==` compares the hash, then the value). Every table is
  keyed by forms (5.5) or by exact `==` (5.6). No output reads the deleted `Int`; grep `Debug.toString` on types in
  emitted code (EraseWrappers prints types for `Debug.toString`, so check that the printed text does not include
  `Hashed`, since `Debug.toString` prints the value alone, HEAP_089).
- **Test:** everything under `tests/Compiler/IR`, `Monomorphize` and `MonoOpt`, the 5.1 census, `bootstrap` (Stage 1
  runs `Hash.hashed` on JS, so time the bootstrap too), E2E `full` once at the end.
- **Traps:**
  - JS `Hash.hash` has no item bound and treats each list cell as a level. A `Hashed` part still stops the walk, so
    it is fine.
  - `Dict Name (Hashed MonoType)` changes `Dict.map` call sites.
  - Allocation goes up by 24 bytes per `Hashed` (HEAP_089), so watch minor GC, which is judged on GC time (memory).
- **Size:** **L**, ~1,500-2,500 lines touched. Split it into commits that each compile: Mono.elm and Intern first,
  then the engines, then MonoOpt, then codegen, then tests. Output can be checked only at the end of the split.

**5.8 Forms cached in the interner; mono tables use them**
- **Where:** `Intern.elm` (`formsById`, `formsOf`), `Registry`, `Engine` (`lookupCallMemo` `:3142`, `putCallMemo`
  `:3150`), and `enqueueSpecKeyed`.
- **Change:**
  - Compute forms at a miss from the children's cached forms. Intern the form nodes.
  - `specFormOf` checks `formsOf` first.
  - The registry `mapping` and `callMemo` become `Kv ( Int {- gid -}, SpecForm )` when the caller holds a
    `GlobalRef` (Phase 4).
- **Why output-neutral:** the same forms, now cached.
- **Test:** as for 5.5, plus the census.
- **Traps:**
  - The cache holds only canonical types. A non-canonical key falls back to the walk, which is correct, only
    slower.
  - Do not merge the forms into the interner's main `Kv` (C.2: −11 %).
- **Size:** M, ~200.

**5.9 Post-mono layout tables** (only if 5.0 item 6 says they matter)
- **Where:** `MonoGraph.repr` (carries a `ReadOnly` intern), and `layoutFormOf`'s fallback.
- **Change:** pass the frozen interner to MonoOpt and codegen, so that canonical keys hit `formsOf`.
- **Why output-neutral:** caching only.
- **Test:** the MonoOpt tests and codegen E2E.
- **Size:** M.

**5.10 `Hashed` names in `MCustom`/`MRecord`** (§5.3, optional)
- **Change:** share a `Hashed ( Canonical, Name )` per type constructor, minted in the interner. This is worth about
  27 ns per hashed node (D.2: 65 → 38).
- **Size:** M.

#### Risks and stopping points

**Outcome (2026-11-27): G5 failed, and Phase 5 stopped after 5.4 (stop points 2 and 4).**
- **The most 5.5-5.8 could gain** is `Intern.hashCons`, 3.5 % of the self-compile's samples inclusive (about 2.5 s).
  Almost all of its scan cost (1.82 M of 1.91 M colliding pairs) is pairs that are equal under the key, which only an
  exact-type hash splits.
- **The cost side:** 5.7 needs a native hash per construction, and 10.4 M constructions go through the interner
  alone. The ones outside it could not be counted. Step 5.3's measurement priced a native hash call per node
  above the Elm arithmetic it replaces (+4.7 s for TypeTable's walks alone).
- **Recorded as accepted exceptions to hashing rule 1,** with these numbers:
  - `MonoType`'s packed `Int` hash and `mixHash`;
  - TypeTable's `hashT`.
- **Kept:** 5.2, 5.4a and 5.4. `kv5`: output-neutral, KV5 72.07 s against KV4r 72.74 s on the same input.
- **Plan-end wall time** (same input, median of 3): baseline KV0 77.25 s, Phase 0 KV1 73.68 s, final KV5 72.71 s.
  That is −5.9 % over the whole plan and −1.3 % for Phases 1-5, so Phase 3's +2.5 % residue is gone
  (`fe-opt-loop.md` `kv5`).


- **Large steps:**
  - **5.7** is L. It touches nearly every module that matches on `MonoType`, its output can be verified only when
    the whole split lands, and it adds a `Hashed` allocation per child to every construction outside the interner.
  - 5.5 and 5.6 are M/S but **slower on their own** (per-op walks), so they are worth landing only together with
    5.7-5.8.
  - Everything in Phase 4, plus 5.1-5.4, is S/M, independent, and output-neutral by construction.
- **What can be won:**
  - The intern probe is 3.4-4.6 % of a self-compile (~2.6-3.5 s at 76 s). The mocked 623 → ~405 ns is about a third
    of that, **~1 s**.
  - TypeTable (5.4 % of a self-compile) gains only what a `Kv` with walker hashing gains over `hashT` (5.3). Its
    large part, §5.4 ids, needs `Can.Type` interning, which is not in this plan.
  - The registry, `callMemo` and the memos are ≤ 0.2 %.
  - The post-mono `LayoutMap` family **could regress**: today it costs an O(1) hash read, and after the change a
    form walk per op.
- **The cost that could cancel it:** ~10^7 constructions (A.1) × the share built outside the interner × ~100 ns per
  `Hashed` child, plus 24 B × children of extra allocation. If even 10 % of constructions with ~1.5 children each are
  outside the interner, that is ~0.15 s, plus GC time. If most post-mono `LayoutMap` keys are rebuilt, the form walks
  could cost about as much as the intern gain.
- **Recommended stopping points:**
  1. **Do Phase 4 (4.1-4.7) and Phase 5's 5.0-5.4 unconditionally.** They are cheap, rule-compliant (they delete
     `hashT`/`mix`, `Store.mix`/`groundHash`, `AliasKey.hash` and the stale `peelArgs` hash) and output-neutral.
  2. **Stop at G5** unless 5.0 shows that the construction count outside the interner and the post-mono map traffic
     are small enough for 5.5-5.8 to net ≥ 1 %.
  3. If G5 passes, treat 5.5 + 5.6 + 5.7 + 5.8 as one arc with a single benchmark at its end. Only 5.0's
     measurements predict it.
  4. If the arc ends flat or worse, revert to the post-5.4 state. What then remains under rule 1, the packed `Int`
     and `mixHash`, is recorded in the plan as an accepted exception with the 5.0 numbers, rather than kept as a
     half-finished representation.
- **Determinism traps (rule 5):**
  - Any new `Kv.foldl` must produce an order-free result.
  - The `lssSignatures` report folds go by id (4.4).
  - SeqDict, not `Kv`, for every table with a fold in (d).
  - Global ids are sorted-order ranks, never hash-derived.

---

## Appendix A. The compiler's key-value structures

### A.1 Census (cold self-compile)

Measured on a cold self-compile of the compiler (`--optimize`, solver + LSS; 85.7 s wall: parse/check 32.7 s,
monomorphization 32.9 s, MLIR codegen 10.7 s): a `perf` profile with call stacks (cost = share of samples with that
code anywhere on the stack; the run with call stacks had the LSS report on, which inflates mono's total), plus a
throwaway stock-Elm copy of the compiler logging each structure's size at the end of its life (output
byte-identical to the normal build's).

| # | Structure | Container today | Key | Size in a self-compile | Access pattern | Cost |
|---|---|---|---|---|---|---|
| 1 | Mono hash-cons table (`IR/Mono/Intern`) | `Data.HashMap` | `MonoType`, packed hash in the node | **381,542**, whole run | get-or-insert, ~99 % hits, ~10^7 probes (Sep figure) | **4.6 %** |
| 2 | `TypeTable.Builder` (per module) | `Data.HashMap` | `Can.Type`, hash **not** cached: full walk + name hashing per op | median 295, p90 1,443, max 9,749 (285 modules) | built by get-or-insert, then frozen and read | **4.5 %** (hash walk alone) |
| 3 | Type-checker union-find (`IO.ioRefsPoint`) | `Array` (dense) | dense `Int` | per module median 3,600, p90 38.7k, max 1.49M | interleaved push/read/path-compression writes | UF total **3.1 %** |
| 4 | Mono union-find (per work item) | `Array` (dense) | dense `Int` | per item median 67, p90 399, max 52.8k; 49,939 items, 9.0M cells | interleaved, discarded per item | (in #3) |
| 5 | LSS member families (`Engine`) | `Dict String Int` | String | ~10^4 | interleaved | **0.83 %**, all from an O(n) `Dict.size` (§2.1) |
| 6 | Bytecode attribute/type tables (elm-mlir `AttrType`) | `Dict String Int` | serialized Strings 50-200+ chars | ~53k attr dicts, 27 types; 0.9M ops | insert-if-absent then lookup per op | 0.94 % |
| 7 | Bytecode string table | `Dict String Int` | symbols 20-80 chars | ~52k | as #6 | 0.42 % |
| 8 | Specialization registry `mapping` (+ `reverseMapping`) | `Data.HashMap` + `Array` | `SpecKey` (global + `MonoType`) | **49,938** | get-or-create, append-only ids | ~0.15 % |
| 9 | LSS member table `byKey` | `Dict String Int` | member-key Strings, up to KB, long shared prefixes | **71,043** | get-or-create | 0.17 % |
| 10 | `lssSignatures` / `toptNodes` | `Data.HashMap` | `TOpt.Global`, hash recomputed per call | 11,063 / 13,980 | signatures interleaved; `toptNodes` built once, read | small |
| 11 | Global-keyed String tables (`specCountByGlobal`, `countByGlobal`, `nodeResolution`, `schemeMono`) | `Dict String` | `toComparableGlobal` String built per lookup | ~10k / 10k / 10k / 4k | interleaved | small each |
| 12 | Checker scope `Env` (`Solve.elm` CLet) | `Dict String Variable` | short names | 52,957 rebuilds, median 29, max 275 | **rebuilt in full** per scope (§2.2) | ~0.2 % |
| 13 | Canonicalize `env.vars` (`addLocals`) | `Dict String Var` | short names | 40,228 rebuilds, median 91, max 317 | **rebuilt in full** per scope (§2.2) | low |
| 14 | Mono run-wide memos (`callMemo`, `aliasMemo`, `superTable`) | `Data.HashMap` / `Dict Int` | `SpecKey` / `AliasKey` (cached hash) / `Int` | 2,730 / 1,044 / 1,085 | mostly hits | small |
| 15 | Per-unit small maps (mono `memo`, `groundLoads`; codegen `definedSsaVars`, `varMappings`) | `Dict Int`, `HashMap`, `Set String`, `Dict String` | `Int` / `AliasKey` / `"%N"` / names | median 2 / 0 / 5 / 2; p99 5 / 38 / 46 / 9 | interleaved; `definedSsaVars` write-only but one guard (§2.3) | small |

Other figures: 285 modules checked; 49,938 specializations; LSS members 85,823 (71,043 interned), signatures
11,063; MLIR output 51,219 functions, 893,218 ops, ~53k distinct attribute dicts, ~52k symbols, SSA values per
function median 4 / p90 21 / p99 56 / max 2,626. Rows 6 and 7 were counted from the printed MLIR, not from the
elm-mlir tables themselves. Registry buckets: 49,938 entries, 49,263 distinct hashes, largest bucket 8.

### A.2 Where map code spends a self-compile

`Dict` operations appear in 18 % of samples (inflated by `Dict.foldl` frames whose callbacks do the work); the
hash-cons probe 4.6 %; TypeTable's `hashT` walk 4.5 % (its String hashing through `Eco.Hash.stringWithSeed` ~3 %);
union-find 3.1 %; `Data.HashMap` operations 4.4 %; `Array` operations 1.4 %.

### A.3 Keys and access patterns

- By key kind: **cached-hash structured keys** (#1, #8, #14) are the hottest; **uncached structured keys** (#2,
  #10) are second (#2 is hot only because its hash walks the type); **dense Ints** (#3, #4) are the highest-volume
  and already right; **Strings** (#5-7, #9, #11-13, #15) are numerous but mostly 10^4-10^5 entries or small scopes.
- By access pattern: **built once then frozen**: #2 (after its get-or-insert build), `toptNodes`, the codegen
  layout tables. **Write-mostly**: the registry's id array, `definedSsaVars`. **Interleaved throughout**: the rest,
  dominated by get-or-insert interning with high hit rates.
- **No table that would move to `Kv` iterates in an order that matters**: `Intern` only gets, inserts and sizes;
  TypeTable and the bytecode tables keep their order in separate lists (`rev`, `ordered`, `attrEntries`);
  `toptNodes` is folded into a `Dict` that re-sorts. `Intern.entries` calls `HashMap.size` after every interned
  node, so a replacement must keep an O(1) size.

---

## Appendix B. Container benchmarks

All structures were written in Elm on eco/system's primitives and run on eco's native backend; ns per operation,
median of 5 timed runs after a warm-up, each scenario in a fresh process. Structures: E.4.

### B.1 Round 1: short String keys, probes reusing the stored key objects

Keys `"Mod.Sub.name" ++ i` (13-19 chars); hash-keyed structures get them as `Hashed String` made once, so a hit is
a pointer comparison. Inserts in order, reads/updates/removes in a shuffled order; churn = insert + remove + get on
a sliding window. `Dict`'s insert and miss figures are flattered by near-sorted keys.

**n = 1,048,576**

| | insert | get-hit | get-miss | update | remove | churn |
|---|---:|---:|---:|---:|---:|---:|
| Dict | 395 | 470 | 150 | 984 | 1,785 | 798 |
| SeqDict | 535 | 219 | 164 | 952 | 1,186 | 628 |
| HashedDict | 545 | 102 | 89 | 921 | 1,125 | 454 |
| HashMap (compiler) | 1,046 | 494 | 408 | 1,361 | 1,940 | 1,364 |
| **Hamt** | **402** | 98 | 80 | **549** | **463** | **332** |
| Champ | 459 | 116 | 89 | 574 | 485 | 376 |
| ChampSmall | 468 | 113 | 92 | 663 | 489 | 386 |
| Patricia | 659 | 452 | 378 | 867 | 814 | 728 |
| **Frozen** (build) | 669 | **48** | **34** | – | – | – |
| Sorted (build) | 605 | 378 | 422 | – | – | – |

**n = 32,768**

| | insert | get-hit | get-miss | update | remove | churn |
|---|---:|---:|---:|---:|---:|---:|
| Dict | 308 | 257 | 117 | 487 | 884 | 451 |
| SeqDict | 243 | 113 | 55 | 522 | 669 | 416 |
| HashedDict | 215 | 60 | 31 | 440 | 608 | 368 |
| HashMap (compiler) | 411 | 214 | 153 | 558 | 900 | 649 |
| **Hamt** | **155** | 58 | 27 | 259 | 253 | **200** |
| Champ | 186 | 62 | 28 | 257 | 241 | 201 |
| Patricia | 204 | 197 | 170 | 332 | 333 | 337 |
| **Frozen** (build) | 340 | **31** | **21** | – | – | – |
| Sorted (build) | 296 | 98 | 89 | – | – | – |

**n = 1,024** (insert / get-hit / get-miss / update / remove / churn): Hamt 85 / 12 / 7 / 74 / 83 / 77; Champ 99 /
13 / 7.5 / 77 / 79 / 79; Patricia 64 / 45 / 38 / 86 / 81 / 100; HashedDict 127 / 15 / 7.5 / 132 / 306 / 182; Dict
188 / 115 / 83 / 170 / 370 / 210; HashMap 176 / 56 / 47 / 187 / 331 / 274; Frozen 231 (build) / 10 / 5.5.

**Small maps** (insert / get-hit / remove / churn):

| | n = 8 | n = 64 |
|---|---|---|
| Dict | 37 / 21 / 55 / 57 | 75 / 38 / 130 / 100 |
| HashedDict | 63 / 7.5 / 202 / 130 | 83 / 8.5 / 259 / 154 |
| Hamt | 34 / 6.5 / 28 / 38 | 56 / 8.0 / 48 / 52 |
| Patricia | **13** / 10 / **15** / **34** | **22** / 13 / **32** / 58 |

Findings: Hamt = Champ within ~10 % (CHAMP's split arrays buy nothing: the `Data`/`Sub` slot tag costs nothing).
Dropping SeqDict's insertion order is the whole win over HashedDict: same reads, inserts 1.3-1.5x, updates 1.7x,
removes 2.4-3.7x, churn 1.4-3.5x faster. Patricia wins writes at 8-64 entries (2-3x) and loses reads 3-4x from ~1k
up (log2 n depth). Frozen halves reads at 32k-1M; its build costs ~1.5x Hamt's insert; break-even ~5-7 reads per
entry at 32k-1M, ~70 at 1k. Sorted never wins; ChampSmall never pays. Caveat that turned out to matter: every probe
here reused the stored key object, so hashing and equality were free; round 2 removed that.

### B.2 Round 2: compiler-shaped scenarios, fresh keys, measured sizes

One mock per census structure (A.1), at its measured size distribution. **Every operation gets a fresh key
object**, equal to the stored one where it repeats; `Hashed`-keyed structures call `Hash.hashed` on it inside the
timed loop, SeqDict hashes it, `Dict` compares it. Type terms are hash-consed bottom-up like `MonoType` (canonical
`Hashed` children). **Current** = the structure the compiler uses today.

| Scenario (#) | **Current** | Best | Current / best | Dict | SeqDict | HashedDict | HashMap | Hamt | Champ | Patricia | Hamt→Frozen |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| intern: 381k terms, 3M probes (#1) | 623 (HashMap) | 411 (SeqDict) | 1.52x | – | **411** | 445 | 623 | 438 | 415 | 582 | – |
| TypeTable per module (#2) | 287* (HashMap) | 197 (SeqDict) | 1.46x* | – | **197** | 216 | 287 | 200 | 206 | 248 | 245 |
| registry: 50k (global, type) (#8) | 400 (HashMap) | 227 (Hamt) | 1.76x | – | 233 | 253 | 400 | **227** | 240 | 327 | – |
| memos: 2.7k, ~1 % misses (#14) | 157 (HashMap) | 80 (SeqDict) | 1.96x | – | **80** | 107 | 157 | 103 | 100 | 143 | – |
| member keys: 71k long Strings (#9) | 618 (Dict) | 288 (Champ) | 2.15x | 618 | 312 | 329 | 524 | 294 | **288** | 412 | – |
| bytecode attrs: 53k (#6) | 322 (Dict) | 134 (SeqDict) | 2.40x | 322 | **134** | 162 | 268 | 152 | 153 | 242 | – |
| bytecode strings: 52k (#7) | 302 (Dict) | 129 (SeqDict) | 2.34x | 302 | **129** | 153 | 256 | 141 | 146 | 228 | – |
| `toptNodes`: 14k, 500k reads (#10) | 185 (HashMap) | 76 (SeqDict) | 2.43x | 218 | **76** | 105 | 185 | 93 | 97 | 167 | 117 |
| global tallies: get-then-update (#11) | 460 (Dict) | 213 (Hamt/Champ) | 2.16x | 460 | 280 | 313 | 440 | **213** | **213** | 293 | – |
| scopes (#12/13) | 90** (Dict) | 73 (Hamt) | 1.23x** | 90 | 76 | 90 | 120 | **73** | 79 | 84 | – |
| small maps (#15) | 78 (Dict/Set) | 66 (Patricia) | 1.18x | 78 | 69 | 87 | 98 | 72 | 78 | **66** | 197 |

\* the mock hashes TypeTable keys in O(fields); the real compiler walks the whole `Can.Type`. \*\* insert-into-scope
only; the compiler rebuilds the whole scope per name (§2.2), not modelled.

Dense `Int` union-find (ns per cell; checker sizes divided by 4):

| | **Array (current)** | IntHamt | Dict Int | IntPatricia |
|---|---:|---:|---:|---:|
| checker per module (#3) | **512** | 1,050 | 2,019 | 2,066 |
| mono per work item (#4) | **174** | 238 | 537 | 449 |

Findings: with fresh keys SeqDict wins or ties 7 of 11, because it hashes the plain key while every `Hashed`-keyed
structure first allocates a `Hashed` wrapper per operation; Hamt/Champ stay within ~10 % and win the update-heavy
table (#11, -24 %). Every current String-keyed `Dict` table is 2.2-2.4x off the best, every current `Data.HashMap`
table 1.5-2x. A frozen table never pays when the key is hashed fresh per read (even at ~36 reads per entry, #10).
Patricia's small-map win (4 %) is within noise; it loses 1.4-2.2x at scale. None of the tables SeqDict won needs
its ordering (A.3), so a plain-key Hamt takes SeqDict's reads and Hamt's writes (C.3).

---

## Appendix C. Hash-consing, canonical keys and interning

### C.1 Plain vs hash-consed keys

ns/op; `PTy` is the same type with plain children (shared by reference), `Ty` has canonical `Hashed` children.

| Scenario | Plain `PTy` on SeqDict | Hash-consed `Ty` on SeqDict | SeqDict on `Hashed Ty` | HashedDict | HashedDict, whitelisted | Hamt (`Hashed Ty`) |
|---|---:|---:|---:|---:|---:|---:|
| intern (#1) | 4,557 | **394** | 469 | 443 | 464 | 431 |
| TypeTable (#2) | 4,078 | 204 | 213 | 223 | 213 | **200** |
| registry (#8) | 3,733 | **233** | 260 | 267 | 267 | 240 |
| memos (#14) | 2,747 | **80** | 107 | 107 | 107 | 103 |

- **Hash-consing is worth 10-34x.** A plain key is hashed by walking its whole tree (to the bounds of 256 items, 16
  levels) on every probe.
- **HashedDict's wrapper type costs nothing** (= SeqDict keyed by `Hashed` directly). Adding its functions to the
  inline whitelist (`eco-config.json` `inline.whitelist`) removed the `HashedDict.insert` calls and changed nothing
  measurable; `get` was already inlined by cost.
- HashedDict trails hash-consed `Ty` on SeqDict by 5-33 % because it wraps the **top** node per probe: an
  allocation, and one more indirection on every stored-key comparison. `Hashed` belongs on the children.
- The type guarantees "hashed", not "hash-consed": `Hash.hashed` twice on equal values gives two objects.

### C.2 Canonical keys and tables keyed by interned values

Probing with the canonical interned object itself (the same object each time it repeats):

| Keys | intern (#1) | TypeTable (#2) |
|---|---:|---:|
| fresh node, SeqDict | 394-406 | 198-204 |
| fresh node wrapped per probe, HashedDict | 433-448 | 217-223 |
| fresh node wrapped per probe, Hamt | 416-441 | 198-210 |
| canonical node, SeqDict (no stored hash: walker per probe) | 287-298 | 138-139 |
| **canonical `Hashed`, HashedDict** | **146-157** | **41-42** |
| **canonical `Hashed`, Hamt** | **124-136** | **34-35** |

Tables keyed by interned values (one interner for the run): a run-wide memo over the 3M-probe intern stream
(381k distinct), and per-module TypeTables (285 tables, measured sizes):

| Table | Run-wide memo | Per-module TypeTable |
|---|---:|---:|
| `Array` indexed by the interned id | **47** | 203 (a full-range `Array` made per module) |
| `Int`-keyed Hamt on the id | 85 | **28** |
| InternedDict (Hamt accepting only `Interned` keys) | 104 | 45-46 |
| Hamt on canonical `Hashed` | 124 | 34 |
| `Dict Int` on the id | 176 | 89 |

Keys arriving fresh (intern, then the table):

| | Run-wide memo | Per-module TypeTable |
|---|---:|---:|
| combined interner with value slots (one walk) | **493** | 343 (slots tagged by module) |
| interner, then `Array` / `Int` Hamt by id | 507 | **309** |
| interner, then InternedDict | 592 | 318 |
| *interning alone* | 430 | – |
| *plain SeqDict / Hamt, no interning* | 398 | 198 |
| *`Data.HashMap` (today)* | 636 | 286 |

Findings: an `Int` id beats the interned key itself (no hash load, no `==` call); `Array` for run-wide dense
tables, `Int` Hamt for small or sparse ones. InternedDict pays ~11 ns for its `Interned` wrapper (id + `Hashed`).
Combining the interner with a table saves ~3 % run-wide and is 11 % slower per module (slot writes copy paths
through the big global trie); lifetimes and value types differ anyway. Interning on arrival is slower than a plain
SeqDict on fresh keys (493 vs 398, 309 vs 198): it pays only through later reuse.

### C.3 Interner variants (3M-probe intern stream)

| Interner | ns/op |
|---|---:|
| Hamt on `Hashed` keys, probe by hash + predicate (`getBy`), hashes a new value twice | 434 |
| same, the probe's hash reused on a miss (a spike kernel `hashedWithHash`) | 425 |
| plain-key Hamt, hashes a new value twice | 415 |
| **plain-key Hamt, hash reused** | **405** |
| *SeqDict, no interning* | 403 |

Plain keys (compare the probe with the stored value directly, not through its `Hashed` copy) are worth ~19 ns;
reusing the hash on a miss ~9 ns at this stream's 13 % misses (~1-3 ns at the compiler's 1-4 %).

### C.4 Where an intern probe's time goes

Isolated `perf stat` (each variant building only its own data; counts include GC helper threads):

| Interner | ns/op | instructions/op | cache misses/op | L1 misses/op | IPC |
|---|---:|---:|---:|---:|---:|
| plain-key interner, walker hash | 379 | 3,574 | 8.3 | 15.2 | 1.74 |
| node hash in Elm, `Int` name ids | 381 | 3,750 | 8.2 | 15.0 | 1.83 |
| node hash in Elm, `Hashed String` names | 409 | 3,784 | 7.9 | 16.4 | 1.96 |
| SeqDict | 420 | 3,666 | 9.2 | 15.7 | 1.61 |
| node hash in Elm, `String` names | 471 | 4,219 | 8.3 | 16.4 | 1.80 |

Profile of the plain-key interner: **GC and allocator ~28 %, trie walk 23 %, `Allocator::resolve` 14 %, key
equality on hits ~8 %, hashing proper ~6 %**.

---

## Appendix D. Hashing

### D.1 The corpus and the current `MonoType` hash

An instrumented stock-Elm copy of the compiler dumped its hash-cons table at the end of monomorphization during a
self-compile: 381,542 canonical `MonoType`s in interning order, children as references to earlier entries or inline
(472,061 DAG nodes in all, 2,197 distinct names). A lab reimplementing the compiler's current hash (`mixHash`, names
by length, `leafKeyTag` leaves, `annoHash`) reproduces the self-compile's own measurement (248,930 hashes, 194,849
sharing, largest 1,986), so the corpus is the real table:

| Current `MonoType` hash | Keys | Distinct hashes | Entries sharing a hash | Largest bucket | Ideal 26-bit hash |
|---|---:|---:|---:|---:|---:|
| spec hash | 381,542 | 248,897 | 194,886 (51.1 %) | 1,986 | ~2,163 sharing |
| layout hash | 114,193 | 73,358 | 48,016 (42.0 %) | 1,986 | ~194 sharing |

Chi² of each 5-bit chunk (levels 0-3; ~31 expected for a uniform hash): 3,144, 1,244, 1,532, 965. A table indexed by
the low 19 bits: chi² per bucket 44.5 (1.0 for uniform), fullest bucket 1,986. The 381,542 types have 114,193
distinct layout forms.

### D.2 Per-type hashing against the walker, and the walker's own costs

A mock hash-consed type, `type Ty = TPrim Int | TList (Hashed Ty) | TFun (Hashed Ty) (Hashed Ty) | TCustom String
(List (Hashed Ty)) | TRecord (List ( String, Hashed Ty ))`, 381,542 canonical terms and a stream of 3M fresh nodes
(top node fresh, children canonical). Spike kernels in `ValueHash.cpp`, all identity-checked to give exactly
`Hash.hash`'s number on all 3M nodes. The loop alone costs 2.7 ns, an empty kernel call 3.0 ns more.

| Variant (ns per node, two rounds) | Cold | Hot (2nd hash) | Instructions | Branches | L1 misses |
|---|---:|---:|---:|---:|---:|
| `Hash.hash` (the `eco.hash` op, calling the walker) | 82.0 / 82.0 | – | – | – | – |
| production walker (kernel call) | 84.7 / 83.7 | ~54 | 1,111 | 213 | 2.6 |
| walker with inline `resolveFast` | 77.0 / 76.7 | – | 989 | 183 | 2.6 |
| walker with `resolveFast` and child prefetch | 78.7 / 78.0 | – | 1,031 | 194 | 1.8 |
| **hand-rolled per-type v5 hash** (route B's code) | **63.3 / 61.3** | **~29** | **690** | **118** | 2.5 |

End to end, interning the 3M stream into a plain-key trie with each hash: `Hash.hash` 338 / 331, production walker
333 / 349, `resolveFast` 340 / 351, **hand-rolled 309 / 319** ns per probe (about 8 % faster). Cold, both variants
pay ~30 ns of memory latency per node that no per-type code removes.

Earlier, cheaper probes of the same question (a fresh `Ty`, 3M nodes): `Hash.hash` 91 ns; a model of an inline
`Hash.hashed` (inline `eco.hash` + a two-field constructor) 96; `Hash.hashed` today (walker + rooted allocation in a
kernel) 104, so an intrinsic for it would save ~8 ns. Node hashes computed in Elm ("route C", now ruled out by the
hashing rules): with `Hash.hash` of tuples and folds 78 ns (they allocate); plain `Bitwise` arithmetic 65-67 ns
cold, ~31 hot, with `String` names; **38 ns with `Hashed String` names, 37 with `Int` name ids** (names are most of
the hot cost: a String under 32 units has no hash slot). End to end route C tied the walker (C.4).

What the walker does per object, and per-type code does not: a test for tagged-union bits in the word, a constant
test, an out-of-line `Allocator::resolve`, String and byte-buffer tests, two switches on the header tag, the
Dict/SeqDict constructor checks, the bounds bookkeeping, and per field a slot-kind decode, a switch and a recursive
call. The mixing itself (one multiply and one xor per word) is the same in both.

### D.3 The hash algorithm

The lab hashed every corpus node bottom-up with each candidate combiner from the word stream the plan's design
produces: v5-style markers, the constructor, each name's hash (computed once, CRC32C as definition v4 does), and each
child's stored hash **as computed by the same candidate** (so a weak combiner compounds through the DAG); the layout
form likewise. Quality is measured against structural identities, so collisions are real.

| Candidate (per-word step) | Native ns/node | JS ns/node | Spec keys sharing (ideal 32-bit: 34) | At 26 bits (ideal 2,163) | Layout keys sharing (of 114,193) | Chunk chi² levels 0-3 (~31) | Low-19-bit chi²/bucket, fullest | Avalanche: mean, worst cell |
|---|---:|---:|---:|---:|---:|---|---|---|
| **FNV-1a, `fmix32`** (v5 today) | **9.49** | **21.4** | 44 | 2,210 | 2 | 19 31 35 29 | 1.00, 8 | 0.5003, 0.088 |
| `crc32` instruction, `fmix32` | **8.94** | 80.1 (table) | 46 | 2,127 | 6 | 25 19 30 16 | 1.00, 8 | 0.5003, 0.087 |
| xxh32 lane | 13.90 | 23.6 | 28 | 2,209 | 2 | 49 39 46 32 | 1.00, 7 | 0.5001, 0.086 |
| 64-bit multiply-xorshift | 14.68 | – | 34 | 2,193 | 0 | 59 17 38 43 | 1.00, 7 | 0.5001, 0.085 |
| wyhash-style 128-bit multiply | 20.09 | – | 36 | 2,104 | 2 | 31 24 27 22 | 0.99, 7 | 0.5001, 0.087 |
| murmur3 block step | 22.83 | 24.8 | 38 | 2,159 | 4 | 31 15 35 28 | 1.00, 7 | 0.5000, 0.086 |
| AES round per 4 words | 29.82 | – | 28 | 2,115 | 0 | 17 36 49 23 | 1.00, 7 | 0.5007, 0.089 |

(x86-64-v3 build; an AVX-512 build gives the same within noise. The worst avalanche cell, ~0.087 for every
candidate including AES, is the sampling noise of a maximum over ~16k cells.) FNV-1a + `fmix32` is as good as an
ideal hash at 32 and 26 bits, the fastest in JS and within 6 % of the fastest natively (the `crc32` instruction,
which JS cannot use). A node's stream is a short dependent chain, so per-step latency decides and multiply-heavy
candidates are slower.

### D.4 Vector instructions and other parallelism

Stream lengths in the plan's design (472,061 nodes): mean 11.8 words, median 13, p90 15, p99 20, max 143; 3.1 % have
16 words or more, 0.02 % 32 or more. Hashing all streams with FNV-1a + `fmix32`: one at a time **7.06** ns per
stream; two interleaved in one loop 7.64; eight equal-length streams in AVX2 lanes (`vpmulld`) 7.90. Within a stream
there is too little to vectorize (multi-lane schemes need tens of words; Strings and Bytes, the long runs, already
use them); across streams the CPU's out-of-order window already overlaps independent hashes. Prefetching a node's
children in the walker did not help (D.2).

---

## Appendix E. Decision table, API designs, corrections, traps and methods

### E.1 What to use, by situation

| Situation | Use | Evidence |
|---|---|---|
| Map, no ordering needed | **`Kv`** (plain-key Hamt, hash stored per entry) | B.2, C.3 |
| Map where insertion order is used | SeqDict | its order index costs 1.3-3.7x on writes (B.1) |
| Map keyed by interned values, run-wide, most ids present | **`Array` indexed by interned id** | 47 ns (C.2) |
| Map keyed by interned values, small / per-scope / sparse | **`Int`-keyed `Kv` on the interned id** | 28 ns (C.2) |
| Map keyed by canonical values, no id at hand | `Kv` (or HashedDict) on the canonical value | 34-46 ns (C.2) |
| Interning (fresh node -> canonical) | a plain-key `Kv` interner, `Hashed` made only on a miss | 405 ns vs 623 for `Data.HashMap` (B.2, C.3) |
| Structured keys in general | hash-cons them: canonical children with stored hashes | 10-34x (C.1) |
| Names inside hash-consed nodes | shared `Hashed String` | hash 65 → 38 ns per node (D.2) |
| Dense `Int` store, whole range used (union-find) | `Array` | 1.4-4x ahead (B.2) |
| Built once then read, key already hashed | a frozen bucketed table (open investigation, §8) | reads 2x Hamt at 32k-1M (B.1) |
| Built once then read, key hashed per read | `Kv` | hashing outweighs the faster read (B.2 #10) |
| String-keyed tables (any size above tiny) | `Kv` or SeqDict, not `Dict` | `Dict` 2.2-2.9x slower (B.2) |
| Tiny maps (< ~64) | `Kv` (one structure) | Patricia's 4 % is noise (B.2) |

### E.2 API designs

- **`Kv`**: §3.2.
- **Full dictionaries**: SeqDict / SeqSet for insertion-ordered iteration and the rich `Dict`-style API; `Dict` only
  for sorted-key iteration on comparable keys; HashedDict / HashedSet for the type-level `Hashed` guarantee (§3.3).
- **`Hashed`**: on the parts of a hash-consed structure, never around a whole key; `Hash.hash` of a `Hashed` is its
  stored hash (an inline load), `Hash.value` inline; no hash-taking constructor (hashing rule 1).
- **Interned values** (a design for §5.1's handle, measured in C.2-C.3):

  ```elm
  type Interned a                    -- opaque: the canonical value (as a Hashed a) and a dense id
  intern : a -> Interner a -> ( Interned a, Interner a )   -- the only constructor
  value  : Interned a -> a
  id     : Interned a -> Int         -- 0 upward in interning order: side tables are Arrays / Int-keyed Kvs

  type Interner a                    -- a plain-key Kv from each value to its Interned, and an Array id -> Interned
  size   : Interner a -> Int         -- O(1)
  byId   : Int -> Interner a -> Maybe (Interned a)
  ```

  Only `intern` makes an `Interned`, so a node type whose children are `Interned` cannot be built with
  non-canonical children: values are hash-consed bottom-up without the caller thinking about it. The interner
  probes with `Hash.hash` of the plain value (equal to the stored hash of its `Hashed` copy, HEAP_089) and makes the
  `Hashed` only on a miss. A phantom type parameter can keep interners apart. If the wrapper's ~11 ns per comparison
  matters, the id could live in the `Hashed` object's `reserved` u32 (a runtime change, HEAP_089).

### E.3 Corrections made during the investigation

- "Elm's `Array` is HAMT-like / the compiler's hash table is built on `Array`": wrong. `Array` is a 32-way trie
  indexed by position; `Data.HashMap` is a red-black tree of hash buckets. `Array` serves dense-id stores
  (union-find, the registry's reverse map, `BitSet`).
- "HashedDict's gap comes from `Hash.hashed` being an out-of-line call": mostly wrong. Construction explains ~13 ns
  of a 50-75 ns gap; the rest is the extra indirection of a wrapped top node (C.1).
- "Old-generation Strings have no cached hash": wrong. HEAP_088 fills a slot after GC too; only flat Strings under
  32 units have none.
- "Route C wins 10-12 % end to end": not confirmed once each variant's data was built in isolation; it ties (C.4).
- "`MonoType`'s hash is near random" (the superseded plan's §1.3, from a simulation): wrong (D.1).

### E.4 Structures and variants tested

| Name | What it was |
|---|---|
| `Dict` | elm/core red-black tree on a comparable key |
| `SeqDict` | eco/system's hash trie plus an insertion-order index, plain keys hashed per operation |
| `HashedDict` | eco/system: `SeqDict (Hashed k) v` behind a wrapper type |
| `HashMap` | a copy of the compiler's `Data.HashMap` (`Dict Int` of buckets, explicit `hash`/`eq`, insertion-ordered iteration) |
| `Hamt` | SeqDict's trie without the order index, `Hashed` keys; later with `getBy` (probe by hash + predicate) and `alterBy` (find-or-update in one walk) |
| `PHamt` | Hamt keyed by plain values, the hash stored per entry (the basis of `Kv`) |
| `Champ`, `ChampSmall` | CHAMP (inline entries and children in two arrays); with a flat front end for up to 8 entries |
| `Patricia`, `IntPatricia` | big-endian Patricia trie over the 32-bit hash; over an `Int` key |
| `IntHamt` | Hamt with `Int` keys hashed by themselves |
| `Frozen` | read-only, entries bucketed by low hash bits with an unboxed `starts` array |
| `Sorted` | read-only, entries sorted by hash, binary-searched |
| `Interned` / `Interner` / `InternedDict` / `Combined` | E.2's design; `Combined` = an interner whose entries carry a value slot |
| route C node types | a type term hashed in Elm at construction, with `String`, `Hashed String` or `Int` names |

### E.5 Methods (to repeat or extend any measurement)

- **Containers:** structures in eco/system (they need `JsArray2`/`Bitmap`, which are not exposed, so they must be in
  the package and listed in `system-kernel-cpp/elm.json`'s `exposed-modules`); an app driver built with the dev-tree
  `eco` plus `--local-package=eco/system=<working tree>`; one generated runner module per structure, so calls are
  direct; each phase timed with `Time.now` around a forced result; a fresh process per (scenario, structure).
- **Compiler table sizes:** a stock-Elm copy of the compiler (`build/compiler/build-xhr` copied, `src` copied,
  post-processed with `compiler/scripts/post-process-stock-elm.js`) with `Debug.log` probes at each structure's end
  of life, run on the compiler's own source with `ECO_MONO_ENGINE=solver ECO_MONO_LSS=1` (output byte-identical to
  the normal build's).
- **Real key corpora:** the same copy dumping a table's entries as a DAG (children as references to earlier
  entries), then an offline C++ lab that rebuilds the DAG and replays any hash over it.
- **Runtime-side variants:** spike kernels appended to `ValueHash.cpp`, declared in eco/system's `Hash` module, and
  **identity-checked against `Hash.hash` on every input** before timing; the runtime libraries
  (`EcoRuntimeStatic`, `EcoRunner`) rebuilt after any runtime edit.
- **Isolating one pass:** `perf stat` of the same program with 1 and with 6 timed runs, the difference divided by 5;
  or one mode against a no-op mode.
- **Profiles:** `sudo -n perf record ... -- sudo -n -u dev <program>` (never run `eco make` as root).

### E.6 Traps met

- `sudo perf record ./prog` runs `prog` as root: an `eco make` under it leaves root-owned `eco-stuff` and `~/.eco`
  files.
- A runner piping through `sed` hid `timeout` kills (the pipeline's status is `sed`'s): use `set -o pipefail`.
- A `let` used only inside a returned lambda is recomputed per call natively (§2.4): force it before the lambda.
- Editing `FNVExports.cpp` or `ValueHash.cpp` breaks the kernel-license manifest check (their hashes are pinned); put
  spike kernels in a new file, or revert before any test run.
- `[]` and `""` share one constant word, which the hash mixes as `kEmpty`: a hand-written hash that treats `[]` as a
  generic constant disagrees with the walker.
- A templated copy of the walker that resolved pointers out of line took the constant branch for words whose
  `ptr_ind` bit was clear, although `alloc::isConstant` printed false on the line before; the production walker,
  identical except for being a plain struct, was correct. Not investigated; use the production entry point as the
  baseline in experiments.

---

## Appendix F. Every key-value field in the compiler (survey, 2026-11-26)

All 532 rows of the survey (§10): every record field, constructor argument and module-level value of compiler/src
whose type holds a container (alias-resolved: `Data.Map as Dict` counts as `Data.Map`), every type alias that is a
container, and the four elm-mlir bytecode tables. Columns: module; declaration and field (`(type alias)` for a
container alias); tags (§10.1); size (measured where Appendix A has it, otherwise an estimate with its reason);
lifetime; hot (0-3); best implementation; gain; notes (evidence, file:line). Grouped by module, hottest first within
a module. `same as` notes mark one structure seen through two rows.

| module | decl.field | tags | size | lifetime | hot | best | gain | notes |
|---|---|---|---|---|---|---|---|---|
| Builder.Build | EnvData.locals | string-key,small,build-read,unordered | one entry per project module, ~285-300 in a self-compile | whole run (one build) | 1 | keep | none: ~300 entries, one Dict.get per crawled module; cold per-build table | copied from DetailsData at Build.elm:208/227; read Build.elm:941 (crawlWithTime, one get per module), Dict.keys only for import-error suggestions Build.elm:1594 |
| Builder.Build | EnvData.foreigns | string-key,small,build-read,unordered | one entry per module exposed by direct deps, ~100-400 | whole run (one build) | 1 | keep | none: one get per crawled import; cold per-build table | from DetailsData Build.elm:209; read Build.elm:926/960 (Dict.get name foreigns per crawl), Dict.keys only for error suggestions Build.elm:1593 |
| Builder.Build | ArtifactsData.deps | string-key,small,build-read,ordered-keys | all dependency module interfaces, ~300-400 (same structure as the Dependencies alias row) | whole run (one build) | 1 | keep | none: read once per foreign module; Data.Map projection String per get is negligible here | set at Build.elm:2983 (deps = foreigns); key order used when the Data.Map is binary-encoded into cache files (sorted encode keeps d.dat/artifacts deterministic); same as… |
| Builder.Build | PathsBuildContext.statuses | string-key,small,build-read,ordered-keys | one per crawled module, ~285-300 | per build (crawl -> compile) | 1 | keep | none: ~300 entries, forked over once; cold | collected Build.elm:639; Dict.foldr addToGraph feeds Graph.stronglyConnComp in checkForCycles Build.elm:1758 (cycle report order follows key order); dictForkWithKey over… |
| Builder.Build | PathCompileState.rmvar | string-key,small,build-read,unordered | MVar of ResultDict, one per module ~300 | per build (compile phase) | 1 | keep | none: same as ResultDict (type alias) row | putMVar Build.elm:698; checks read it to find their imports' results; dropped Build.elm:721 |
| Builder.Build | PathCompileState.resultsMVars | string-key,small,build-read,ordered-keys | one MVar per module ~300 | per build (compile phase) | 1 | keep | none: same content as ResultDict; traversed once | built by dictForkWithKey Build.elm:679; Utils.dictTraverse readMVar Build.elm:715 -> results Dict folded with Dict.foldr gatherModule Build.elm:3021 (module list / error… |
| Builder.Build | DepsStatus.DepsChange | string-key,small,build-read,unordered | one per import of a module, ~5-40 | per module | 1 | keep | none: per-module import interfaces, tiny | built Build.elm:1574 (Dict.union (Dict.fromList new) ifaces); consumed as the module's import interfaces at Build.elm:1245/1403 |
| Builder.Build | Dependencies.(type alias) | structure-key,small,build-read,ordered-keys | every dependency module interface, ~300-400 | whole run (one build) | 1 | keep | none: one find per foreign module (Build.elm:1168); same structure as Extras.interfaces | Data.Map keyed by ModuleName.Canonical via toComparableCanonical; binary-encoded in key order with the artifacts |
| Builder.Build | StatusDict.(type alias) | string-key,small,read-write,unordered | one MVar per crawled module, ~300 | per build (crawl) | 1 | keep | none: ~300 entries, one take/union per crawled module | Build.elm:794; take, test membership, Dict.union statuses statusDict and put back Build.elm:870; readMVar over the new entries Build.elm:871 (order of waiting irrelevant… |
| Builder.Build | ResultDict.(type alias) | string-key,small,build-read,unordered | one MVar per module, ~300 | per build (compile) | 1 | keep | none: written once, then each check does a few Dict.get for its imports | Build.elm:1085; put once Build.elm:456/698; read by checkDeps per import Build.elm:1483; same as PathCompileState.resultsMVars content |
| Builder.Build | PathsBuildContext.dmvar | string-key,small,build-read,unordered | MVar holding the Dependencies map, ~300-400 entries; same as Dependencies row | per build (crawl -> midpoint) | 0 | keep | none: MVar taken once (takeAndDropDependencies Build.elm:1686) | built in crawlPathRoots Build.elm:604; taken once at the midpoint Build.elm:1687; the map itself is the Dependencies alias row |
| Builder.Build | DocsGoal.KeepDocs | string-key,small,build-read,ordered-keys | function over results, one per module ~300 | per build | 0 | keep | none: docs path, run once | keepDocs Build.elm:2449 = Utils.dictMapMaybe toDocs results; finalizeDocs Build.elm:2510; resulting Dict Name Docs.Module encoded in key order |
| Builder.Build | DocsGoal.WriteDocs | string-key,small,build-read,ordered-keys | function over results, one per module | per build | 0 | keep | none: writes docs.json once | writeDocs Build.elm:2457 E.writeUgly (Docs.encode ...): docs.json module order follows Dict key order |
| Builder.Deps.Details | PackageTypedArtifacts.typeEnv | structure-key,small,build-read,ordered-keys | one ModuleTypeEnv per dependency module, ~300-400 (plus project modules once merged) | whole run (merged and read by mono) | 2 | Kv | Data.Map with key projection builds author++"/"++project++":"++name per get (ModuleName.toComparableCanonical… | merged Details.elm:428 (TypeEnv.mergeGlobalTypeEnv) and Generate.elm:715; read by Analysis.lookupUnion Monomorphize/Analysis.elm:368 per custom-type occurrence (Speciali… |
| Builder.Deps.Details | DetailsData.locals | string-key,small,read-mostly,ordered-keys | one per project module, ~285-300 | whole run; persisted in d.dat | 1 | keep | none: ~300 entries, cold | rewritten once per build Build.elm:2292 (Dict.foldr addNewLocal) then File.writeBinary detailsEncoder: sorted binary encode keeps d.dat deterministic; read per module Bu… |
| Builder.Deps.Details | DetailsData.foreigns | string-key,small,build-read,unordered | one per module exposed by direct deps, ~100-400 | whole run; persisted in d.dat | 1 | keep | none: same as EnvData.foreigns | built in Details when verifying deps; copied into EnvData Build.elm:209; per-crawl Dict.get |
| Builder.Deps.Details | Extras.interfaces | string-key,small,build-read,ordered-keys | every dependency module, ~300-400 (self-compile depends on ~30 packages) | whole run; persisted in d.dat | 1 | keep | none: one lookup per foreign module (Build.elm:1168 Utils.find); key projection String concat per get is cold… | built Details.elm:1092 (Dict.foldr addInterfaces over artifacts, EveryDict.union Details.elm:1131); put in an MVar Details.elm:503; binary-encoded in key order into d.da… |
| Builder.Deps.Details | Interfaces.(type alias) | structure-key,small,build-read,ordered-keys | every dependency module, ~300-400 | whole run; persisted in d.dat | 1 | keep | none: same as Extras.interfaces | EveryDict (Data.Map) keyed via toComparableCanonical Details.elm:374; built Details.elm:1092/1131 |
| Builder.Deps.Details | DetailsData.deps | string-key,small,build-read,ordered-keys | one per dependency package, ~30 | whole run; persisted in d.dat | 0 | keep | none: ~30 entries | solution of the outline; encoded in d.dat in key order; used by localFingerprint / verify Details.elm:828/855 |
| Builder.Deps.Details | ValidOutline.ValidPkg | string-key,small,build-read,ordered-keys | exact deps of a package, ~2-20 | whole run | 0 | keep | none: tiny, config | built Details.elm:828 (ValidPkg name exposed exactDeps); compared with solution and serialized in d.dat |
| Builder.Deps.Details | Artifacts.Artifacts | string-key,small,build-read,ordered-keys | one interface per module of one package, ~5-100 | per package build; persisted in artifac… | 0 | keep | none: per package, cold, cached | built per package in Details.elm writePackageArtifacts (~1719); Dict.foldr addInterfaces into Extras.interfaces Details.elm:1092; binary-encoded in key order |
| Builder.Deps.Details | VerifyDepContext.depsMVar | string-key,small,read-mostly,unordered | one MVar per dependency package, ~30 | per details verification | 0 | keep | none: ~30 entries | created by verifyDep Details.elm:1211; read by buildPackage Details.elm:1559 (readMVar, Dict.get per dep) |
| Builder.Deps.Details | VerifyDepContext.fingerprint | string-key,small,build-read,ordered-keys | transitive deps of one package, ~1-20 | per package verification | 0 | keep | none: tiny | built Details.elm:1214; compared via toComparableFingerprint = Dict.toList Details.elm:1485 (equality relies on sorted key order); same as Fingerprint (type alias) |
| Builder.Deps.Details | ArtifactCache.ArtifactCache | structure-key,small,read-mostly,ordered-keys | fingerprint set: one per dependency-version combination a package was built against, ~1-5 | persisted in artifacts.dat | 0 | keep | none: tiny, cold | EverySet.member toComparableFingerprint Details.elm:1392; EverySet.insert Details.elm:1733; the key IS the sorted Dict.toList of the fingerprint (order-dependent); Artif… |
| Builder.Deps.Details | TypedArtifactCache.TypedArtifactCache | structure-key,string-key,small,read-mostly,ordered-keys | fingerprint set ~1-5; interfaces one per module of the package ~5-100; type env one per m… | persisted in typed-artifacts.dat | 0 | keep | none: per package, loaded once; the GlobalTypeEnv part is classified at PackageTypedArtifacts.typeEnv | member Details.elm:1411, built Details.elm:1753; binary-encoded (sorted key order keeps the cache file deterministic) |
| Builder.Deps.Details | BuildContext.fingerprint | string-key,small,build-read,ordered-keys | ~1-20 | per package build | 0 | keep | none: tiny | same as VerifyDepContext.fingerprint; passed Details.elm:1529; inserted into fingerprints Details.elm:1733; printed in BD_BadBuild Details.elm:1551 |
| Builder.Deps.Details | BuildContext.fingerprints | structure-key,small,read-mostly,ordered-keys | ~1-5 | per package build | 0 | keep | none: tiny | same as ArtifactCache fingerprint set; EverySet.insert Details.elm:1733 |
| Builder.Deps.Details | Status.SLocal | string-key,small,build-read,unordered | one per import of a package module, ~1-20 | per package module crawl | 0 | keep | none: per module import set, tiny | built Details.elm:2123 (Just (SLocal docsStatus deps modul)); used as the module's dependency set when compiling a package |
| Builder.Deps.Details | Fingerprint.(type alias) | string-key,small,build-read,ordered-keys | transitive deps of one package, ~1-20 | per package build | 0 | keep | none: tiny; the sorted order IS the comparable key | toComparableFingerprint = Dict.toList fingerprint Details.elm:1485 (fingerprint identity depends on sorted key order) |
| Builder.Deps.Details | StatusDict.(type alias) | string-key,small,read-write,unordered | one MVar per module of one package, ~5-100 | per package build | 0 | keep | none: per package crawl, cold | Details.elm:2036; crawl table like Build.StatusDict (forkCrawlModules Details.elm:1623, waitAndCollectCrawlResults Details.elm:1638) |
| Builder.Deps.Diff | PackageChanges.PackageChanges | string-key,small,build-read,ordered-keys | one per changed module, ~0-50 | transient (eco diff / bump) | 0 | keep | none: CLI report | built Diff.elm:160-163; Dict.values changed Diff.elm:524 for magnitude; changed modules reported in key order by the diff report |
| Builder.Deps.Diff | Changes.Changes | string-key,small,build-read,ordered-keys | per module: added/changed/removed names, ~0-100 | transient (eco diff / bump) | 0 | keep | none: CLI report | built Diff.elm:122; Dict.keys added/removed Diff.elm:161/163 feed the printed lists in key order |
| Builder.Deps.Registry | Registry.Registry | string-key,large,read-mostly,ordered-keys | every package on the registry, ~1,500-2,000 | whole run (loaded once, updated by a PO… | 0 | keep | none: a few gets per solve; cold | decoded from registry.dat; size counted Registry.elm:159; Dict.keys versions Registry.elm:375 feed Pkg.nearbyNames suggestions (deterministic order); updated Registry.el… |
| Builder.Deps.Solver | StateData.cDict | structure-key,small,read-write,unordered | one per (package, version) whose constraints were loaded, ~10-200 | per solve | 0 | keep | none: memo of constraint files, tiny, cold | get Solver.elm:626; insert Solver.elm:756/835; getTransitive Solver.elm:365/432 only does lookups |
| Builder.Deps.Solver | Constraints.Constraints | string-key,small,build-read,ordered-keys | deps of one package version, ~1-15 | per solve | 0 | keep | none: tiny | folded with Dict.toList deps Solver.elm:520 (addConstraint in key order: exploration order of the backtracking search, deterministic solution) |
| Builder.Deps.Solver | Details.Details | string-key,small,build-read,ordered-keys | deps of one solved package, ~1-15 | per solve / per build | 0 | keep | none: tiny | solution entries; Details.elm:1211 verifyDep reads directDeps; part of the solver result Dict |
| Builder.Deps.Solver | AppSolution.AppSolution | string-key,small,build-read,ordered-keys | direct/indirect deps of an app, ~30 each | transient (install/init) | 0 | keep | none: tiny | becomes the outline's depsDirect/depsIndirect, encoded into elm.json in key order (Outline.elm:240, E.stdDict) |
| Builder.Deps.Solver | Goals.Goals | string-key,small,read-write,ordered-keys | pending ~1-30, solved ~30 | per solve | 0 | keep | none: tiny; dictMinViewWithKey rebuilds pending by toList/fromList per pop (O(n)) but n ~30 | exploreGoals Solver.elm:489 pops the smallest key (dictMinViewWithKey Solver.elm:981): search order, hence the chosen solution, depends on sorted key order |
| Builder.Deps.Solver | ConstraintLoadContext.cDict | structure-key,small,read-write,unordered | ~10-200 | per solve | 0 | keep | none: same as StateData.cDict | carried through constraint loading and reinserted Solver.elm:756/835 |
| Builder.Eco.FEStats | State.phases | int-dense-key,small,read-write,ordered-keys | 6 phases (keys phaseOrd 0..5) | whole run (stats only) | 0 | keep | none: 6 entries, statistics | updated FEStats.elm:343; read FEStats.elm:525; BE.stdDict encoder FEStats.elm:879 writes in key order |
| Builder.Eco.FEStats | State.modules | int-dense-key,small,read-write,ordered-keys | one per stage (stageOrd), <10 | whole run (stats only) | 0 | keep | none: <10 entries | Dict.insert per module-stage sample FEStats.elm:436 (~300 x stages); read FEStats.elm:540/566; encoded FEStats.elm:880 in key order |
| Builder.Eco.FEStats | Histogram.buckets | int-dense-key,small,read-write,ordered-insert | 13 buckets | whole run (stats only) | 0 | keep | none: already a dense Array | Array.set FEStats.elm:415; rendered in bucket order FEStats.elm:684 (sparkline) and encoded FEStats.elm:922 |
| Builder.Elm.Outline | AppOutlineData.depsDirect | string-key,small,build-read,ordered-keys | one per package listed in elm.json, ~0-30 | whole run (outline) | 0 | keep | none: elm.json config, tiny | encoded into elm.json by encodeDeps = E.stdDict (sorted key order) Outline.elm:240-247/290 |
| Builder.Elm.Outline | AppOutlineData.depsIndirect | string-key,small,build-read,ordered-keys | one per package listed in elm.json, ~0-30 | whole run (outline) | 0 | keep | none: elm.json config, tiny | encoded into elm.json by encodeDeps = E.stdDict (sorted key order) Outline.elm:240-247/290 |
| Builder.Elm.Outline | AppOutlineData.testDirect | string-key,small,build-read,ordered-keys | one per package listed in elm.json, ~0-30 | whole run (outline) | 0 | keep | none: elm.json config, tiny | encoded into elm.json by encodeDeps = E.stdDict (sorted key order) Outline.elm:240-247/290 |
| Builder.Elm.Outline | AppOutlineData.testIndirect | string-key,small,build-read,ordered-keys | one per package listed in elm.json, ~0-30 | whole run (outline) | 0 | keep | none: elm.json config, tiny | encoded into elm.json by encodeDeps = E.stdDict (sorted key order) Outline.elm:240-247/290 |
| Builder.Elm.Outline | PkgOutlineData.deps | string-key,small,build-read,ordered-keys | one per package dependency, ~0-15 | whole run (outline) | 0 | keep | none: elm.json config, tiny | encoded into elm.json by encodeDeps = E.stdDict Outline.elm:261-262/290 |
| Builder.Elm.Outline | PkgOutlineData.testDeps | string-key,small,build-read,ordered-keys | one per package dependency, ~0-15 | whole run (outline) | 0 | keep | none: elm.json config, tiny | encoded into elm.json by encodeDeps = E.stdDict Outline.elm:261-262/290 |
| Builder.Generate | MergedTypedData.MergedTypedData | structure-key,small,build-read,unordered | GlobalTypeEnv: one ModuleTypeEnv per module, ~600-700 (deps + project) | whole mono run | 2 | Kv | same structure as PackageTypedArtifacts.typeEnv: lookupUnion per custom-type occurrence pays a String project… | built Generate.elm:740; passed to buildMonoGraphFromMerged Generate.elm:836; read via Analysis.lookupUnion Analysis.elm:368; the TOpt.GlobalGraph part is not a row here |
| Builder.Generate | LoadingObjects.LoadingObjects | string-key,small,build-read,unordered | one MVar / local graph per project module, ~300 | per generate | 1 | keep | none: one entry per module, folded once | built Generate.elm:378 (Dict.fromList mvars); collected Generate.elm:438 and unioned Generate.elm:450; later folded into the graph with a left-biased per-key union (Grap… |
| Builder.Generate | Objects.Objects | string-key,small,build-read,unordered | one LocalGraph per project module, ~300 | per generate | 1 | keep | none: folded once | objectsToGlobalGraph Dict.foldr GA.addOptLocalGraph Generate.elm:461 (left-biased union by key, module keys disjoint); gatherMains Dict.get Generate.elm:320; checkForDeb… |
| Builder.Generate | TypedLoadingObjects.TypedLoadingObjects | string-key,small,build-read,unordered | fresh typed modules, ~0-300 | per generate | 1 | keep | none: folded once | built Generate.elm:654; Dict.foldl merges each module into graph and type env Generate.elm:713 (per-key union / Data.Map.insert, order-independent for disjoint module ke… |
| Builder.Reporting.Exit | DetailsBadDep.BD_BadBuild | string-key,small,build-read,ordered-keys | fingerprint of one package, ~1-20 | transient (error report) | 0 | keep | none: error report | built Details.elm:1551; printed Dict.toList fingerprint Exit.elm:1837 (listed in key order) |
| Common.Format.Render.Box | Module.imports | structure-key,small,build-read,ordered-keys | one per import of the formatted module, ~5-40 | per formatted module (eco format only) | 0 | keep | none: formatter, not the compile path | rendered Map.toList Box.elm:780: imports are printed sorted by module name, the formatter's output depends on key order |
| Common.Format.Render.Box | DetailedListing.values | string-key,small,build-read,ordered-keys | exposed values of a module/import, ~0-100 | per formatted module | 0 | keep | none: formatter | Map.insert Box.elm:947/1065; printed in name order by formatCommentedMap (Map.toList) Box.elm:1769; also Map.toList Box.elm:652 |
| Common.Format.Render.Box | DetailedListing.operators | string-key,small,build-read,ordered-keys | exposed operators, ~0-10 | per formatted module | 0 | keep | none: formatter | Map.insert Box.elm:956/1074; printed in name order Box.elm:1747/1769 |
| Common.Format.Render.Box | DetailedListing.types | string-key,small,build-read,ordered-keys | exposed types, ~0-30 | per formatted module | 0 | keep | none: formatter | Map.insert Box.elm:950/953; printed in name order Box.elm:1751/1769 |
| Common.Format.Render.Box | CommentedMap.(type alias) | string-key,small,build-read,ordered-keys | per exposing list, ~0-100 | per formatted module | 0 | keep | none: formatter | Data.Map with identity projection; formatCommentedMap prints in name order Box.elm:1765-1770 |
| Compiler.Canonicalize.Dups | Tracker.(type alias) | string-key,small,read-write,ordered-keys | names of one binding group / module, ~1-300 | per scope / per module | 2 | keep | small; error order depends on key order | Canonicalize/Dups.elm:79 Dict.toList and 98 Dict.foldl build the detected-names list (duplicate errors in key order) |
| Compiler.Canonicalize.Environment | Env.vars | string-key,small,read-write,ordered-keys | census #13: 40,228 rebuilds, median 91, max 317 | per scope | 3 | fix-access | addLocals rebuilds the whole scope via Dict.merge per lambda/case branch/let (~4.5M merge steps, plan 2.2); f… | built Foreign.elm:67 (imports) and LocalEnvironment.elm:120 (top level); rebuilt Environment.elm:281-291 addLocals; read Expression.elm:1615,1221; order: Dict.merge in k… |
| Compiler.Canonicalize.Environment | Env.types | string-key,small,build-read,unordered | unqualified type names per module, ~50-200 (exposing (..) of default imports) | per module | 2 | keep | per-module scope map read once per reference; ~1.2x at best (B.2 scopes), not worth it | built Environment/Foreign.elm addImport, LocalEnvironment.elm:210/557 Dict.union; read Environment.elm:336/385/433 Dict.get; Dict.keys only for error suggestions (re-sor… |
| Compiler.Canonicalize.Environment | Env.ctors | string-key,small,build-read,unordered | unqualified ctors per module, ~20-200 | per module | 2 | keep | per-module scope map read once per reference; ~1.2x at best (B.2 scopes), not worth it | built Environment/Foreign.elm addImport, LocalEnvironment.elm:210/557 Dict.union; read Environment.elm:336/385/433 Dict.get; Dict.keys only for error suggestions (re-sor… |
| Compiler.Canonicalize.Environment | Env.binops | string-key,small,build-read,unordered | unqualified operators per module, ~30-60 (Basics, List, Parser ops) | per module | 2 | keep | per-module scope map read once per reference; ~1.2x at best (B.2 scopes), not worth it | built Environment/Foreign.elm addImport, LocalEnvironment.elm:210/557 Dict.union; read Environment.elm:336/385/433 Dict.get; Dict.keys only for error suggestions (re-sor… |
| Compiler.Canonicalize.Environment | Env.q_vars | string-key,small,build-read,unordered | one outer entry per import prefix (~10-40), inner = that module's exports (~10-300) | per module | 2 | keep | two short-String Dict.get per qualified reference; ~1.2x at best | built Environment/Foreign.elm addImport (qualified merge); read Expression.elm:1651 / Environment.elm:356,405; keys only for error suggestions (toPossibleNames, Environm… |
| Compiler.Canonicalize.Environment | Env.q_types | string-key,small,build-read,unordered | one outer entry per import prefix (~10-40), inner = that module's exports (~10-300) | per module | 2 | keep | two short-String Dict.get per qualified reference; ~1.2x at best | built Environment/Foreign.elm addImport (qualified merge); read Expression.elm:1651 / Environment.elm:356,405; keys only for error suggestions (toPossibleNames, Environm… |
| Compiler.Canonicalize.Environment | Env.q_ctors | string-key,small,build-read,unordered | one outer entry per import prefix (~10-40), inner = that module's exports (~10-300) | per module | 2 | keep | two short-String Dict.get per qualified reference; ~1.2x at best | built Environment/Foreign.elm addImport (qualified merge); read Expression.elm:1651 / Environment.elm:356,405; keys only for error suggestions (toPossibleNames, Environm… |
| Compiler.Canonicalize.Environment | Exposed.(type alias) | string-key,small,build-read,unordered | same as Env.types/ctors/binops | per module | 2 | keep | same as Env.types (alias) | Canonicalize/Environment.elm:127 |
| Compiler.Canonicalize.Environment | Qualified.(type alias) | string-key,small,build-read,unordered | same as Env.q_vars | per module | 2 | keep | same as Env.q_vars (alias) | Canonicalize/Environment.elm:134 |
| Compiler.Canonicalize.Environment.Foreign | State.vars | string-key,small,read-write,unordered | per module accumulation over imports, sizes as the Env field it becomes | per module (transient while reading imp… | 1 | keep | same as Env.vars; built once per module, cold | Environment/Foreign.elm:62-75 foldM addImport, converted to Env.Env at the end; Dict.keys only for ImportExposingNotFound messages (Foreign.elm:374,408,443) |
| Compiler.Canonicalize.Environment.Foreign | State.types | string-key,small,read-write,unordered | per module accumulation over imports, sizes as the Env field it becomes | per module (transient while reading imp… | 1 | keep | same as Env.types; built once per module, cold | Environment/Foreign.elm:62-75 foldM addImport, converted to Env.Env at the end; Dict.keys only for ImportExposingNotFound messages (Foreign.elm:374,408,443) |
| Compiler.Canonicalize.Environment.Foreign | State.ctors | string-key,small,read-write,unordered | per module accumulation over imports, sizes as the Env field it becomes | per module (transient while reading imp… | 1 | keep | same as Env.ctors; built once per module, cold | Environment/Foreign.elm:62-75 foldM addImport, converted to Env.Env at the end; Dict.keys only for ImportExposingNotFound messages (Foreign.elm:374,408,443) |
| Compiler.Canonicalize.Environment.Foreign | State.binops | string-key,small,read-write,unordered | per module accumulation over imports, sizes as the Env field it becomes | per module (transient while reading imp… | 1 | keep | same as Env.binops; built once per module, cold | Environment/Foreign.elm:62-75 foldM addImport, converted to Env.Env at the end; Dict.keys only for ImportExposingNotFound messages (Foreign.elm:374,408,443) |
| Compiler.Canonicalize.Environment.Foreign | State.q_vars | string-key,small,read-write,unordered | per module accumulation over imports, sizes as the Env field it becomes | per module (transient while reading imp… | 1 | keep | same as Env.q_vars; built once per module, cold | Environment/Foreign.elm:62-75 foldM addImport, converted to Env.Env at the end; Dict.keys only for ImportExposingNotFound messages (Foreign.elm:374,408,443) |
| Compiler.Canonicalize.Environment.Foreign | State.q_types | string-key,small,read-write,unordered | per module accumulation over imports, sizes as the Env field it becomes | per module (transient while reading imp… | 1 | keep | same as Env.q_types; built once per module, cold | Environment/Foreign.elm:62-75 foldM addImport, converted to Env.Env at the end; Dict.keys only for ImportExposingNotFound messages (Foreign.elm:374,408,443) |
| Compiler.Canonicalize.Environment.Foreign | State.q_ctors | string-key,small,read-write,unordered | per module accumulation over imports, sizes as the Env field it becomes | per module (transient while reading imp… | 1 | keep | same as Env.q_ctors; built once per module, cold | Environment/Foreign.elm:62-75 foldM addImport, converted to Env.Env at the end; Dict.keys only for ImportExposingNotFound messages (Foreign.elm:374,408,443) |
| Compiler.Canonicalize.Error | Error.NotFoundBinop | string-key,small,build-read,ordered-keys | names in scope at an error, ~50-300 | transient (error report) | 0 | keep | error path only | built Environment.elm:441; consumed by suggestion rendering (Reporting) which sorts by distance |
| Compiler.Canonicalize.Error | PossibleNames.locals | string-key,small,build-read,ordered-keys | names in scope at an error, ~50-300 | transient (error report) | 0 | keep | error path only | built Environment.elm:453 toPossibleNames; read only by error rendering |
| Compiler.Canonicalize.Error | PossibleNames.quals | string-key,small,build-read,ordered-keys | one entry per import prefix | transient (error report) | 0 | keep | error path only | built Environment.elm:453; read only by error rendering |
| Compiler.Canonicalize.Expression | FreeLocals.(type alias) | string-key,small,read-write,ordered-keys | free locals of one expression subtree, ~0-30 | per scope / subtree | 3 | keep | per-node insertWith on a small map; ~1.2x at best (B.2 small maps) | Canonicalize/Expression.elm:1500 logVar insertWith, 1548 dictUnionWith per subtree; Dict.keys freeLocals (1102,1145) gives let-def dependency edges for SCC ordering of l… |
| Compiler.Canonicalize.ImportError | ErrorProps.unimportedModules | string-key,small,build-read,ordered-keys | modules not imported, <10 | transient (error report) | 0 | keep | error path only | Canonicalize/ImportError.elm; error rendering only |
| Compiler.Canonicalize.LocalEnvironment | Unions.(type alias) | string-key,small,build-read,unordered | unions of one module, <50 | per module | 1 | keep | small, cold | Canonicalize/LocalEnvironment.elm addUnions; Dict.get by name |
| Compiler.Canonicalize.LocalEnvironment | Aliases.(type alias) | string-key,small,build-read,unordered | aliases of one module, <50 | per module | 1 | keep | small, cold | Canonicalize/LocalEnvironment.elm addAliases |
| Compiler.Canonicalize.LocalEnvironment | CtorDups.(type alias) | string-key,small,read-write,ordered-keys | ctors of one module, <200 | per module | 1 | keep | same as Dups.Tracker; cold | LocalEnvironment.elm; Dups.detect (Dups.elm:79,98) reports in key order |
| Compiler.Canonicalize.Pattern | Bindings.(type alias) | string-key,small,build-read,ordered-keys | names bound by one pattern, ~1-10 | per pattern | 2 | keep | tiny | Canonicalize/Pattern.elm; passed to Environment.addLocals whose Dict.merge order picks the reported Shadowing error |
| Compiler.Canonicalize.Pattern | DupsDict.(type alias) | string-key,small,read-write,ordered-keys | names bound by one pattern, ~1-10 | per pattern | 2 | keep | tiny; same as Dups.Tracker | Canonicalize/Pattern.elm; Dups.detect reports duplicates via Dict.toList (Dups.elm:79) |
| Compiler.Compile | TypedArtifactsData.annotations | string-key,small,build-read,ordered-keys | one entry per top-level definition, ~10-300 per module | per module | 1 | keep | read a few times per module; serialized in key order | built Compile.elm:333-440; read Builder/GraphAssembly.elm:181, I.fromModule (Build.elm:2257); serialized BE.stdDict (IR/Typed/Optimized.elm:700) and Interface.elm:412: k… |
| Compiler.Compile | Artifacts.Artifacts | string-key,small,build-read,ordered-keys | one entry per top-level annotation, ~10-300 per module | per module | 0 | keep | erased (JS) artifacts; not on the native self-compile path (Compile.elm:127, Build.elm:2017) | Compile.elm:143-149; annotations serialized via Interface encoder BE.stdDict (IR/Canonical/Interface.elm:412) in key order |
| Compiler.Core.StringTable | StringTable.strToIdx | string-key,small,build-read,unordered | one entry per distinct string in an artifact: ~10^2-10^3 per module, more for a package g… | per artifact encode | 2 | Kv | Dict String -> Kv ~2.2x on one get per string written (StringTable.elm:278); index assignment stays from the … | built StringTable.elm:150-160 from Set.toList (sorted); read only by StringTable.string Dict.get (StringTable.elm:278); decoded tables leave it empty |
| Compiler.Core.StringTable | StringTable.idxToStr | int-dense-key,small,build-read,unordered | same count as strToIdx | per artifact encode/decode | 2 | keep | Array indexed by dense string index: already right | built StringTable.elm:153 Array.push in sorted order; read StringTable.elm:323 Array.get, tableEncoder Array.toList (346) |
| Compiler.Core.StringTable | Collector.CollectAll | string-key,small,read-write,ordered-keys | distinct strings of one artifact, ~10^2-10^3 | per artifact encode (collector walk) | 2 | Dict | sorted order defines the index numbering; KvSet + one List.sort at build would save ~2x on adds but is a chan… | Set.member then Set.insert per string (StringTable.elm:213-217): two walks per add; consumer StringTable.build Set.toList (StringTable.elm:129) numbers strings in ascend… |
| Compiler.Core.StringTable | Collector.CollectSupers | string-key,small,read-write,ordered-keys | super-constrained type-variable names, <50 | per artifact encode | 1 | keep | tiny | same as CollectAll; StringTable.elm:220-221, consumed by build Set.toList |
| Compiler.Docs | ModuleData.unions | string-key,small,build-read,ordered-keys | unions per documented module, <50 | per module (docs only) | 0 | keep | docs generation only (Build.elm:2494) | Compiler/Docs.elm fromModule; encoded to docs.json in key order (Docs.encode, Build.elm:2457) |
| Compiler.Docs | ModuleData.aliases | string-key,small,build-read,ordered-keys | aliases per documented module, <50 | per module (docs only) | 0 | keep | docs generation only | Docs.elm:915; encoded in key order |
| Compiler.Docs | ModuleData.values | string-key,small,build-read,ordered-keys | values per documented module, <300 | per module (docs only) | 0 | keep | docs generation only | Docs.elm; encoded in key order |
| Compiler.Docs | ModuleData.binops | string-key,small,build-read,ordered-keys | binops per documented module, <30 | per module (docs only) | 0 | keep | docs generation only | Docs.elm; encoded in key order |
| Compiler.Docs | InfoData.comments | string-key,small,build-read,unordered | per documented module, <300 | per module (docs only) | 0 | keep | docs generation only | Docs.elm InfoData.comments: built from the canonical module, read by Dict.get while assembling ModuleData |
| Compiler.Docs | InfoData.types | string-key,small,build-read,unordered | per documented module, <300 | per module (docs only) | 0 | keep | docs generation only | Docs.elm InfoData.types: built from the canonical module, read by Dict.get while assembling ModuleData |
| Compiler.Docs | InfoData.unions | string-key,small,build-read,unordered | per documented module, <300 | per module (docs only) | 0 | keep | docs generation only | Docs.elm InfoData.unions: built from the canonical module, read by Dict.get while assembling ModuleData |
| Compiler.Docs | InfoData.aliases | string-key,small,build-read,unordered | per documented module, <300 | per module (docs only) | 0 | keep | docs generation only | Docs.elm InfoData.aliases: built from the canonical module, read by Dict.get while assembling ModuleData |
| Compiler.Docs | InfoData.binops | string-key,small,build-read,unordered | per documented module, <300 | per module (docs only) | 0 | keep | docs generation only | Docs.elm InfoData.binops: built from the canonical module, read by Dict.get while assembling ModuleData |
| Compiler.Docs | Documentation.(type alias) | string-key,small,build-read,ordered-keys | one entry per documented module | per docs build | 0 | keep | docs generation only | Docs.elm Documentation; Docs.encode writes in key order (Build.elm:2457) |
| Compiler.Docs | DocNameRegions.(type alias) | string-key,small,build-read,unordered | names of one documented module, <300 | per module (docs only) | 0 | keep | docs generation only | Docs.elm DocNameRegions: duplicate-name detection for docs comments |
| Compiler.Docs | Types.(type alias) | string-key,small,build-read,unordered | per documented module, <300 | per module (docs only) | 0 | keep | docs only; same as InfoData.types | Docs.elm Types alias |
| Compiler.Docs.Type.Extract | Types.Types | structure-key,small,build-read,ordered-keys | one entry per module whose types are referenced, <300 | per JS generation | 0 | keep | JS debug-mode metadata only (GenerateJs/Expression.elm:1633, Builder/Generate.elm:506) | Docs/Type/Extract.elm; Data.Map keyed by canonical module; types encoded for the JS debugger |
| Compiler.Docs.Type.Extract | Types_.Types_ | string-key,small,build-read,ordered-keys | unions/aliases of one module, <100 | per JS generation | 0 | keep | JS debug metadata only | Docs/Type/Extract.elm fromInterface |
| Compiler.Docs.Type.Extract | Deps.Deps | structure-key,small,read-write,unordered | globals reached by an extraction, <100 | transient | 0 | keep | JS debug metadata only | Docs/Type/Extract.elm Deps (seen / todo sets) |
| Compiler.Docs.Type.Extract | Extractor.Extractor | structure-key,small,read-write,unordered | same as Deps | transient | 0 | keep | JS debug metadata only; same as Deps | Docs/Type/Extract.elm Extractor state |
| Compiler.Docs.Type.Extract | EResult.EResult | structure-key,small,read-write,unordered | same as Deps | transient | 0 | keep | JS debug metadata only; same as Deps | Docs/Type/Extract.elm EResult |
| Compiler.GenerateJs.CodeGen | SourceMaps.SourceMaps | string-key,small,build-read,unordered | one entry per module of the program (~10^2-10^3), only with source maps on | per build (JS output) | 0 | keep | none: JS source maps only, not in the MLIR self-compile | read per mapping segment in SourceMap.mappingsToJson (SourceMap.elm:401) via DataMap.get; built in Builder/Generate; lookups only |
| Compiler.GenerateJs.CodeGen | Mains.(type alias) | structure-key,small,build-read,ordered-keys | one per program main (1-few) | per JS build | 0 | Dict | none | DataMap.foldr over mains decides the order globals are emitted (Generate.elm:110) and builds the export trie (:782): output order |
| Compiler.GenerateJs.Generate | State.State | structure-key,large,read-write,unordered | one entry per global reached by the JS program (~10^4) | per JS generation | 1 | KvSet | ~2x on JS builds only (EverySet builds toComparableGlobal String per op); none for the MLIR self-compile | seen-set of emitted globals: EverySet.member/insert Opt.toComparableGlobal at Generate.elm:209,224,228; never iterated (deps sorted separately at :248) |
| Compiler.GenerateJs.Generate | Graph.(type alias) | structure-key,large,build-read,unordered | all globals of the program and its packages (~10^4-10^5) | per JS build | 1 | keep | none worth it: JS backend only; the GlobalGraph is merged with union and serialized in artifacts, which Kv do… | alias of Opt.GlobalGraph's map (Optimized.elm:273; Builder/Generate.elm:459 merges); Generate reads it by DataMap.get/member with toComparableGlobal per lookup (Generate… |
| Compiler.GenerateJs.Generate | Trie.Trie | string-key,small,build-read,ordered-keys | one node per module-name segment of the mains (1-10) | transient (export emission) | 0 | Dict | none | generateExports walks Dict.toList subs (Generate.elm:808) to print the export object in sorted segment order; merge uses Dict.merge (:872) |
| Compiler.GenerateJs.Mode | Mode.Prod | string-key,small,build-read,unordered | same as ShortFieldNames (one per distinct record field name, ~10^3) | per JS build | 1 | keep | same as ShortFieldNames row | constructor carrying the ShortFieldNames table; see the ShortFieldNames row |
| Compiler.GenerateJs.Mode | ShortFieldNames.(type alias) | string-key,small,build-read,unordered | one per distinct record field name (~10^3 in a large program) | per JS prod build | 1 | fix-access | small, JS --optimize builds only: addField's Dict.size is O(n) per insert (O(n^2) build), the same defect as … | shortenFieldNames (Mode.elm:91-120) numbers names by Dict.size shortNames (:118); buckets ordered by frequency Dict, not by this map; read by Dict.get per field access i… |
| Compiler.GenerateJs.Name | BadFields.BadFields | string-key,small,build-read,unordered | one entry per JS reserved word of one width (~1-20) | whole run (constant) | 0 | keep | none: tiny constant table | wraps Renamings; built once in allBadFields (Name.elm:552-583); read by Dict.get/Dict.size in intToAsciiHelp (:430,:438) |
| Compiler.GenerateJs.Name | Renamings.(type alias) | string-key,small,build-read,unordered | JS reserved words of one width (~1-20) | whole run (constant) | 0 | keep | none: tiny constant | see BadFields row (Name.elm:539-583) |
| Compiler.GenerateJs.SourceMap | OrderedListBuilder.OrderedListBuilder | structure-key,small,read-write,unordered | one entry per source module / per distinct JS name in the mappings (10^2-10^4) | per source-map generation | 0 | keep | none: source maps only | order kept by the stored index, not the Map: orderedListBuilderToList re-sorts by index (SourceMap.elm:371-376); insertInto then lookupIndex probes twice per segment (:2… |
| Compiler.GenerateMlir.Backend | SretEnv.ctorShapes | structure-key,hash-consed,large,build-read,unordered | same as TypeRegistry.ctorShapes (one per custom type layout, ~10^3) | codegen setup (sret/psplit analysis) | 2 | Kv-by-id | same as TypeRegistry.ctorShapes | same table as the graph's ctorShapes; read per candidate result type in sretInfoOf (Backend.elm:459) and psplitOnePass (:1046) |
| Compiler.GenerateMlir.Backend | SretEnv.ctorBySpec | int-sparse-key,large,build-read,unordered | same as Context.ctorBySpec | codegen setup | 2 | Kv-by-id | same as Context.ctorBySpec | same Dict as Context.ctorBySpec (Backend.elm:107,572) |
| Compiler.GenerateMlir.Backend | SretKey.ctorBySpec | int-sparse-key,large,build-read,unordered | same as Context.ctorBySpec | codegen setup | 2 | Kv-by-id | same as Context.ctorBySpec | same Dict copied into the key (keyOf, Backend.elm:504); read per result-spine leaf call in sretCtorLeafOk (:515) |
| Compiler.GenerateMlir.BytesFusion.Emit | DecoderEmitState.varMapping | string-key,small,read-write,unordered | one entry per placeholder of one fused decoder (~1-50) | per fused decoder | 1 | keep | none: per-codec small map (~1.2x at best) | inserted per decoder op (Emit.elm:1408,1513,1619,1729), read for the result and length placeholders (:1279,1670,1781) |
| Compiler.GenerateMlir.BytesFusion.Emit | DecoderEmitState.varTypes | string-key,small,read-write,unordered | one entry per SSA value of one fused decoder (~1-50) | per fused decoder | 1 | keep | none: per-codec small map | inserted beside varMapping (Emit.elm:1409,1514,1620,1730), read for length vars (:1674,1785) |
| Compiler.GenerateMlir.BytesFusion.Reify | LoopEnv.lets | string-key,small,read-mostly,unordered | let bindings in scope of one reified decoder loop (seeded from exprCache, ~1-50) | per reified loop | 1 | keep | none: small and cold | peelBindings inserts (Reify.elm:1676), Dict.get at :1705,:2392; seeded with exprCache at :1639 |
| Compiler.GenerateMlir.BytesFusion.Reify | LoopEnv.paths | string-key,small,read-write,ordered-keys | destructured names of one loop state (~1-10) | per reified loop | 1 | keep | none: small and cold | componentName/tupleComponent reverse-search it with Dict.foldl where a later (larger-key) match overwrites an earlier one (Reify.elm:1761-1776, 2275-2280), so with two m… |
| Compiler.GenerateMlir.BytesFusion.Reify | DecoderCompileState.paramBindings | string-key,small,read-write,unordered | one per decoder parameter (~1-5) | per fused decoder | 1 | keep | none: tiny | insert at Reify.elm:2821, Dict.get at :2836 and getParamBinding (:2660,:2676) |
| Compiler.GenerateMlir.BytesFusion.Reify | BodyLookup.(type alias) | int-sparse-key,large,build-read,ordered-keys | same as Context.inlineBodies | whole codegen | 1 | remove | same as Context.inlineBodies | the type of Context.inlineBodies (Reify.elm:88); read by Dict.get at Reify.elm:849; its ordered use is findLetInInlineBodies (Expr.elm:2880) |
| Compiler.GenerateMlir.ConstThunks | Env.signatures | int-dense-key,large,build-read,unordered | 49,938 slots (one per SpecId; A.1 registry size) | ConstThunks.build (once per program) | 1 | keep | none: already an Array by SpecId | same Array as Context.signatures (Ctx.buildSignatures, Backend.elm:103); Array.get at ConstThunks.elm:189,317,404 |
| Compiler.GenerateMlir.ConstThunks | Env.nodes | int-dense-key,large,build-read,unordered | 49,938 slots (the graph's node Array) | ConstThunks.build | 1 | keep | none: already the graph's Array by SpecId | the MonoGraph nodes Array; Array.get at ConstThunks.elm:189,591 |
| Compiler.GenerateMlir.ConstThunks | Env.nullCons | int-sparse-key,large,build-read,unordered | same as Context.nullConsBySpec | ConstThunks.build | 1 | keep | none here: same table as Context.nullConsBySpec (move it there) | Dict.member per global target during classification (ConstThunks.elm:298) |
| Compiler.GenerateMlir.ConstThunks | Env.constCtor | int-sparse-key,small,build-read,unordered | same as Context.constCtorBySpec | ConstThunks.build | 1 | keep | none here: same table as Context.constCtorBySpec | Dict.member at ConstThunks.elm:298 |
| Compiler.GenerateMlir.Context | Context.varMappings | string-key,small,read-write,unordered | A.1 #15: median 2, p99 9 | per function (reset per node/lambda, Fu… | 3 | keep | ~1.2x at most (B.2 small maps), within noise | Dict.get per local reference in lookupVar (Context.elm:861), insert in addVarMapping (:889); generateLetSingle's Dict.foldl over it (Expr.elm:5253) only collects inner n… |
| Compiler.GenerateMlir.Context | Context.definedSsaVars | string-key,small,read-write,unordered | A.1 #15: median 5, p99 46; ~344k inserts per self-compile | per function | 3 | remove | removes ~344k Set String inserts (plan §2.3) | inserted per SSA value (freshVar Context.elm:842, addVarMapping :889, ctxAfterBranchOp :828), removed/diffed at Expr.elm:4578,5273; only reader is the duplicate-name cra… |
| Compiler.GenerateMlir.Context | Context.signatures | int-dense-key,large,build-read,unordered | 49,938 slots (one per SpecId) | whole codegen | 2 | keep | none: already Array-by-id | built once by Ctx.buildSignatures (Backend.elm:103); Array.get per call site in signatureOf (Context.elm:1160) |
| Compiler.GenerateMlir.Context | Context.currentLetSiblings | string-key,small,read-write,unordered | names of one let chain (~1-20) | per let chain | 2 | keep | none: per-scope small map | set per chain (Expr.elm:5137,5534; TailRec.elm:1596) and restored after; Dict.get/member at Expr.elm:4566,4927,5317; copied into PendingLambda.siblingMappings (:5380) |
| Compiler.GenerateMlir.Context | Context.kernelDecls | string-key,small,read-write,ordered-keys | ~130 kernel symbols declared (131 is_kernel decls in a Nov-22 self-compile MLIR) | whole codegen | 2 | Dict | none: ~130 entries, sorted emission needed | get-then-insert per kernel call site in insertKernelDecl (Context.elm:985-992); Backend.generateTrailer Dict.foldl emits the declarations in symbol order (Backend.elm:19… |
| Compiler.GenerateMlir.Context | Context.decoderExprs | string-key,small,read-write,unordered | one entry per let binding of the current function (~1-50; ~10^5 inserts per self-compile) | per function (emptied per node, Backend… | 2 | fix-access | small (~10^5 Dict inserts, read only by decoder fusion): write only when the bound expression can be a decode… | written for EVERY let in generateLetSingle (Expr.elm:5280 via Context.elm:906), read only by bytes decoder fusion (resolveDecoderExpr Expr.elm:2966-3051, BFReify) |
| Compiler.GenerateMlir.Context | Context.localEvaluatorParams | string-key,small,read-write,unordered | locals naming known functions in the current function (~0-10) | per function | 2 | keep | none: per-function small map | insert/remove at Expr.elm:2763-2770, Dict.get at :2747; emptied per node (Backend.elm:166) |
| Compiler.GenerateMlir.Context | Context.ctorBySpec | int-sparse-key,large,build-read,unordered | one per MonoCtor spec (est. 2-5k of 49,938 SpecIds) | whole codegen | 2 | Kv-by-id | Dict Int ~176 -> Int Kv ~85 ns (C.2), ~2x but ~10^5 reads: tens of ms | built once by buildCtorBySpec (Backend.elm:1403); read per call in TailRec.elm:538 and per call leaf in the sret/psplit fixpoints (Backend.elm:515,1192,1227; up to 31 sr… |
| Compiler.GenerateMlir.Context | Context.nullConsBySpec | int-sparse-key,large,build-read,unordered | one per nullary null-cons ctor or enum spec (est. 10^3; 14,818 eco.constant.null_cons use… | whole codegen | 2 | Kv-by-id | ~2x per probe (C.2) but small total; better: fold the four arity-0 constant tables into one per-spec entry (o… | buildNullConsBySpec (Backend.elm:1513); read per arity-0 global reference at Expr.elm:806 together with nullWordBySpec, then constCtorBySpec (:830) and constThunkBySpec … |
| Compiler.GenerateMlir.Context | Context.nullWordBySpec | int-sparse-key,small,build-read,unordered | one per nullary ctor spec of a nullable type (est. 10-100) | whole codegen | 2 | fix-access | small: probed first on every arity-0 global reference; merge with nullCons/constCtor/constThunk into one table | buildNullWordBySpec (Backend.elm:1470); Dict.get at Expr.elm:806 for every arity-0 reference |
| Compiler.GenerateMlir.Context | Context.constThunkBySpec | int-sparse-key,small,build-read,unordered | admitted constant thunks (est. 10^2) | whole codegen | 2 | Kv-by-id | small; or merge with the other arity-0 tables (see nullConsBySpec) | ConstThunks.build (ConstThunks.elm:105-126, Dict.foldl over verdicts to insert: order-free); Dict.get at Expr.elm:843 |
| Compiler.GenerateMlir.Context | Context.constCtorBySpec | int-sparse-key,small,build-read,unordered | one per Maybe Nothing ctor spec (est. 10^2) | whole codegen | 2 | Kv-by-id | small; or merge with the other arity-0 tables (see nullConsBySpec) | buildConstCtorBySpec (Backend.elm:1444); Dict.get at Expr.elm:830, Dict.member in ConstThunks.elm:298 |
| Compiler.GenerateMlir.Context | Context.fwdRefdLetNames | string-key,small,read-write,unordered | forward-referenced names of one let chain (~0-5) | per let chain | 2 | keep | none: per-scope small set | set per chain (Expr.elm:4931; TailRec.elm:1627-1633) and restored; Set.member at Expr.elm:5168,6989 and passed to tupleBinderPromotable/walkPromo |
| Compiler.GenerateMlir.Context | Context.splitAggParams | string-key,small,read-write,unordered | split aggregate parameters of the current function (~0-6) | per function / loop | 2 | keep | none: tiny | insert at Functions.elm:1186, TailRec.elm:408; Dict.get at Expr.elm:457, Patterns.elm:509, TailRec.elm:915; reset per node (Functions.elm:551) |
| Compiler.GenerateMlir.Context | Context.sretPromoted | int-sparse-key,small,build-read,unordered | ~775 $sret workers in a Nov-22 self-compile MLIR | whole codegen | 2 | Kv-by-id | ~2x per probe (C.2) on ~10^5 call-site reads: tens of ms | buildSretPromoted fixpoints (Backend.elm:565-700; Dict.filter, no ordered iteration); Dict.get per function (Functions.elm:576-582) and per call (Expr.elm:3458,6829,6961) |
| Compiler.GenerateMlir.Context | Context.psplitPromoted | int-sparse-key,small,build-read,unordered | ~49 $psplit workers in a Nov-22 self-compile MLIR | whole codegen | 2 | keep | none: tiny, and the fixpoint compares tables with == (Backend.elm:1019), which Kv does not offer | Dict.isEmpty short-circuit then Dict.get per call (Expr.elm:3370-3376); paramSplitAdmissible etc. read it; psplitFixpoint tests next == prev |
| Compiler.GenerateMlir.Context | Context.nullable | structure-key,hash-consed,small,build-read,unordered | same as TypeRegistry.nullable (nullable types, est. 10-100) | whole codegen | 2 | keep | none until §5.1: small table, same Data.HashMap as TypeRegistry.nullable | set from repr.nullable in withReprInfo (Context.elm:554); layoutMapGet per case/ctor in nullableInfo (Context.elm:671) |
| Compiler.GenerateMlir.Context | Context.tagged | structure-key,hash-consed,small,build-read,unordered | same as TypeRegistry.tagged (tagged unions, est. 10-100) | whole codegen | 2 | keep | none until §5.1: small table | set from repr.tagged (Context.elm:555); layoutMapGet/member per ctor/case in tagFormOf/isTagged (Context.elm:591,618) |
| Compiler.GenerateMlir.Context | TypeRegistry.typeIds | structure-key,hash-consed,large,read-write,unordered | ~9,325 registered types (type_table of a Nov-22 self-compile MLIR) | whole codegen | 2 | Kv-by-id | after §5.1: Data.HashMap on a 42 %-colliding layout hash -> Kv/Array on a layout-form id (C.2: 157 -> 28-85 n… | get-or-create per type reference (getOrCreateTypeIdForMonoType, Context.elm:774,790; insert :753); TypeTable lookupTypeId per field (TypeTable.elm:384); emission order c… |
| Compiler.GenerateMlir.Context | TypeRegistry.ctorShapes | structure-key,hash-consed,large,build-read,unordered | one per custom type layout (est. 10^3) | whole codegen | 2 | Kv-by-id | after §5.1: as typeIds; ~10^5 reads (every function's logical param/result types) | the graph's ctorShapes (Context.elm:391); layoutMapGet in LogicalTypes.customDescFor (LogicalTypes.elm:137) for each param of every emitted function (Functions.elm:813,9… |
| Compiler.GenerateMlir.Context | Context.ecoSystemManagers | string-key,small,read-write,ordered-keys | eco/system effect-manager home modules reached (0-10) | whole codegen | 1 | keep | none: tiny | Set.insert per manager leaf (Functions.elm:392); generateRegisterPorts emits one registration call per home in set order (Functions.elm:146,220): output order |
| Compiler.GenerateMlir.Context | Context.inlineBodies | int-sparse-key,large,build-read,ordered-keys | one per non-recursive, non-case inlinable spec (est. 10^4 of 49,938 specs) | whole codegen | 1 | remove | saves a whole-program call-graph build (MonoInlineSimplify.buildCallGraph) + ~10^4 Dict inserts at codegen st… | built by MonoInlineSimplify.buildBodyLookup (InlineSimplify.elm:179-215); Dict.get in BFReify.reifyMapBody (Reify.elm:849); findLetInInlineBodies (Expr.elm:2879-2911) Di… |
| Compiler.GenerateMlir.Context | TypeRegistry.printShapes | structure-key,hash-consed,small,build-read,unordered | pre-erasure shapes of erased/printed types (est. 10^2) | whole codegen | 1 | keep | none: read per type registration only | repr.printShapes (Context.elm:548); layoutMapGet in printShapesOf (:528) per getNestedTypes and in erasableOf (:566) |
| Compiler.GenerateMlir.Context | TypeRegistry.erasedKeys | structure-key,hash-consed,small,build-read,unordered | erased wrapper types (est. 10-100) | whole codegen | 1 | keep | none: small | layoutMapMember in nullableOfPrintType/taggedOfPrintType (Context.elm:632,654); erasableOf folds it into a list for EraseWrappers.erasableFromList (:564, order-free look… |
| Compiler.GenerateMlir.Context | TypeRegistry.nullable | structure-key,hash-consed,small,build-read,unordered | same as Context.nullable | whole codegen | 1 | keep | same as Context.nullable | duplicate reference to repr.nullable (Context.elm:551); read in nullableOfPrintType (:658) |
| Compiler.GenerateMlir.Context | TypeRegistry.tagged | structure-key,hash-consed,small,build-read,unordered | same as Context.tagged | whole codegen | 1 | keep | same as Context.tagged | duplicate reference to repr.tagged (Context.elm:552); read in taggedOfPrintType (:636) |
| Compiler.GenerateMlir.Context | PendingLambda.siblingMappings | string-key,small,build-read,unordered | the let chain's names when the lambda was queued (~1-20) | per pending lambda | 1 | keep | none: shares the currentLetSiblings Dict | copied from currentLetSiblings (Expr.elm:1192,5380,5714); Lambdas.elm:237-257 removes the self name and merges into varMappings |
| Compiler.GenerateMlir.CtorCensus | Table.byShape | string-key,small,build-read,unordered | one per constructor shape counted, only when repr.census is set | whole codegen (debug only) | 0 | keep | none: census is a report, off by default | built in CtorCensus.build (CtorCensus.elm:234-246); Dict.get in idForShape (:274) and idForBytesFusionJust (:286); empty table when off |
| Compiler.GenerateMlir.TypeTable | TypeTableAccum.strings | string-key,small,read-write,unordered | ~3,387 field/ctor names (type_table strings of a Nov-22 self-compile MLIR) | per program (type table build) | 1 | keep | none: built once at the end, ~10^4 probes | getOrCreateStringIndex (TypeTable.elm:269-277); emission re-sorts by index (Dict.toList /> List.sortBy Tuple.second, :239-243), so key order is not used |
| Compiler.IR.Canonical | Annotation.Forall | string-key,small,build-read,ordered-keys | type vars of a scheme, 0-4 | whole run (interfaces/annotations) | 2 | keep | none: 0-4 entries, Patricia/Kv win <=1.2x is noise (B.2 #15) | same FreeVars as TypedDef row; read on every instantiation of an annotation; encoder Canonical.elm:845 needs ascending order |
| Compiler.IR.Canonical | Type.TRecord | string-key,small,build-read,ordered-keys | record fields of one type, 1-30 | per type value | 2 | keep | none: small, and sorted order is semantic | fieldsToList (Canonical.elm:494-505) is Dict.toList then sort by index; TypeTable interns a record's fields in field-name order (Typed/TypeTable.elm:164); unify merges s… |
| Compiler.IR.Canonical | FreeVars.(type alias) | string-key,small,build-read,ordered-keys | 0-4 type vars | per definition | 2 | keep | none: tiny | Dict Name (); encoder Canonical.elm:845 relies on ascending Dict.keys |
| Compiler.IR.Canonical | Expr_.Update | string-key,small,build-read,ordered-keys | fields per record update, 1-5 | per definition | 1 | keep | none: tiny per-expression map, cold | Data.Map keyed by the Located Name's String; encoded in key order (Canonical.elm:1444 assocListDict); downstream Opt/TOpt records folded in key order (Monomorphize/Solve… |
| Compiler.IR.Canonical | Expr_.Record | string-key,small,build-read,ordered-keys | fields per record literal, 1-15 | per definition | 1 | keep | none: tiny per-expression map | as Update row; Canonical.elm:1450 encoder; LocalOpt/Typed/Expression.elm:271 converts to TOpt.Record whose Dict.toList order threads mono state (Translate.elm:738) |
| Compiler.IR.Canonical | Def.TypedDef | string-key,small,build-read,ordered-keys | type vars of an annotation, 0-4 | per definition | 1 | keep | none: tiny | FreeVars = Dict Name (); written once from the annotation; encoded as Dict.keys ascending (Canonical.elm:845 freeVarsEncoderS) |
| Compiler.IR.Canonical | ModuleData.unions | string-key,small,build-read,ordered-keys | custom types per module, 0-50 | per module | 1 | keep | none: per-module, cold | module unions; copied into TypeEnv.fromCanonical and interfaces; serialized in key order (artifact determinism) |
| Compiler.IR.Canonical | ModuleData.aliases | string-key,small,build-read,ordered-keys | aliases per module, 0-30 | per module | 1 | keep | none: per-module, cold | same as unions row |
| Compiler.IR.Canonical | Exports.Export | string-key,small,build-read,ordered-keys | exposed names per module, 1-100 | per module | 1 | keep | none: per-module, cold | module export list; read when building interfaces/docs |
| Compiler.IR.Canonical | ModuleData.binops | string-key,small,build-read,ordered-keys | binops per module, 0-10 (mostly 0) | per module | 0 | keep | none: tiny, cold | same as unions row |
| Compiler.IR.Canonical | Effects.Ports | string-key,small,build-read,ordered-keys | ports per module, 0 in the self-compile | per module | 0 | keep | none: unused in self-compile | port declarations; tiny |
| Compiler.IR.Canonical | Port.Incoming | string-key,small,build-read,ordered-keys | 0-2 type vars | per module | 0 | keep | none: ports, cold | FreeVars of a port's type; encoder Canonical.elm:845 |
| Compiler.IR.Canonical | Port.Outgoing | string-key,small,build-read,ordered-keys | 0-2 type vars | per module | 0 | keep | none: ports, cold | same as Incoming row |
| Compiler.IR.Canonical | Payload.PayloadRecord | string-key,small,build-read,ordered-keys | fields of a port record payload, 1-10 | per module | 0 | keep | none: ports, cold | the Int is the field's source index; payload decoders/encoders generated in field order |
| Compiler.IR.Canonical.Interface | InterfaceData.values | string-key,small,build-read,ordered-keys | exposed values per module interface, ~10-200 | whole run (loaded interfaces) | 1 | keep | none: read per import resolution, ~1.2x at best | interface values; folded into canonicalize's foreign env per import; serialized in key order to interface artifacts |
| Compiler.IR.Canonical.Interface | InterfaceData.unions | string-key,small,build-read,ordered-keys | 0-30 per interface | whole run | 1 | keep | none | same as values row |
| Compiler.IR.Canonical.Interface | InterfaceData.aliases | string-key,small,build-read,ordered-keys | 0-20 per interface | whole run | 1 | keep | none | same as values row |
| Compiler.IR.Canonical.Interface | InterfaceData.binops | string-key,small,build-read,ordered-keys | 0-10 per interface | whole run | 0 | keep | none | same as values row |
| Compiler.IR.Canonical.Interface | DependencyInterface.Private | string-key,small,build-read,ordered-keys | private unions/aliases of a dependency package module, 0-30 | whole run | 0 | keep | none: cold | DependencyInterface for package modules; only read to resolve types re-exported through other modules |
| Compiler.IR.Kernel.Chunk | Foreigns.(type alias) | string-key,small,build-read,unordered | foreign kernel module imports, 0-20 | per module | 0 | keep | none: tiny, cold | kernel JS file imports to their package (Kernel/Chunk.elm:149); built in Builder/Deps/Details.elm:1096 |
| Compiler.IR.Mono | MonoType.MRecord | string-key,small,build-read,ordered-keys | record fields, 1-30 | whole run (interned MonoType) | 3 | keep | none: sorted order is the layout; small | mRecord (Mono.elm:546-558) folds the hash in key order; codegen takes field order from Dict.values (GenerateMlir/Context.elm:699); every MonoType walk visits it |
| Compiler.IR.Mono | LayoutMap.(type alias) | structure-key,small,read-write,ordered-insert | ctorShapes ~10^3 (est.), codegen typeIds ~10^3-10^4 (est.) | whole run (repr passes, codegen) | 3 | Kv-by-id | ~1.5-2x (Data.HashMap -> Kv) now; Int Kv/Array on a layout-form id after §5.1 (C.2: 28-47 ns vs ~157-287); pl… | Data.HashMap iterates in insertion order and some folds depend on it: NullableMaybe.elm:417 list feeds assignNullWords, which drops the first candidate to fail in list o… |
| Compiler.IR.Mono | SpecializationRegistry.mapping | structure-key,large,read-write,unordered,hash-consed | 49,938 (A.1 #8) | whole run (emptied at end, clearLssTabl… | 2 | Kv | 400 -> ~227 ns/op mock (1.76x, B.2 #8); ~0.15 % of a self-compile; Kv-by-id on (global id, type id) after §5.… | SpecKeyMap get-or-create in Registry.elm:135/146/175/206; only get/insert, never iterated; key holds interned MonoType |
| Compiler.IR.Mono | SpecializationRegistry.reverseMapping | int-dense-key,large,read-write,ordered-keys | 49,938 (A.1 #8, mono.registry) | whole run | 2 | keep | none: already an Array indexed by SpecId (dense) | Array.push per new spec (Registry.elm:147/207), set on merge (:191/:290), Array.get by SpecId (:283/:299); foldlLive iterates in ascending SpecId (Registry.elm:322) |
| Compiler.IR.Mono | SpecializationRegistry.countByGlobal | string-key,large,read-write,unordered | 10,311 (census mono.countByGlobal) | whole run (emptied at end) | 2 | Kv | Dict String get-then-update 460 -> ~213 ns (2.16x, B.2 #11); toComparableGlobal String built per op; then Kv-… | bumpCountByGlobal per new spec (Registry.elm:106-110), createdCount reads per demand in Solver/Engine.elm:1660/1851 and Subst/Monomorphize.elm:354; never iterated |
| Compiler.IR.Mono | MonoGraph.MonoGraph | int-dense-key,structure-key,large,build-read,ordered-keys | nodes/callEdges 49,938 (dense SpecId); ctorShapes ~10^3 (custom-type instances, est.); ls… | whole run (end of mono to codegen) | 2 | keep | none for the record: nodes/callEdges are Arrays by SpecId and specHasEffects/specValueUsed BitSets (right); s… | composite: nodes emitted in SpecId order; ctorShapes LayoutMap read per ctor op in codegen (Context.elm:533, Patterns.elm:956); lssMemberOrigins/Kinds/Blocked Dict Int a… |
| Compiler.IR.Mono | ReprInfo.printShapes | structure-key,small,build-read,unordered | custom-type instances before erasure, ~10^3 (est.: same as ctorShapes) | whole run (codegen) | 2 | Kv-by-id | LayoutMap -> Kv ~1.5-2x per lookup now; Int Kv on the layout-form id after §5.1 (28 vs 157-287 ns class, C.2) | copy of ctorShapes from before EraseWrappers; read by layoutMapGet in GenerateMlir/Context.elm:528/566 for Debug.toString type table; EraseWrappers.elm:1208 only tests e… |
| Compiler.IR.Mono | ReprInfo.erasedKeys | structure-key,small,build-read,unordered | erased wrapper instances, ~10^2 (est.) | whole run (codegen) | 2 | KvSet | small; ~1.5x per membership test | LayoutMap (): built EraseWrappers.elm:1129, layoutMapMember per type in GenerateMlir/Context.elm:632/654; folded only into an Erasable map (Context.elm:564, order-free) |
| Compiler.IR.Mono | ReprInfo.nullable | structure-key,small,build-read,unordered | Maybe-shaped nullable instances, ~10^2 (est.) | whole run | 2 | Kv-by-id | ~1.5x per lookup; small table | built NullableMaybe.elm:402 (layoutMapMap); read per ctor/case in GenerateMlir/Context.elm:658/671 and RepresentationMeets.elm:704; Pipeline/Steps.elm:563 folds keys int… |
| Compiler.IR.Mono | ReprInfo.tagged | structure-key,small,build-read,unordered | tagged unions, ~10^2 (est.) | whole run (codegen) | 2 | Kv-by-id | ~1.5x per lookup; small | built TaggedUnions.taggedForms (TaggedUnions.elm:303); read per ctor op GenerateMlir/Context.elm:591/618/636 |
| Compiler.IR.Mono | SpecMap.(type alias) | structure-key,small,read-write,ordered-insert | instances per let-bound function, 2-5; Cse/CafDedupe buckets small | per function | 2 | keep | none: small maps (<=1.2x); if Data.HashMap is retired (§4.2) this must become SeqDict, not Kv | insertion order is used: Monomorphize/Solver/Translate.elm:6565-6572 ('Instances iterate in recording order, the order their $N names were given in'); MonoOpt/Cse.elm:36… |
| Compiler.IR.Mono | LayoutSet.(type alias) | structure-key,small,read-write,unordered | per pass, ~10-10^3 | per pass | 2 | KvSet | ~1.5x per membership; small | LayoutMap (): KernelVisible.elm:91/132/360/439, EraseWrappers.elm:545-551 and 748-752 (reachability, order-free), TaggedUnions.elm:81-130 |
| Compiler.IR.Mono | SpecKeyMap.(type alias) | structure-key,large,read-write,unordered,hash-consed | registry mapping 49,938; callMemo 2,730 (A.1 #8/#14) | whole run | 2 | Kv | 1.76x (registry) / 1.96x (memos) on the mock (B.2 #8/#14); Kv-by-id after §5.2 | SpecKeyMap users: Registry mapping, Engine.callMemo (Solver/Engine.elm:477/3141/3153), merge 'seen' map (Solver/Monomorphize.elm:224); none iterated |
| Compiler.IR.Mono | ReprInfo.tagCensus | structure-key,small,build-read,unordered | multi-ctor types when census on, ~10^2 | per run, census only | 0 | keep | none: census/report only | filled only when the constructor census is on (Mono.elm:3150-3155); read CtorCensus.elm:190 |
| Compiler.IR.Mono.Intern | Intern.Intern | structure-key,large,read-write,unordered,hash-consed | 381,542 (A.1 #1); plus the widenSets memo (uncounted) | whole run | 3 | Kv | 623 -> ~405 ns/probe (B.2/C.3 #1), table is 4.6 % of a self-compile; needs §5.1 eco.hash first (51 % of entri… | hashCons get-or-insert Intern.elm:240-247; widenSets memo second map Intern.elm:448/482; size/entries call HashMap.size after every interned node (Intern.elm:160/411) so… |
| Compiler.IR.Mono.Intern | Intern.ReadOnly | structure-key,large,build-read,unordered,hash-consed | same tables as Intern (read-only view) | per phase (read-only view of the live t… | 3 | Kv | same as Intern row | same as Intern row; probeRO Intern.elm:254 lookups only, no inserts |
| Compiler.IR.Optimized | Expr.Update | string-key,small,build-read,ordered-keys | fields per update, 1-5 | per definition | 0 | keep | none: erased (JS) path; native path builds only a stub graph | JS backend only (Compile.elm:93 typedPathStub); generateTrackedRecord emits fields in key order (GenerateJs/Expression.elm:256-260) |
| Compiler.IR.Optimized | Expr.Record | string-key,small,build-read,ordered-keys | fields per record, 1-15 | per definition | 0 | keep | none: JS path only | GenerateJs/Expression.elm:263 generateRecord emits in key order |
| Compiler.IR.Optimized | Expr.TrackedRecord | string-key,small,build-read,ordered-keys | fields per record, 1-15 | per definition | 0 | keep | none: JS path only | GenerateJs/Expression.elm:266; encoder Optimized.elm:884 |
| Compiler.IR.Optimized | Expr.Shader | string-key,small,build-read,ordered-keys | shader attributes/uniforms, 0-10 | per definition | 0 | keep | none: no shaders in self-compile | EverySet.toList emitted into a JS object (GenerateJs/Expression.elm:303) |
| Compiler.IR.Optimized | GlobalGraph.GlobalGraph | structure-key,string-key,large,build-read,ordered-keys | whole-program erased nodes ~1.4x10^4 when on the JS path; field counts ~10^3 | whole run (JS path only) | 0 | keep | none: only built on the erased/JS path (stub on the native path) | nodes looked up in GenerateJs traversal; field counts Dict Name Int folded in key order by Mode.shortenFieldNames (GenerateJs/Mode.elm:91-93: ties broken by ascending na… |
| Compiler.IR.Optimized | LocalGraph.LocalGraph | structure-key,string-key,small,build-read,ordered-keys | per module nodes ~50, field counts ~50 | per module | 0 | keep | none: JS path | same as GlobalGraph row; native path uses Opt.typedPathStub (empty) |
| Compiler.IR.Optimized | Node.Define | structure-key,small,build-read,unordered | deps per node, 1-30 | per definition | 0 | keep | none | dependency set; GenerateJs/Generate.elm:248 sorts deps itself, so set order unused |
| Compiler.IR.Optimized | Node.TrackedDefine | structure-key,small,build-read,unordered | deps per node, 1-30 | per definition | 0 | keep | none | same as Define row |
| Compiler.IR.Optimized | Node.Cycle | structure-key,small,build-read,unordered | deps per node, 1-30 | per definition | 0 | keep | none | same as Define row |
| Compiler.IR.Optimized | Node.Kernel | structure-key,small,build-read,unordered | deps per kernel chunk, 1-30 | per module | 0 | keep | none | same as Define row |
| Compiler.IR.Optimized | Node.PortIncoming | structure-key,small,build-read,unordered | 0 in self-compile | per module | 0 | keep | none | ports; same as Define row |
| Compiler.IR.Optimized | Node.PortOutgoing | structure-key,small,build-read,unordered | 0 in self-compile | per module | 0 | keep | none | ports; same as Define row |
| Compiler.IR.Source.Shader | Types.Types | string-key,small,build-read,ordered-keys | GLSL attributes/uniforms/varyings, 0-10 each | per definition | 0 | keep | none: shaders absent from self-compile | Shader type info, Data.Map; only used for shader type checking |
| Compiler.IR.Typed.Canonical | ExprTypes.(type alias) | int-dense-key,small,build-read,unordered | node ids per module, ~10^3-10^4 | per module | 3 | keep | none: already an Array indexed by dense node id | ExprTypes = Array (Maybe Can.Type) by node id; same type as NodeTypes |
| Compiler.IR.Typed.Canonical | NodeTypes.(type alias) | int-dense-key,small,build-read,unordered | node ids per module, ~10^3-10^4 | per module | 3 | keep | none: Array by dense node id | same as ExprTypes row |
| Compiler.IR.Typed.Canonical | ExprVars.(type alias) | int-dense-key,small,build-read,unordered | node ids per module, ~10^3-10^4 | per module | 3 | keep | none: Array by dense node id | per-node solver variables; meaningful only with the module's solver store |
| Compiler.IR.Typed.Canonical | Def.TypedDef | string-key,small,build-read,ordered-keys | 0-4 type vars | per definition | 1 | keep | none: tiny | same FreeVars as Canonical TypedDef row (encoder Canonical.elm:845) |
| Compiler.IR.Typed.Canonical | ModuleData.unions | string-key,small,build-read,ordered-keys | 0-50 per module | per module | 1 | keep | none | copy of Can.ModuleData unions |
| Compiler.IR.Typed.Canonical | ModuleData.aliases | string-key,small,build-read,ordered-keys | 0-30 per module | per module | 1 | keep | none | copy of Can.ModuleData aliases |
| Compiler.IR.Typed.Canonical | ModuleData.binops | string-key,small,build-read,ordered-keys | 0-10 per module | per module | 0 | keep | none | copy of Can.ModuleData binops |
| Compiler.IR.Typed.Optimized | Expr.Record | string-key,small,build-read,ordered-keys | fields per record, 1-15 | per definition | 2 | keep | none: sorted order is used | Monomorphize/Solver/Translate.elm:738-750 threads solver state over Dict.toList fields (fresh ids follow key order); encoder Typed/Optimized.elm:1185 |
| Compiler.IR.Typed.Optimized | GlobalGraph.GlobalGraph | structure-key,large,build-read,ordered-keys | nodes 13,980 (A.1 #10 toptNodes); annotations ~1.4x10^4; schemeRoots ~1.4x10^4; varSupers… | whole run (assembly to mono) | 2 | keep | none for nodes (mono already reads the toptNodes HashMap copy, #10); field counts: remove; annotations: see A… | PreMono passes thread a ctx through Dict.foldl in key order (PreMono/EtaExpand.elm:279, InlineSimplify.elm:1186, AliasForward.elm:373) and encoder Typed/Optimized.elm:64… |
| Compiler.IR.Typed.Optimized | AnnotationsByGlobal.(type alias) | structure-key,large,build-read,unordered | ~1.4x10^4 (one per annotated global; cf. toptNodes 13,980) | whole run (mono) | 2 | Kv | Data.Map with toComparableGlobal per lookup at every call site; a Kv TOpt.Global copy as for toptNodes (~185 … | read per call site by Solver/Translate.elm:7341 lookupAnnotation and LssInfer.elm:259 sigSourceTypeFor ('every call site goes through this'), Subst/Specialize.elm:174/22… |
| Compiler.IR.Typed.Optimized | Expr.Update | string-key,small,build-read,ordered-keys | fields per update, 1-5 | per definition | 1 | keep | none: tiny | encoder Typed/Optimized.elm:1200 assocListDict (key order) |
| Compiler.IR.Typed.Optimized | Expr.TrackedRecord | string-key,small,build-read,ordered-keys | fields per record, 1-15 | per definition | 1 | keep | none | as Record row |
| Compiler.IR.Typed.Optimized | LocalGraphData.nodes | structure-key,small,build-read,ordered-keys | nodes per module, ~50 | per module | 1 | keep | none: per-module | encoder Typed/Optimized.elm:699 writes key order; GraphAssembly.elm:170-212 folds it to re-key annotations |
| Compiler.IR.Typed.Optimized | LocalGraphData.fields | string-key,small,read-write,unordered | field names per module, ~10-100 | per module | 1 | remove | removes per-node mergeFieldCounts work in the typed optimizer; small | write-only on the typed path: built LocalOpt/Typed/Module.elm:373/493/621/808, unioned GraphAssembly.elm:212, not encoded (empty in decoded graphs), no reader (the JS ba… |
| Compiler.IR.Typed.Optimized | LocalGraphData.annotations | string-key,small,build-read,ordered-keys | top-level annotated defs per module, ~10-100 | per module | 1 | keep | none: per-module | Annotations alias; read by name in GraphAssembly.elm:176-186 (Dict.get per node) to re-key by Global |
| Compiler.IR.Typed.Optimized | LocalGraphData.schemeRoots | string-key,small,build-read,unordered | defs per module ~10-100, inner per scheme 0-4 | per module | 1 | keep | none | re-keyed by Global in GraphAssembly; consumed by AssignMVarIds (AssignMVarIds.elm:273) then dropped (DMap.empty, :278) |
| Compiler.IR.Typed.Optimized | LocalGraphData.varSupers | string-key,small,build-read,unordered | type-var names with super constraints per module, ~0-100 (est.) | per module | 1 | keep | none | unioned in GraphAssembly; read by AssignMVarIds.elm:273-276 then dropped (Dict.empty, :278) |
| Compiler.IR.Typed.Optimized | Node.Define | structure-key,small,build-read,unordered | deps per node, 1-30 | per definition | 1 | keep | none | LiftClosedArgs.elm:589 / InlineSimplify.elm:953 feed deps to an SCC whose result is used only as cycle membership |
| Compiler.IR.Typed.Optimized | Node.TrackedDefine | structure-key,small,build-read,unordered | deps per node, 1-30 | per definition | 1 | keep | none | same as Define row |
| Compiler.IR.Typed.Optimized | Node.Cycle | structure-key,small,build-read,unordered | deps per cycle, 1-30 | per definition | 1 | keep | none | same as Define row |
| Compiler.IR.Typed.Optimized | Annotations.(type alias) | string-key,small,build-read,ordered-keys | top-level defs per module, ~10-100 | per module | 1 | keep | none | Annotations; see LocalGraphData.annotations row |
| Compiler.IR.Typed.Optimized | SchemeRootsByGlobal.(type alias) | structure-key,large,build-read,unordered | ~1.4x10^4 defs, inner 0-4 | whole run until AssignMVarIds | 1 | keep | none: consumed once then dropped | read by AssignMVarIds rewrite (AssignMVarIds.elm:273), replaced by DMap.empty (:278); encoder Typed/Optimized.elm:1914 |
| Compiler.IR.Typed.Optimized | Expr.Shader | string-key,small,build-read,unordered | 0-10 | per definition | 0 | keep | none: no shaders | shader sets |
| Compiler.IR.Typed.Optimized | Node.PortIncoming | structure-key,small,build-read,unordered | 0 in self-compile | per module | 0 | keep | none | ports |
| Compiler.IR.Typed.Optimized | Node.PortOutgoing | structure-key,small,build-read,unordered | 0 in self-compile | per module | 0 | keep | none | ports |
| Compiler.IR.Typed.TypeEnv | ModuleTypeEnv.unions | string-key,small,build-read,ordered-keys | custom types per module, 0-50 | whole run (inside GlobalTypeEnv) | 2 | keep | none: inner per-module map, small (~1.2x) | inner Dict.get in Monomorphize/Analysis.elm:368 lookupUnion, called per pattern projection (Solver/Translate.elm:7164/7188); encoded in key order |
| Compiler.IR.Typed.TypeEnv | GlobalTypeEnv.(type alias) | structure-key,small,build-read,ordered-keys | modules with types, ~300-400 in a self-compile (285 checked + deps) | whole run | 2 | Kv | Data.Map with toComparableCanonical String built per lookup; Kv keyed by ModuleName.Canonical ~2x per lookup … | lookupUnion per pattern projection (Monomorphize/Analysis.elm:368; Solver/Translate.elm:7164/7188; Subst/Specialize.elm:921); encoder TypeEnv.elm:185 writes key order (k… |
| Compiler.IR.Typed.TypeEnv | ModuleTypeEnv.aliases | string-key,small,build-read,ordered-keys | aliases per module, 0-30 | whole run | 1 | keep | none | as unions row |
| Compiler.IR.Typed.TypeTable | Builder.Builder | structure-key,small,build-read,unordered | median 295, p90 1,443, max 9,749 (A.1 #2) | per module | 3 | Kv | hash walk of the whole Can.Type is 4.5 % of a self-compile; Kv ~1.46x on the container (287 -> ~197 ns, B.2 #… | intern get-or-insert TypeTable.elm:177-195 (hashType walks the type each op); order kept in the separate rev list (A.3), so ids map is never iterated |
| Compiler.IR.Typed.TypeTable | TypeTable.TypeTable | structure-key,small,build-read,unordered | same as Builder row (frozen) | per module (encode) | 3 | Kv | same as Builder row: refMaybe/ref rehash the full type per encoded expression | frozen ids read by TypeTable.ref per expression meta in Typed/Optimized.elm:766/776/807/815 (TypeTable.elm:425 HashMap.getHashed (hashType t)); entries List keeps the or… |
| Compiler.IR.Typed.TypeTable | Decoded.Decoded | int-dense-key,small,build-read,ordered-keys | median 295, p90 1,443 (A.1 #2) | per module (decode) | 2 | keep | none: already an Array indexed by dense type id | decoder Array.push in id order (TypeTable.elm:584-591), Array.get by id in refDecoder (:617) |
| Compiler.IR.Typed.TypeVars | FlatType.Record1 | string-key,small,read-write,ordered-keys | record fields, 1-30 | per type checker variable | 3 | keep | none: sorted merge is required; small | unify merges two field Dicts with Dict.merge (Type/Unify.elm:1052); ErrorType.elm:937 too |
| Compiler.LocalOpt.Erased.Expression | Cycle.(type alias) | string-key,small,build-read,unordered | names of one recursive group, ~1-10 | per cycle | 0 | keep | JS path only | LocalOpt/Erased/Expression.elm |
| Compiler.LocalOpt.Erased.Module | Annotations.(type alias) | string-key,small,read-write,ordered-keys | one per top-level annotation, ~10-300 | per module | 0 | keep | JS path only | LocalOpt/Erased/Module.elm |
| Compiler.LocalOpt.Erased.Module | Nodes.(type alias) | structure-key,small,read-write,ordered-keys | one per node of a module, ~10-10^3 | per module | 0 | keep | JS path only | LocalOpt/Erased/Module.elm; Data.Map encoded/merged in key order (GraphAssembly.elm:56-67) |
| Compiler.LocalOpt.Erased.Names | Tracker.Tracker | structure-key,string-key,small,read-write,ordered-keys | per definition: deps ~5-30, fields ~0-20 | per definition | 0 | keep | erased (JS) path only, not run by the native self-compile (Compile.elm:214-224 builds only Opt.typedPathStub) | same as TResultProps.deps/fields; LocalOpt/Erased/Names.elm:122 run |
| Compiler.LocalOpt.Erased.Names | TResultProps.deps | structure-key,small,read-write,ordered-keys | globals referenced by one definition, ~5-30 | per definition | 0 | keep | JS path only; String key toComparableGlobal built per insert (Names.elm:158-241) but cold | consumer: GenerateJs walks Opt node deps in set order to emit JS (output order) |
| Compiler.LocalOpt.Erased.Names | TResultProps.fields | string-key,small,read-write,ordered-keys | record field names used by one definition, ~0-20 | per definition, merged per module | 0 | keep | JS path only | LocalOpt/Erased/Names.elm:257-303; merged into Opt.LocalGraph fields, used for JS field-name shortening |
| Compiler.LocalOpt.Typed.Expression | Annotations.(type alias) | string-key,small,build-read,unordered | one per top-level annotation, ~10-300 | per module | 2 | keep | read by Dict.get per top-level reference in a module; small | LocalOpt/Typed/Expression.elm Annotations; same structure as Compile TypedArtifactsData.annotations |
| Compiler.LocalOpt.Typed.Expression | Cycle.(type alias) | string-key,small,build-read,unordered | names of one recursive group, ~1-10 | per cycle | 1 | keep | tiny | LocalOpt/Typed/Expression.elm: membership test per VarLocal in a cycle |
| Compiler.LocalOpt.Typed.Module | Annotations.(type alias) | string-key,small,read-write,ordered-keys | one per top-level annotation, ~10-300 | per module | 1 | keep | small; serialized in key order | LocalOpt/Typed/Module.elm:239,375 Dict.insert; becomes LocalGraphData.annotations, encoded BE.stdDict (IR/Typed/Optimized.elm:700) |
| Compiler.LocalOpt.Typed.Module | TypedNodes.(type alias) | structure-key,small,read-write,ordered-keys | one per node of a module, median ~50, up to ~10^3 | per module | 1 | keep | Data.Map keyed by toComparableGlobal String built per insert (Module.elm:806), but per module and cold; key o… | LocalOpt/Typed/Module.elm Data.Map.insert per definition; merged by Builder/GraphAssembly.elm:211 Data.Map.union; encoded in key order by the typed graph encoder (IR/Typ… |
| Compiler.LocalOpt.Typed.Names | Tracker.Tracker | structure-key,string-key,small,read-write,unordered | per definition: deps ~5-30, fields ~0-20, locals ~0-30 | per definition | 2 | KvSet | see deps (KvSet, no per-insert String key), fields (remove), locals (keep) | LocalOpt/Typed/Names.elm:140 run; one Tracker per top-level definition (LocalOpt/Typed/Module.elm:457-798) |
| Compiler.LocalOpt.Typed.Names | TResultProps.deps | structure-key,small,read-write,unordered | globals referenced by one definition, ~5-30 | per definition (stored in TOpt nodes un… | 2 | KvSet | each insert builds a toComparableGlobal String (Names.elm:177-273) then a Dict String walk; KvSet on the Glob… | read only by PreMono/AliasForward.elm:402-432 (insert) and PreMono/LiftClosedArgs.elm:560-590 (EverySet.toList into an SCC whose result is a membership Dict); not serial… |
| Compiler.LocalOpt.Typed.Names | TResultProps.fields | string-key,small,read-write,unordered | record field names per definition, ~0-20 | per definition, merged per module | 2 | remove | write-only on the typed path: built per field access and merged with Dict.merge (Names.elm:290-320, Module.el… | flows to LocalGraphData.fields then GlobalGraph fields (Builder/GraphAssembly.elm:212); every reader passes it through (PreMono rewriteGraph) and the encoder drops it (I… |
| Compiler.LocalOpt.Typed.Names | TResultProps.locals | string-key,small,read-write,unordered | locals in scope with their types, ~0-30 | per scope | 2 | keep | per-scope map, ~1.2x at best (B.2 scopes) | extended LocalOpt/Typed/Names.elm:358, read 372 Dict.get; restored after the scope (362) |
| Compiler.LocalOpt.Typed.NormalizeLambdaBoundaries | RenameEnv.(type alias) | string-key,small,read-write,unordered | renames in one lambda nest, ~0-10 | per definition walk / scope | 1 | keep | tiny | LocalOpt/Typed/NormalizeLambdaBoundaries.elm:113,155 insertRename; Dict.get per local var |
| Compiler.MonoOpt.AbiCloning | AbiCloningStats.declineByMember | int-sparse-key,small,read-write,ordered-keys | est. hundreds (members with declined sites); never measured | per run (AbiCloning pass) | 2 | fix-access | always collected per declined site but read only by the LSS census report; gate on census: saves a Dict inser… | AbiCloning.elm:1511 bumpDict per Decline; only reader Builder/Generate.elm:1869 topOf (Dict.toList /> sortBy count, ties fall back to key order) |
| Compiler.MonoOpt.AbiCloning | AbiCloningStats.memberReps | int-sparse-key,small,read-write,ordered-keys | est. hundreds (members declined or in multi-sets) | per run (AbiCloning pass) | 2 | fix-access | always collected and memberRepsOf (a full fold over mi.buckets) is recomputed and reinserted on every decline… | AbiCloning.elm:1512 and :1638-1644 (Dict.insert m (memberRepsOf mi)); read only Generate.elm:1857 repsFor in the census report |
| Compiler.MonoOpt.AbiCloning | AbiCloningStats.multiSetSiteHist | int-dense-key,small,read-write,ordered-keys | ~10 (one per lambda-set size) | per run | 2 | fix-access | always collected per multi-member site, read only by census; tiny table so the win is skipping the bump, ~0 | AbiCloning.elm:1647; Generate.elm:1874 Dict.toList prints sizes in ascending key order |
| Compiler.MonoOpt.AbiCloning | AbiCloningStats.multiSetMembers | int-sparse-key,small,read-write,ordered-keys | est. hundreds-low thousands (members appearing in multi-member sets) | per run | 2 | fix-access | always collected per member of every multi-member set, read only by census; gate on census | AbiCloning.elm:1637 bumpDict mid; Generate.elm:1879 topOf (sort by count, ties by key order) |
| Compiler.MonoOpt.AbiCloning | AbiCloningStats.topSiteShapes | string-key,small,read-write,ordered-keys | ~10 (calleeShape names: local/global/kernel/...) | per run | 2 | fix-access | bumped on every LTop call site though only the census reads it; gate on census, ~0 | AbiCloning.elm:1663 bumpDictStr (calleeShape func); Generate.elm:1884 sortBy count (ties by key order) |
| Compiler.MonoOpt.AbiCloning | AbiCloningStats.varSiteShapes | string-key,small,read-write,ordered-keys | ~10 (calleeShape names) | per run | 2 | fix-access | same as topSiteShapes for LVar sites; gate on census | AbiCloning.elm:1686; Generate.elm:1890 sortBy count |
| Compiler.MonoOpt.AbiCloning | MemberInfo.buckets | string-key,small,build-read,unordered | a few fingerprints per member (one per distinct param/return shallow layout) | per run (instance index) | 2 | fix-access | every site lookup rebuilds the siteFingerprint String (String.join of shallowLayoutKey per param); key by the… | AbiCloning.elm:281 siteFingerprint; built :532 insertInstance; read :2181, :2223, :2315 per call site; Dict.values at :2361 only concatenated and scanned (order of group… |
| Compiler.MonoOpt.AbiCloning | StampCtx.kindIds | int-sparse-key,small,read-write,unordered | est. hundreds-few thousand (stamped members; subset of ~71k member ids) | per run | 2 | Kv | get-or-insert per stamped site on member ids; ids are numbered by nextKind so no order consumer; Dict Int -> … | AbiCloning.elm:2407-2413 kindIdFor; never iterated |
| Compiler.MonoOpt.AbiCloning | StampCtx.origins | int-sparse-key,large,build-read,unordered | est. ~10^4 (non-lambda members of ~71k interned); unmeasured | whole mono-opt (graph lssMemberOrigins) | 2 | Kv-by-id | read per post-settle site keyed by member id; Dict Int -> Int-keyed Kv ~2x (C.2) | built Solver/Monomorphize.elm:4445 buildMemberOrigins; read AbiCloning.elm:2487; also folded by LssFacts.buildMemberTable (order-insensitive inserts) |
| Compiler.MonoOpt.AbiCloning | StampCtx.specNodes | int-dense-key,large,build-read,unordered | 49,938 (graph nodes by SpecId) | per run | 2 | keep | already an Array indexed by dense SpecId (the right structure) | AbiCloning.elm:812 = record.nodes; read :2622 Array.get specId |
| Compiler.MonoOpt.AbiCloning | FpCtx.lamMap | int-sparse-key,small,read-write,unordered | a few lambdas per closure body | per fingerprint computation (transient) | 2 | keep | per-closure scratch renumbering, median a handful of entries; small-map gain ~1.2x (B.2 #15) | AbiCloning.elm:2849 init, :2907 insert, :2916 get |
| Compiler.MonoOpt.AbiCloning | FpCtx.nameMap | string-key,small,read-write,unordered | local names of one closure body, ~5-30 | per fingerprint computation (transient) | 2 | keep | per-closure scratch; small map ~1.2x, not worth it | AbiCloning.elm:2858-2864 |
| Compiler.MonoOpt.AbiCloning | StampCtx.specsByGlobal | string-key,large,build-read,unordered | ~10^4 globals over 49,938 specs (A.1 #11 shape) | per run (AbiCloning pass) | 1 | Kv | census #11 pattern: toComparableGlobal String built per build step and per lookup; key a Kv by Mono.Global, ~… | AbiCloning.elm:760-775 built from registry.reverseMapping; read :2559 papResolve, :2700 post-settle; list order (descending SpecId) is in the value, not the key |
| Compiler.MonoOpt.AbiCloning | AbiCloningStats.instQual | string-key,large,read-write,ordered-keys | census only: byHost up to ~10^4-10^5 host/outcome keys, absentL up to 1.2M rows per docs;… | per run | 0 | keep | census only (bumpHost/bumpNiGuard/shape bumps check ctx.census; absentL is indexSummary only on census); repo… | AbiCloning.elm:733-745, 1948, 1967; Generate.elm:1896ff Dict.toList /> sortBy count /> take N for output; flatStamped Int always counted |
| Compiler.MonoOpt.AbiCloning | StampCtx.memberKinds | int-sparse-key,large,build-read,unordered | 71,043 when LSS report on, else empty | per run | 0 | keep | report only (empty unless lss.report) | Solver/Monomorphize.elm:4446-4450 (only if report); AbiCloning.elm:1754, :2033, :2048 census keys |
| Compiler.MonoOpt.AbiCloning | StampCtx.srcIndex | int-sparse-key,large,build-read,unordered | empty off census; ~closures with source lambda on census | per run | 0 | keep | census only | AbiCloning.elm:814-818 (collectSrcIndex only if census); read :1789 |
| Compiler.MonoOpt.Borrow | BorrowStats.escClassHisto | string-key,small,read-write,ordered-keys | ~10-20 allocation-site classes | per run (Borrow stats) | 1 | keep | small, merged once per node; Borrow off by default (borrow.enabled = False) | Borrow.elm:958-972 Dict.foldl/update merge per node; renderEscClasses :1148 Dict.toList /> sortBy count (ties by key order) |
| Compiler.MonoOpt.Borrow | BorrowStats.kernelDefaultedNames | structure-key,small,read-write,ordered-keys | ~tens of kernel (home,name) pairs | per run (Borrow stats) | 1 | keep | small report table; Borrow off by default | Borrow.elm:973-977 merge per node; renderKernelAudit :1162 Dict.toList /> sortBy count |
| Compiler.MonoOpt.Borrow | SigTable.(type alias) | int-dense-key,large,read-write,unordered | 49,938 slots by SpecId | per Borrow run | 1 | keep | dense Array by SpecId, already right | Borrow.elm:327, :359 sigLookup, :586 setSig |
| Compiler.MonoOpt.Borrow.Constrain | Constraints.scopes | int-dense-key,small,read-write,unordered | one per resource variable of one function, ~5-100 | per function (Borrow constraint generat… | 1 | keep | per function, small; Borrow off by default; Dict.keys order feeds a count only (filter then length), Solve re… | Constrain.elm:390 insert; Solve.elm:389 get; Borrow.elm:833 Dict.keys -> List.filter -> List.length (order-insensitive) |
| Compiler.MonoOpt.Borrow.Constrain | Gen.kernelDefaultedNames | structure-key,small,read-write,unordered | ~tens | per node (Borrow Gen state) | 1 | keep | same as Borrow BorrowStats.kernelDefaultedNames row (per-node half, merged into it); small | Constrain.elm:1047-1050 Dict.update per heap-arg kernel call; merged Borrow.elm:973 |
| Compiler.MonoOpt.Borrow.Constrain | Env.vars | string-key,small,read-write,unordered | per-scope local names, ~5-50 | per scope | 1 | keep | scope map; ~1.2x at best (B.2 scopes), Borrow off by default | Constrain.elm:547 insert, :706, :863, :1598 get |
| Compiler.MonoOpt.Borrow.Dsu | Dsu.parent | int-dense-key,small,read-write,unordered | resources of one function | per function | 1 | keep | dense union-find Array, already right (B.2: Array 1.4-4x ahead) | Borrow/Dsu.elm |
| Compiler.MonoOpt.Borrow.Dsu | Dsu.rank | int-dense-key,small,read-write,unordered | resources of one function | per function | 1 | keep | same as Dsu.parent | Borrow/Dsu.elm |
| Compiler.MonoOpt.Borrow.Lifetime | Life.InAlts | int-dense-key,small,read-write,ordered-keys | arms of one case/if (2-10) | per lifetime value | 1 | keep | tiny per-node arm map; Dict.merge in joinLife relies on sorted merge | Lifetime.elm:144 singleton, :199-208 Dict.merge join, :264 meet |
| Compiler.MonoOpt.Borrow.LssFacts | Facts.members | int-sparse-key,large,build-read,unordered | est. ~10^4-7x10^4 (lambda + origin members, of 71,043 interned) | per Borrow / MapTemplate run | 1 | Kv-by-id | read per lambda-set call site in Borrow constraint generation; Dict Int -> Int Kv ~2x; pass off by default (b… | LssFacts.elm:200 buildMemberTable; Borrow.elm:234; MapTemplate.elm:397; read LssFacts.elm:354 query |
| Compiler.MonoOpt.Borrow.LssFacts | Facts.lambdaSigsByMember | int-sparse-key,large,build-read,unordered | est. thousands (members with instance sigs) | per Borrow run | 1 | Kv-by-id | per lambda-set call site; ~2x per lookup; Borrow off by default | Borrow.elm:235, :270 buildLambdaSigs; read LssFacts.elm:359 |
| Compiler.MonoOpt.Borrow.LssFacts | Facts.globalIndex | string-key,large,build-read,unordered | ~10^4 globals over 49,938 specs | per Borrow run | 1 | Kv | census #11 pattern (toComparableGlobal per build and lookup); Kv on Mono.Global ~2.2x; duplicate of AbiClonin… | Borrow.elm:368 buildGlobalIndex; LssFacts.elm:409 matchGlobal (list filtered by eqLayout) |
| Compiler.MonoOpt.Borrow.Sig | SigTy.modes | int-dense-key,small,build-read,unordered | one per ResPos of a signature type, ~1-10 | per signature | 1 | keep | dense Array by position, already right | Borrow/Sig.elm:56 |
| Compiler.MonoOpt.Borrow.Sig | BorrowSig.resultLts | int-dense-key,small,build-read,unordered | a few result positions, each a Set of parameter indices (1-5) | per signature | 1 | keep | tiny association list of small Int sets | LssFacts.elm:459-574 built/appended; Constrain.elm:1104 read |
| Compiler.MonoOpt.Borrow.Solve | Solved.storageOwned | int-dense-key,small,build-read,unordered | one per resource of a function | per function | 1 | keep | dense Array by resource id, already right | Borrow/Solve.elm |
| Compiler.MonoOpt.Borrow.Solve | Solved.access | int-dense-key,small,build-read,unordered | one per resource | per function | 1 | keep | dense Array, right | Borrow/Solve.elm |
| Compiler.MonoOpt.Borrow.Solve | Solved.ltA | int-dense-key,small,build-read,unordered | one per resource | per function | 1 | keep | dense Array, right | Borrow/Solve.elm |
| Compiler.MonoOpt.Borrow.Solve | Solved.ltP | int-dense-key,small,build-read,unordered | one per resource | per function | 1 | keep | dense Array, right | Borrow/Solve.elm |
| Compiler.MonoOpt.Borrow.Solve | Solved.alpha | int-dense-key,small,read-write,unordered | one Set Int (parameter positions, 1-5) per resource | per function | 1 | keep | dense Array of tiny sets | Borrow/Solve.elm:83, :123, :287 |
| Compiler.MonoOpt.CafCensus | Walk.free | string-key,small,read-write,unordered | free local names of one subexpression, 0-20 | per subexpression | 0 | keep | CafCensus is a census-only walk (cafMemo.census = False by default) | CafCensus.elm:105 Set.union per sibling, :314/:344/:359 diff/remove |
| Compiler.MonoOpt.CafHoist | Info.free | string-key,small,read-write,unordered | free local names of one subexpression, 0-20 | per subexpression | 1 | keep | needs union/diff (no Kv equivalent), tiny sets; hoist off by default (cafMemo.hoist.enabled = False); hot 3 w… | CafHoist.elm:177 Set.union, :385 Set.isEmpty decides candidacy, :485-626 diff/insert/remove |
| Compiler.MonoOpt.CafHoist | Ctx.dedupe | structure-key,small,read-write,unordered | outer: ~10 kindTagOf tags; inner SpecMap per type; total <= maxHoists 8192 minted | per run (CafHoist) | 1 | keep | outer tag key is tiny; real key is (tag, type, region-zeroed body) with List.filter (==) over a bucket; hoist… | CafHoist.elm:677 get, :728-743 insert; never iterated |
| Compiler.MonoOpt.CafHoist | Ctx.debugFree | int-dense-key,large,build-read,unordered | 49,938-bit BitSet | per run | 1 | keep | already a BitSet on dense SpecIds | CafHoist.elm:238 from CsePurity, :456 BitSet.member |
| Compiler.MonoOpt.Cse | Group.occPaths | string-key,small,build-read,unordered | occurrences of one CSE group, 2-10 path keys | per group | 1 | keep | tiny; CSE off by default (cse.enabled = False) | Cse.elm:473 built from pathKey; :381 folded into byOcc Dict (order-insensitive inserts of the same group); :520-523 Set.toList for overlap test (any-check, order-insensi… |
| Compiler.MonoOpt.Cse | Aliases.(type alias) | string-key,small,read-write,unordered | let-aliases in scope in one function, 0-10 | per scope | 1 | fix-access | unbind is a Dict.filter over the whole map for every let binder (O(n) per binder, the plan sec. 2.2 rebuild p… | Cse.elm:617-620 unbind (Dict.filter), :626-646 bodyAliases, :895 get |
| Compiler.MonoOpt.CseCensus | Counts.perHead | string-key,small,read-write,ordered-keys | kernel heads, ~tens-hundreds | per run (census) | 0 | keep | census only | CseCensus.elm:173; :297 top 20 sorted by count |
| Compiler.MonoOpt.CseCensus | Counts.perSpec | string-key,large,read-write,ordered-keys | specs with near-redundancy, up to ~10^4 | per run (census) | 0 | keep | census only | CseCensus.elm:174 top-N report |
| Compiler.MonoOpt.CseCensus | Counts.deadHeads | string-key,small,read-write,ordered-keys | kernel callees, ~tens | per run (census) | 0 | keep | census only | CseCensus.elm:175 |
| Compiler.MonoOpt.CsePurity | Oracle.safeSpecs | int-dense-key,large,build-read,unordered | 49,938-bit | per run | 1 | keep | already BitSet on dense SpecIds | CsePurity.elm:72, :171 settle; read CafHoist :456, MapTemplate :718 |
| Compiler.MonoOpt.CsePurity | Oracle.mergeableSpecs | int-dense-key,large,build-read,unordered | 49,938-bit | per run | 1 | keep | already BitSet | CsePurity.elm:73; read :281 |
| Compiler.MonoOpt.EraseWrappers | EraseMemo.(type alias) | structure-key,large,read-write,unordered,hash-consed | est. ~10^4 distinct composite types in the graph (unmeasured) | per run (EraseWrappers rewrite) | 3 | Kv | run-wide memo hit for every composite type in every rewritten node; Data.HashMap -> Kv ~1.5-2x (B.2 memos 157… | EraseWrappers.elm:339 alias; :370-382 HashMap.get/insert with specHashOf and ==; threaded through the node fold :1057-1108; never iterated |
| Compiler.MonoOpt.EraseWrappers | Erasable.types | structure-key,small,build-read,ordered-insert,hash-consed | erased wrapper instantiations, est. tens-hundreds | per run (EraseWrappers + codegen erasab… | 2 | keep | small LayoutMap read per custom-type node during erasure (memoized by EraseMemo); layout equality != == so Kv… | EraseWrappers.elm:136 insert, :155 get, :167 member, :191 erasableFilter (layoutMapFoldl, insertion order); Context.elm:564 erasableOf rebuilds it |
| Compiler.MonoOpt.EraseWrappers | Plan.ctorSpecs | int-sparse-key,small,build-read,unordered | erased constructor specs, tens-hundreds | per run (EraseWrappers) | 2 | keep | small Dict Int read per node and per call in rewritten nodes; Kv-by-id would gain ~1.2-2x on a small table; v… | EraseWrappers.elm:952-967 built; :1064 get per node; :1402 Dict.member per call; :1142 Dict.values -> Set.fromList |
| Compiler.MonoOpt.EraseWrappers | Plan.ctorShapes | structure-key,large,build-read,unordered | est. ~10^3 custom-type instantiations (unmeasured) | whole back end (graph ctorShapes) | 2 | Kv-by-id | read per constructor/case in codegen (Backend.elm:459, CtorCensus, Lambdas.elm:389); Data.HashMap with layout… | EraseWrappers.elm:969-989 rebuilt by layoutMapFoldl (insertion order not consumed: key already present -> skipped, outputs are lookups); TypeTable.elm:529 folds a per-ty… |
| Compiler.MonoOpt.EraseWrappers | Choice.ctors | structure-key,small,build-read,unordered | erased type constructors, tens | per run | 1 | keep | small Set (String,String); only Set.size and member checks | EraseWrappers.elm:865 built, :1217 Set.size |
| Compiler.MonoOpt.EraseWrappers | Rewritten.nodes | int-dense-key,large,read-write,unordered | 49,938 | per run | 1 | keep | Array by SpecId, already right | EraseWrappers.elm:1057-1111 Array.push per node |
| Compiler.MonoOpt.EraseWrappers | Rewritten.visited | int-dense-key,large,read-write,unordered | SpecIds of visited/replaced nodes, est. 10^3-10^4 | per run (EraseWrappers) | 1 | BitSet | dense SpecIds, membership only (Set.insert/Set.member per node); BitSet, small absolute gain | EraseWrappers.elm:1084-1098 Set.insert; :1164 Set.member per node building callEdges |
| Compiler.MonoOpt.GlobalOptimize | CallEnv.varCallModel | string-key,small,read-write,unordered | per-function local names, ~2-30 | per function (scope) | 2 | keep | scope map, ~1.2x at best (B.2 scopes) | GlobalOptimize.elm:871 insert, :990 get |
| Compiler.MonoOpt.GlobalOptimize | CallEnv.varSourceArity | string-key,small,read-write,unordered | per-function locals, ~2-30 | per function (scope) | 2 | keep | scope map | GlobalOptimize.elm:769, :883, :923, :1151, :1157 insert; :1084 get |
| Compiler.MonoOpt.GlobalOptimize | CallEnv.varBodyStageArities | string-key,small,read-write,unordered | per-function locals | per function (scope) | 2 | keep | scope map | GlobalOptimize.elm:897 insert, :1562 get |
| Compiler.MonoOpt.GlobalOptimize | CallEnv.dynamicParams | string-key,small,read-write,unordered | function-typed params of the enclosing function, 0-5 | per function | 2 | keep | tiny set | GlobalOptimize.elm:666-679 built; :1355 member |
| Compiler.MonoOpt.GlobalOptimize | CallEnv.varPolymorphicReturn | string-key,small,read-write,unordered | locals bound to polymorphic-return calls, 0-10 | per function | 2 | keep | tiny set | GlobalOptimize.elm:907 insert; :1392, :1404 member |
| Compiler.MonoOpt.GlobalOptimize | CallEnv.memberArities | int-sparse-key,large,build-read,unordered | est. ~10^4-7x10^4 members (of 71,043 interned) | per run (GlobalOptimize) | 2 | Kv-by-id | read per lambda-set call site by annotateCallStaging (setArity) on member ids; Dict Int -> Int-keyed Kv ~2x (… | MemberArity.elm:53-61 built by Dict.update, :223-230; read :272 per member of each call's set via GlobalOptimize.elm:1606-1609 |
| Compiler.MonoOpt.GlobalOptimize | GlobalOptStats.genCalls | string-key,small,read-write,ordered-keys | generic-call census buckets | per run (census) | 0 | keep | stagingCensus only | GlobalOptimize.elm:227-232; Generate.elm:1836 GenCallCensus.render |
| Compiler.MonoOpt.InlineSimplify | Metrics.inlinedByCallee | string-key,large,read-write,ordered-keys | est. ~10^3-10^4 distinct callees (unmeasured) | per run | 2 | fix-access | always collected, report only: each inline builds a qualified-name String (globalToQualifiedName) and does Di… | InlineSimplify.elm:1937 recordInline; Generate.elm:1438-1456 Dict.toList /> sortBy count /> take 20 (ties in key order), :1559 Dict.size; same as InternalMetrics.inlined… |
| Compiler.MonoOpt.InlineSimplify | Metrics.inlineSourceSites | string-key,large,read-write,ordered-keys | est. ~10^4 callee/region keys | per run | 2 | fix-access | always collected, report only (Dict.size printed): per inline builds calleeKey ++ regionKey String; gate on r… | InlineSimplify.elm:1909 recordInlineAt; Generate.elm:1557 Dict.size only |
| Compiler.MonoOpt.InlineSimplify | RewriteCtx.inlineCandidates | int-dense-key,large,build-read,unordered | est. ~10^4 (small non-recursive specs of 49,938) | per run (post-mono inliner) | 2 | Array-by-id | read on every direct call in every fixpoint round; SpecId is dense run-wide, so an Array (Maybe ...) over nod… | InlineSimplify.elm:2700-2772 built by Array.foldl Dict.insert; read :5160 tryInlineCall |
| Compiler.MonoOpt.InlineSimplify | RewriteCtx.specArities | int-dense-key,large,build-read,unordered | est. ~3-4x10^4 (closure/tail/alias specs of 49,938) | per run | 2 | Array-by-id | read per call site (callee arity); most SpecIds present -> Array by SpecId ~3.7x vs Dict Int (C.2) | InlineSimplify.elm:2775-2813 built; read :4403 |
| Compiler.MonoOpt.InlineSimplify | RewriteCtx.loopifiables | int-sparse-key,small,build-read,unordered | loopifiable specs, est. hundreds | per run | 2 | Kv-by-id | read per direct call (tryLoopify) on SpecId; small sparse subset -> Int-keyed Kv ~2x (C.2 per-module 28 vs 89… | InlineSimplify.elm:2071 built in buildLoopifiables; read :2263 per call; :312 member in residualTaxonomy (report); :2838 Dict.size |
| Compiler.MonoOpt.InlineSimplify | InternalMetrics.inlinedByCallee | string-key,large,read-write,ordered-keys | same as Metrics.inlinedByCallee | per run | 2 | fix-access | same as Metrics.inlinedByCallee row (the internal accumulator that is copied out) | InlineSimplify.elm:1660, :1937 |
| Compiler.MonoOpt.InlineSimplify | InternalMetrics.inlineSourceSites | string-key,large,read-write,ordered-keys | same as Metrics.inlineSourceSites | per run | 2 | fix-access | same as Metrics.inlineSourceSites row | InlineSimplify.elm:1664, :1909 |
| Compiler.MonoOpt.InlineSimplify | CallGraph.edges | int-dense-key,large,build-read,unordered | 49,938 (one per SpecId) | per run | 1 | keep | Array by dense SpecId, already right | InlineSimplify.elm:1297, :1422 |
| Compiler.MonoOpt.InlineSimplify | CallGraph.isRecursive | int-dense-key,small,build-read,unordered | recursive specs only, est. hundreds-few thousand | per run | 1 | BitSet | stores only True for dense SpecIds; membership only, read once per spec at init; BitSet, small gain | InlineSimplify.elm:1399-1419 built from SCCs; read :193, :2709 |
| Compiler.MonoOpt.InlineSimplify | LoopifyInfo.flatParams | int-dense-key,small,build-read,unordered | flattened parameter positions of one spec, 1-5 | per loopifiable spec | 1 | keep | tiny per-spec map | InlineSimplify.elm:2045 built; :2278 get per argument |
| Compiler.MonoOpt.InlineSimplify | InlineNameSet.(type alias) | structure-key,small,build-read,unordered | whitelist/blacklist names, ~10-50 | per run | 1 | keep | tiny; isWhitelisted concatenates author/project per check, once per candidate spec at init | InlineSimplify.elm:1044, :1173-1178, :2733, :2741 |
| Compiler.MonoOpt.InlineSimplify | Metrics.clearedMembers | string-key,small,read-write,ordered-keys | report only; residual closures by site | per run | 0 | keep | filled only with report on (reshapeCensusOn) | InlineSimplify.elm:1797-1820; Generate.elm:1506-1546 Dict.toList and reshapeCensus |
| Compiler.MonoOpt.InlineSimplify | RewriteCtx.whitelist | structure-key,small,build-read,unordered | built-in + config names, ~10-50 | per run | 0 | remove | RewriteCtx.whitelist is written (InlineSimplify.elm:2826) but never read; the init-time effectiveWhitelist lo… | InlineSimplify.elm:1632 field, :2826 only write; grep finds no ctx.whitelist read |
| Compiler.MonoOpt.InlineSimplify | InternalMetrics.clearedMembers | string-key,small,read-write,ordered-keys | report only | per run | 0 | keep | same as Metrics.clearedMembers row | InlineSimplify.elm:1663, :1797-1820 |
| Compiler.MonoOpt.KernelVisible | KvSet.KvSet | structure-key,small,build-read,ordered-keys,hash-consed | kernel-visible ctors and instances, est. tens-hundreds | per run | 1 | keep | small; ctorList (Set.toList) gives sorted pairs; NOTE the type name KvSet collides with the planned Kv's KvSet | KernelVisible.elm:67; :105 ctorList sorted; :124 isVisibleCtor builds toComparableCanonical String per query; :132 instances LayoutSet member |
| Compiler.MonoOpt.KernelVisible | Mode.Declared | structure-key,small,build-read,unordered | type refs of one kernel declaration, 1-5 | per root | 1 | keep | tiny | KernelVisible.elm:194, :277, :306, :340 |
| Compiler.MonoOpt.KernelVisible | Acc.ctors | structure-key,small,read-write,ordered-keys | same as KvSet.ctors | per compute | 1 | keep | same as KvSet row (accumulator copied into it) | KernelVisible.elm:349 Set.insert; :221 copied into KvSet |
| Compiler.MonoOpt.KernelVisible | Acc.instances | structure-key,small,read-write,unordered,hash-consed | kernel-visible instantiations, tens-hundreds | per compute | 1 | keep | small LayoutSet; same as KvSet.instances | KernelVisible.elm:350, :221 |
| Compiler.MonoOpt.KernelVisible | Acc.seenDeny | structure-key,small,read-write,unordered,hash-consed | visited types, tens-hundreds | per compute | 1 | keep | small visited set | KernelVisible.elm:360-366 |
| Compiler.MonoOpt.KernelVisible | Acc.seenField | structure-key,small,read-write,unordered,hash-consed | visited field types, tens-hundreds | per compute | 1 | keep | small visited set | KernelVisible.elm:439-445 |
| Compiler.MonoOpt.KernelVisible | Env.typeEnv | structure-key,large,build-read,unordered | global type env (all unions/aliases of the program) | whole run | 1 | keep | a structure owned elsewhere (TypeEnv), read here only via Analysis.lookupUnion/ctorShapesOf on a miss | KernelVisible.elm:225, :241, :493 |
| Compiler.MonoOpt.KernelVisible | Env.ctorShapes | structure-key,large,build-read,unordered | same as EraseWrappers Plan.ctorShapes | per compute | 1 | keep | same as Plan.ctorShapes row (the graph table); read here once per visited type | KernelVisible.elm:206, :236 |
| Compiler.MonoOpt.KnownCtorCase | Env.ctors | int-sparse-key,large,build-read,unordered | ctor/enum specs, est. ~10^3-10^4 of 49,938 | per run (KnownCtorCase) | 2 | Kv-by-id | read per case site whose scrutinee is a constructor call; SpecId subset -> Int-keyed Kv ~2x, or Array-by-id o… | KnownCtorCase.elm:98-112 built by Array.foldl; :216, :228 get |
| Compiler.MonoOpt.MapTemplate | Templates.bySpec | int-sparse-key,small,build-read,unordered | licensed List.map specs, est. tens-hundreds | whole codegen | 1 | keep | small; MapTemplate off by default (list.mapTemplate = False); one lookup per generated function when on | MapTemplate.elm:688 insert; :263 lookup from GenerateMlir/Functions.elm:569 |
| Compiler.MonoOpt.MapTemplate | Env.info | int-sparse-key,large,build-read,unordered | same as LssFacts Facts.members | per MapTemplate run | 1 | Kv-by-id | same table as Borrow.LssFacts Facts.members, rebuilt (derivable: build once and share); MapTemplate off by de… | MapTemplate.elm:397 LssFacts.buildMemberTable; :648, :714 get |
| Compiler.MonoOpt.MapTemplate | Env.verdicts | int-sparse-key,large,read-write,unordered | one per member, est. ~10^4-7x10^4 | per MapTemplate run | 1 | Kv-by-id | fixpoint step: Dict.foldl over entries with Dict.get/insert per edge; Int-keyed Kv ~2x; MapTemplate off by de… | MapTemplate.elm:1260 buildVerdictTable; :1362 get per edge; :1389-1408 step (monotone poisoning, result order-independent) |
| Compiler.MonoOpt.MapTemplate | Edges.callee | int-sparse-key,small,build-read,unordered | members in callee position of one member body, 0-10 | per member | 1 | keep | tiny set, unioned | MapTemplate.elm:945-970 |
| Compiler.MonoOpt.MapTemplate | Edges.arg | int-sparse-key,small,build-read,unordered | members in argument position, 0-10 | per member | 1 | keep | tiny set | MapTemplate.elm:945-970 |
| Compiler.MonoOpt.MemberArity | MemberArity.Known | int-dense-key,small,build-read,unordered | arities of one member, 1-2 | per member | 2 | keep | tiny Set Int (1-2 elements) | MemberArity.elm:39, :58, :184, :290 Set.union; :306 Set.toList |
| Compiler.MonoOpt.NullableMaybe | Choice.nullable | structure-key,small,build-read,unordered,hash-consed | chosen nullable instantiations, est. tens-hundreds | whole codegen (repr.nullable) | 2 | keep | small LayoutMap read per type query in codegen (Context.elm:658, :671); Kv needs plan sec. 5.1 layout ids; St… | NullableMaybe.elm:356-366; Context.elm:551-671 |
| Compiler.MonoOpt.TaggedUnions | TagChoice.(type alias) | structure-key,large,build-read,unordered,hash-consed | one per custom-type instantiation, est. ~10^3 | per run (TaggedUnions choice) | 1 | keep | built once and folded into taggedForms; folds rebuild maps or feed Set.fromList (Steps.elm:571), no order con… | TaggedUnions.elm:56, :73-140 choose, :263 censusLabels, :303 taggedForms |
| Compiler.Monomorphize.Prune | Closer.ctorShapes | structure-key,large,build-read,unordered,hash-consed | the field is a function; the LayoutMap it returns (graph.ctorShapes) has one entry per di… | whole run (rebuilt once per prune) | 1 | keep | none for the field: it is a function called once per prune; the map it builds is graph.ctorShapes (IR/Mono, o… | Prune.elm:114,286-288 (mono prune: Analysis.computeCtorShapesForGraph, Analysis.elm:577 layoutMapFoldl -> layoutMapInsert); pruneAfterInline passes identity (Prune.elm:1… |
| Compiler.Monomorphize.RepresentationMeets | Env.(type alias) | string-key,small,read-write,unordered | locals in scope of one function, est. 5-30 | per function (scoped) | 2 | keep | none: scope map (~1.2x); inserted per binding, not rebuilt | RepresentationMeets.elm:128; exprMeets get per MonoVarLocal (360), inserts per param/let (411-435), pathRootMeet/dtRootMeet (520,541); collect runs once per compile on t… |
| Compiler.Monomorphize.RepresentationMeets | Components.ids | structure-key,small,build-read,unordered,hash-consed | n/a in production; tests build a handful | transient | 0 | remove | none: Components/components/componentOf are called only from tests/Compiler/Monomorphize/RepresentationMeetsT… | RepresentationMeets.elm:596-674; no src caller of components/componentOf (grep); also mints ids by an O(n) Dict.size per new type (line 617), the §2.1 defect pattern |
| Compiler.Monomorphize.RepresentationMeets | Components.rep | int-dense-key,small,build-read,unordered | n/a in production (test-only) | transient | 0 | remove | none: same as Components.ids (test-only) | RepresentationMeets.elm:656-674 built by Dict.foldl over adjacency; read only in componentOf (line 682), which only tests call |
| Compiler.Monomorphize.RepresentationMeets | Components.members | int-dense-key,small,build-read,unordered | n/a in production (test-only) | transient | 0 | remove | none: same as Components.ids (test-only) | RepresentationMeets.elm:668,684; test-only |
| Compiler.Monomorphize.ResolveAccessorValues | ValueInfo.VI_Record | string-key,small,build-read,unordered | one entry per field of a record literal known to hold accessors, typically 1-10 | per expression | 2 | keep | none: per-record field map, small-map Kv ~1.2x is noise | built in MonoRecordCreate (ResolveAccessorValues.elm:365-377), read in MonoRecordAccess (386), joined by Dict.foldl intersect (217-241; result order irrelevant); rewrite… |
| Compiler.Monomorphize.ResolveAccessorValues | Env.locals | string-key,small,read-write,unordered | locals with known accessor info in scope, typically 0-10 | per function (per spec body, scoped) | 2 | keep | none: scope map, ~1.2x not worth it | created empty per node (ResolveAccessorValues.elm:94), insert per let def (438), get per MonoVarLocal (332); runs over every spec body in the default solver engine |
| Compiler.Monomorphize.Solver.Engine | LssMemberTable.provisionalStandalone | int-sparse-key,large,read-write,unordered | est. ~10^3-10^4 (provisional g//c/ ids; a subset of member ids) | whole run | 3 | Kv-by-id | Dict Int -> Int Kv: ~2x on a membership test done per member of every set read back | groundSetMembers does List.any Dict.member over every set's members on every zonk read-back (Engine.elm:2408), then get per member (2437); inserted in standaloneMemberId… |
| Compiler.Monomorphize.Solver.Engine | Env.superStatic | int-sparse-key,small,build-read,unordered | <= ~1,085 (the type checker's constrained MVarIds; superTable ends at 1,085, census #14) | whole run | 3 | Kv-by-id | Dict Int (~10 levels) -> Int Kv on the MVarId: ~1.5-2x on a lookup done per fresh type variable loaded | read in loadVarC on every memo miss, i.e. per new type variable per item (Store.elm:559); initialised from mvarState.superVars (Monomorphize.elm:3524), never written; sa… |
| Compiler.Monomorphize.Solver.Engine | S.specParent | int-dense-key,large,read-write,unordered | ~49,938 (one per created spec with a creating spec) | whole run | 3 | Array-by-id | Dict Int (~16 levels) -> Array by SpecId: ~3-4x per hop on an ancestor walk run for every created spec | inserted per created spec (Engine.elm:1601); polymorphicRecursionFailure walks sameGlobalAncestors up to 100000 hops per created spec, one CoreDict.get per hop (1680) pl… |
| Compiler.Monomorphize.Solver.Engine | S.memo | int-sparse-key,small,read-write,unordered | per item median 2, p99 5 (census A.1 #15) | per work item | 3 | keep | small map: at most 1.18x (B.2 #15) | MVarId key -> Point; get/insert in loadVarC/recordVarC (Store.elm:552, 578); reset per item |
| Compiler.Monomorphize.Solver.Engine | S.revMemo | int-dense-key,small,read-write,unordered | one slot per Point of the item store (per item median 67, p90 399; census A.1 #4) | per work item | 3 | keep | none (already an Array indexed by Point key) | append-only by Point key (Store.elm:584 revMemoAppend, which pads via Array.append + Array.repeat on every new var); folded in full per item by harvestSuperTableExcept (… |
| Compiler.Monomorphize.Solver.Engine | S.varEnv | string-key,small,read-write,unordered | per scope, est. ~5-30 local names | per work item (scoped) | 3 | keep | scope map: at most 1.2x (B.2 scopes) | local name -> MonoType; insertVar/lookup per local variable reference in Translate; restored by Engine.scoped |
| Compiler.Monomorphize.Solver.Engine | ItemAux.arrowMemo | int-sparse-key,small,read-write,unordered | per item, est. tens of arrows | per work item | 3 | keep | small per-item map, ~1.2x | arrow id+1 -> set slot; get/insert per stamped arrow loaded (Store.elm:368, 383); reset per item (Engine.elm:2041); keys are run-wide arrow ids |
| Compiler.Monomorphize.Solver.Engine | LssSignature.arrows | int-dense-key,small,build-read,unordered | one ArrowFact per annotation arrow ordinal, ~1-20 per signature | per definition (memoized whole run in l… | 2 | keep | none (already an Array indexed by ordinal) | Array indexed by signature arrow ordinal (Array used as dense index, not a map); built in LssInfer.elm ~1090 per signature, read by ordinal at call sites; right structure |
| Compiler.Monomorphize.Solver.Engine | LssMemberTable.byKey | string-key,large,read-write,unordered | 71,043 (census A.1 #9) | whole run | 2 | Kv | Dict String -> Kv String: mock 618 -> ~290 ns/op (2.15x); 0.17 % of samples | get-or-create in internMemberKey (Engine.elm:2273), insert at 554; also probed at 843; iterated only to invert into Dict mid->key (Monomorphize.elm:1162, 1784, 3456, 444… |
| Compiler.Monomorphize.Solver.Engine | LssMemberTable.sources | int-dense-key,large,read-write,unordered | est. tens of thousands (every non-lambda member: g/, c/, k/, p/, ground g/ and folded roo… | whole run | 2 | Kv-by-id | Dict Int -> Int-keyed Kv on the dense member id, ~2x (C.2: 176 -> 85 ns); Array-by-id if most ids prove to ha… | member ids come from the run-wide nextMemberId counter; written at Engine.elm:561, 569, 2327; read per set member by standaloneMemberGlobal/Kernel and memberClassOf (Eng… |
| Compiler.Monomorphize.Solver.Engine | LssMemberTable.lambdaQualified | int-dense-key,large,read-write,unordered | est. ~10^4 (one per qualified lambda member id) | whole run | 2 | Kv-by-id | Dict Int -> Int Kv on member id, ~2x per op | get+member+insert on every lambda mint (Engine.elm:1200, 1256-1260); read for every member of every demand type in demandQualifiedFor (Monomorphize.elm:3919) per item; D… |
| Compiler.Monomorphize.Solver.Engine | LssMemberTable.specWidenedKeys | int-dense-key,large,read-mostly,unordered | ~49,938 (one per created spec, keyed by SpecId) | whole run | 2 | Array-by-id | Dict Int -> Array by SpecId: C.2 176 -> 47 ns run-wide (~3x) on every lambda mint's key build | recordSpecWidenedKey once per created spec (Engine.elm:1273), SpecIds are dense registry ids; read in layoutQualKey per mintKeyFor (1157) and noteMemoHit |
| Compiler.Monomorphize.Solver.Engine | LssMemberTable.rootLamOf | int-sparse-key,large,read-mostly,unordered | est. ~10^4 (one per definition whose body is a lambda, keyed by srcLambdaKey) | whole run | 2 | Kv-by-id | Dict Int -> Int Kv on the source-lambda id, ~2x | inserted per definition translated (Translate.elm:1433); read per lambda mint (Engine.elm:696 instanceQualTagFor, 881 mintKeyFor) and LssInfer.elm:235; sparse subset of … |
| Compiler.Monomorphize.Solver.Engine | LssMemberTable.firstMint | structure-key,large,read-write,unordered | est. ~10^4-10^5 ((specId, lambda key) pairs; one per lambda instance per spec) | whole run | 2 | Kv | Dict (Int,Int) -> Kv on the Int pair: tuple compare replaced by one hash + ==, ~2x | get on every lambda mint (Engine.elm:825), insert in recordFirstMint (920); never iterated |
| Compiler.Monomorphize.Solver.Engine | LssMemberTable.familyOf | int-sparse-key,large,read-write,unordered | est. ~10^4 (one per l/ member id) | whole run | 2 | Kv-by-id | Dict Int -> Int Kv on member id, ~2x | insert per first mint (Engine.elm:930, 939); get per captured member in memberTokens when rendering every capture signature (1113); iterated only to count families in ca… |
| Compiler.Monomorphize.Solver.Engine | LssMemberTable.families | string-key,large,read-write,unordered | ~10^4 (census A.1 #5) | whole run | 2 | fix-access | 0.83 % of samples, all from the O(n) CoreDict.size minting each family id (plan §2.1); keep a counter, then K… | Engine.elm:935 fam = CoreDict.size table1.families walks the whole tree on every new family; get at 928, insert at 938; never iterated (ids in order of first use come fr… |
| Compiler.Monomorphize.Solver.Engine | MonoMemo.schemeMono | string-key,large,read-write,unordered | ~4k (census A.1 #11) | whole run | 2 | Kv | Dict String -> Kv: mock 460 -> ~213 ns (2.16x); also stop building toComparableGlobal per lookup once §5.2 la… | get (Engine.elm:3121) / insert (3133) keyed by the global's comparable String rebuilt per call; never iterated |
| Compiler.Monomorphize.Solver.Engine | MonoMemo.callMemo | structure-key,large,read-mostly,unordered,hash-consed | 2,730 (census A.1 #14) | whole run | 2 | Kv | Data.HashMap SpecKey -> Kv after §5.1: mock 157 -> ~80-103 ns (1.5-2x); or Array/Int Kv by type id | specKeyMapGet (Engine.elm:3141) / insert (3153), mostly hits; key = global + hash-consed MonoType; never iterated |
| Compiler.Monomorphize.Solver.Engine | MonoMemo.aliasMemo | structure-key,large,read-mostly,unordered | 1,044 (census A.1 #14) | whole run | 2 | Kv | Data.HashMap AliasKey -> Kv: ~1.5-2x (mock 157 -> ~80-103) | AliasKey carries a cached hash (Engine.elm:497); read on every alias load (Store.elm:441, 3314) and in groundNoArrowWith per call arg (Store.elm:3548, Translate.elm:216,… |
| Compiler.Monomorphize.Solver.Engine | Env.toptNodes | structure-key,large,build-read,unordered | 13,980 (census A.1 #10) | whole run | 2 | Kv | Data.HashMap TOpt.Global -> Kv: mock 185 -> ~76-93 ns (2-2.4x); better still after §5.2 global ids | built once from the global graph (Monomorphize.elm initState), read per global reference (resolveGlobalNode Monomorphize.elm:4089, LssInfer); HashMap.foldl only into a D… |
| Compiler.Monomorphize.Solver.Engine | Env.annotations | string-key,large,build-read,unordered | est. ~10^4 (one per annotated global; toptNodes has 13,980) | whole run | 2 | Kv | Data.Map String Global -> Kv TOpt.Global: ~2x per get and no toComparableGlobal String built per lookup | DMap.get TOpt.toComparableGlobal per global call (Translate.elm:7341 lookupAnnotation from translateCall 1548, ctor 2022) and per signature-source lookup (LssInfer.elm:2… |
| Compiler.Monomorphize.Solver.Engine | Env.lambdaFreeLocals | int-dense-key,large,build-read,unordered | est. ~10^4 (one per source lambda) | whole run | 2 | Array-by-id | Dict Int -> Array by source-lambda id: ~3x (C.2 176 -> 47) per lambda mint; modest in total | built once by FreeLocals.lambdaTable (Monomorphize.elm:3537) only with LSS on; read per first mint in captureSigFor (Engine.elm:1011); keys are srcLambdaKey ids from a d… |
| Compiler.Monomorphize.Solver.Engine | S.nodes | int-dense-key,large,read-write,unordered | 49,938 (one slot per SpecId) | whole run | 2 | keep | none (already Array-by-id on SpecId) | Array (Maybe MonoNode) indexed by SpecId; right structure |
| Compiler.Monomorphize.Solver.Engine | S.scheduled | int-dense-key,large,read-write,unordered | 49,938 bits | whole run | 2 | keep | none (already a BitSet on dense SpecIds) | membership per enqueue; BitSet is the right structure |
| Compiler.Monomorphize.Solver.Engine | S.dirtySpecs | int-dense-key,small,read-write,unordered | few per round (with dirtyList for enumeration) | whole run | 2 | keep | none (BitSet) | paired with dirtyList because BitSet cannot be enumerated (Engine.elm:1906) |
| Compiler.Monomorphize.Solver.Engine | S.specCountByGlobal | string-key,large,read-write,unordered | ~10k (census A.1 #11) | whole run | 2 | Kv | Dict String -> Kv: mock get-then-update 460 -> ~213 ns (2.16x); String key rebuilt per call until §5.2 | get+insert per enqueueSpecKeyed (Engine.elm:2747, 2790), keyed by Mono.toComparableGlobal built per call; get in specIdsForGlobal (141); ids list order is the tally's ow… |
| Compiler.Monomorphize.Solver.Engine | S.superTable | int-sparse-key,small,read-mostly,unordered | 1,085 (census A.1 #14) | whole run | 2 | Kv-by-id | Dict Int -> Int Kv on MVarId: ~1.5-2x; small table so total gain modest | harvestSuperTableExcept inserts per item (Engine.elm:3098); read in isNumber checks at zonk (Engine.elm:3219, Translate.elm:4997) and passed to zonkToMonoC (Store.elm:22… |
| Compiler.Monomorphize.Solver.Engine | S.lssSignatures | structure-key,large,read-write,unordered | 11,063 (census A.1 #10) | whole run | 2 | Kv | Data.HashMap TOpt.Global -> Kv: ~2x (mock 185 -> ~76-93); better after §5.2 | get/insert in LssInfer.elm:129-153, 415, 428; member at 553; HashMap.foldl only in the report (count at Monomorphize.elm:1410, search-by-name at 2997), so insertion orde… |
| Compiler.Monomorphize.Solver.Engine | S.lssInProgress | structure-key,small,read-write,unordered | ~1-10 (the recursion group being inferred) | whole run (transiently populated) | 2 | keep | tiny set; at most 1.2x | insert/remove around each group (LssInfer.elm:404, 416); member per signature miss (137, 1611); a KvSet would follow toptNodes/lssSignatures for uniformity only |
| Compiler.Monomorphize.Solver.Engine | S.nodeResolution | string-key,large,read-write,unordered | ~10k (census A.1 #11) | whole run | 2 | Kv | Dict String -> Kv: ~2.2x (mock 460 -> ~213); String key built per lookup until §5.2 | resolveGlobalNode builds toComparableGlobal per call and gets/inserts (Monomorphize.elm:4081-4104), once per work item; never iterated |
| Compiler.Monomorphize.Solver.Engine | S.derivedDestructors | string-key,small,read-write,unordered | per item, a few destructured names | per work item | 2 | keep | small, ~1.2x at best | name bound by a destructor -> its type; Translate/Monomorphize only |
| Compiler.Monomorphize.Solver.Engine | S.localCanTypes | string-key,small,read-write,unordered | per item, a few let-bound names | per work item | 2 | keep | small, ~1.2x at best | let-bound name -> rhs Can.Type; Translate only |
| Compiler.Monomorphize.Solver.Engine | ItemAux.demandQualified | int-sparse-key,small,build-read,unordered | per item, est. 0-20 lambda keys in the demand | per work item | 2 | keep | small per-item map | built once per item by demandQualifiedFor (Monomorphize.elm:3913); read per lambda mint (Engine.elm:827, 841) |
| Compiler.Monomorphize.Solver.Engine | ItemAux.groundLoads | structure-key,small,read-write,unordered | per item median 0, p99 38 (census A.1 #15) | per work item | 2 | keep | small: at most 1.18x | AliasKey -> FlatType; Store.elm:434, 468 |
| Compiler.Monomorphize.Solver.Engine | NodeResolution.annIds | int-sparse-key,small,build-read,unordered | per global, annotation variable ids, est. 0-10 | whole run (memoized per global) | 2 | keep | small set | nodeAnnotationIds (Monomorphize.elm:4094); EverySet.member per revMemo entry in harvestSuperTableExcept (Engine.elm:3086) |
| Compiler.Monomorphize.Solver.Engine | NumberMultiEntry.instances | structure-key,small,read-write,ordered-insert,hash-consed | per let-bound multi-use definition, 1-5 instances | per scope (let) | 2 | keep | small; but its use of insertion order must survive any Data.HashMap retirement (§4.2) | Mono.SpecMap = Data.HashMap MonoType keyed by interned types (Engine.elm:3003, 3022); Mono.specMapValues (insertion order) feeds translateTailDefInstances' ordinal and l… |
| Compiler.Monomorphize.Solver.Engine | LssStats.flexCtorSpecs | int-dense-key,small,build-read,unordered | est. hundreds to low thousands (ctor specs whose construction argument carried an unresol… | whole run | 1 | keep | small: one insert per marked construction, one member per registry row in settle; BitSet would win little | written ungated by report (Engine.elm:1440 markFlexCtorSpec), read only by Dict.member in settleVarCtorRows (Monomorphize.elm:493); keys are dense SpecIds so BitSet is t… |
| Compiler.Monomorphize.Solver.Engine | LssStats.kernelMissHist | string-key,small,read-write,ordered-keys | ~10-100 kernels | whole run | 1 | keep | none; but the write is NOT gated by lss.report | recordKernelMiss (Translate.elm:2064) builds home++"."++name and Dict.updates on every unregistered-kernel devirt attempt even with report off; read only in the report v… |
| Compiler.Monomorphize.Solver.Engine | LssMemberTable.muTied | int-sparse-key,small,read-write,unordered | est. tens to hundreds (ids a mu-tie reused) | whole run | 1 | keep | small and cold | recordMuTied member+insert (Engine.elm:1284); exported as MonoGraph.lssBlockedMembers (Monomorphize.elm:4452) and read by member in AbiCloning.elm:721 |
| Compiler.Monomorphize.Solver.Engine | Env.globalTypeEnv | string-key,small,build-read,unordered | ~300 modules (285 checked plus packages) | whole run | 1 | keep | small table keyed by module; lookups per custom-type/destructor refinement only | Data.Map String ModuleName -> ModuleTypeEnv; read by Analysis.lookupUnion (Translate.elm:7164, 7188) and refineRootInstance (838, 5094); shared with Prune/Analysis outsi… |
| Compiler.Monomorphize.Solver.Engine | Env.lamLabels | int-dense-key,large,build-read,unordered | one per source lambda (est. ~10^4), every value "" | whole run | 1 | remove | one Dict insert per source lambda in AssignMVarIds saved; the only reader is Dict.size in the report | every label is the empty string (AssignMVarIds.elm:147, 167); only read as Dict.size sFinal.env.lamLabels (Monomorphize.elm:1392); replace with a counter |
| Compiler.Monomorphize.Solver.Engine | NumberMultiEntry.pendingEnrich | string-key,small,read-write,unordered | per let group, a few instance names | per scope (let) | 1 | keep | small | Dict.union / Dict.insert in flushLocalMultiEnrich (Translate.elm:6046-6071); only with LSS on |
| Compiler.Monomorphize.Solver.Engine | LssStats.sizeHist | int-sparse-key,small,read-write,ordered-keys | ~10-50 distinct set sizes | whole run | 0 | keep | none (lss.report census only) | merged in foldZonkStats (Store.elm:2405) only when lss.enabled && lss.report; printed in ascending size order by Dict.foldr (Monomorphize.elm:1418) |
| Compiler.Monomorphize.Solver.Engine | LssStats.kernelUnsolvedHist | string-key,small,read-write,ordered-keys | ~10-50 kernels | whole run | 0 | keep | none (report only) | written only under lss.report (Translate.elm:4116 -> 2100); printed via List.sortBy count of Dict.toList (Monomorphize.elm:3429): stable sort so ties keep key order (det… |
| Compiler.Monomorphize.Solver.Engine | LssStats.widenedSizeHist | int-sparse-key,small,read-write,ordered-keys | ~1-20 sizes above maxSetSize | whole run | 0 | keep | none (report only) | merged in foldZonkStats (Store.elm:2406) under report; printed in ascending order by Dict.foldr (Monomorphize.elm:1450) |
| Compiler.Monomorphize.Solver.Engine | SigFlowStats.multiSetsByArrow | int-sparse-key,small,read-write,ordered-keys | est. hundreds to thousands of arrow ids (arrows that read back >=2 members) | whole run | 0 | keep | none (report only) | filled from LssZonkAcc.multiSets only under report (Store.elm:2426); printed via Dict.toList in arrow order (Monomorphize.elm:3468 multiSetCensusBlock) |
| Compiler.Monomorphize.Solver.Engine | SigFlowStats.appliedArrows | int-sparse-key,small,read-write,unordered | est. thousands of arrow ids | whole run | 0 | keep | none (report only) | bumpAppliedArrow gated by lss.report (Engine.elm:1492); read only by Dict.member counts in livenessLine (Monomorphize.elm:3273) |
| Compiler.Monomorphize.Solver.Engine | SigFlowStats.argFlowCensus | string-key,small,read-write,ordered-keys | ~50-200 census keys | whole run | 0 | keep | none (report only) | bumpArgFlowCensus gated by lss.report (Engine.elm:1447); printed sorted by key (Monomorphize.elm:3483 List.sortBy Tuple.first, which itself makes the Dict order unnecess… |
| Compiler.Monomorphize.Solver.Engine | SettledStats.hist | int-sparse-key,small,read-write,ordered-keys | ~10-50 set sizes | whole run | 0 | keep | none (report only) | filled by rezonkSettled only under lss.enabled && report (Store.elm:2355); printed per size (Monomorphize.elm:1520) |
| Compiler.Monomorphize.Solver.Engine | SettledStats.varArrows | int-sparse-key,small,read-write,unordered | est. hundreds to thousands of arrow ids | whole run | 0 | keep | none (report only) | rezonkSettled under report (Store.elm:2359); read by Dict.foldl sums and Dict.size (Monomorphize.elm:1699, 3288, 3313); order-independent |
| Compiler.Monomorphize.Solver.Engine | SettledStats.setArrows | int-sparse-key,small,read-write,unordered | est. thousands of arrow ids | whole run | 0 | keep | none (report only) | rezonkSettled under report (Store.elm:2364); read by Dict.member/Dict.size (Monomorphize.elm:1692, 3317) |
| Compiler.Monomorphize.Solver.Engine | ItemAux.arrowOfSlot | int-sparse-key,small,read-write,unordered | per item, tens (empty unless lss.report) | per work item | 0 | keep | none (census only) | written only when censusOn = lss.report (Store.elm:349); read by census code (LssInfer.elm:1737, Store.elm:2710, 2751) |
| Compiler.Monomorphize.Solver.LssInfer | LetEnv.(type alias) | string-key,small,read-write,unordered | per scope, est. 0-20 let-bound names | per scope (signature-inference walk) | 2 | keep | scope map: at most 1.2x | Dict Name Variable threaded through walkExpr/walkCall (LssInfer.elm:1131, 1204, 1562, 2415); lookups per local name use |
| Compiler.Monomorphize.Solver.Store | LoadCtx.memo | int-sparse-key,small,read-write,unordered | per item median 2, p99 5 (census A.1 #15) | per work item | 3 | keep | same as Engine S.memo | same as Engine S.memo: LoadCtx copies it from S (Store.elm:127) and writes it back |
| Compiler.Monomorphize.Solver.Store | LoadCtx.revMemo | int-dense-key,small,read-write,unordered | one slot per Point (per item median 67) | per work item | 3 | keep | same as Engine S.revMemo | same as Engine S.revMemo (Store.elm:584 revMemoAppend) |
| Compiler.Monomorphize.Solver.Store | LoadCtx.arrowMemo | int-sparse-key,small,read-write,unordered | per item, tens | per work item | 3 | keep | same as Engine ItemAux.arrowMemo | same as ItemAux.arrowMemo; isolatedLoadCtx starts it empty (Store.elm:155) |
| Compiler.Monomorphize.Solver.Store | ZonkCtx.varOf | int-sparse-key,small,read-write,unordered | per zonked type, 0-5 set variables | transient (one zonkToMono) | 3 | keep | tiny, starts empty per zonk | varNumberFor get/insert (Store.elm:2678-2684), keyed by slot repr Point key |
| Compiler.Monomorphize.Solver.Store | LoadCtx.groundLoads | structure-key,small,read-write,unordered | per item median 0, p99 38 (census #15) | per work item | 2 | keep | same as Engine ItemAux.groundLoads | same as ItemAux.groundLoads (Store.elm:434, 468) |
| Compiler.Monomorphize.Solver.Store | LoadCtx.aliasMemo | structure-key,large,read-mostly,unordered | 1,044 (census #14) | whole run | 2 | Kv | same as Engine MonoMemo.aliasMemo (~1.5-2x) | same as MonoMemo.aliasMemo; read-only copy in the load context (Store.elm:113, 441) |
| Compiler.Monomorphize.Solver.Store | LoadCtx.arrowOfSlot | int-sparse-key,small,read-write,unordered | tens, empty unless report | per work item | 0 | keep | same as Engine ItemAux.arrowOfSlot (census only) | same as ItemAux.arrowOfSlot; gated by censusOn (Store.elm:349) |
| Compiler.Monomorphize.Solver.Store | QAcc.seedByPoint | int-sparse-key,small,read-write,unordered | per item, slots in the constraint log | transient (one census replay) | 0 | keep | none (qCensus, default off) | qCensusInto runs only when lss.qCensus (Store.elm:1146-1148, Config.elm:400 default False) |
| Compiler.Monomorphize.Solver.Store | QAcc.reprOf | int-sparse-key,small,read-write,unordered | per item, slots in the log | transient | 0 | keep | none (qCensus only) | Store.elm:1661, 1729; qCensus default off |
| Compiler.Monomorphize.Solver.Store | QAcc.reprVar | int-sparse-key,small,read-write,unordered | per item, classes in the log | transient | 0 | keep | none (qCensus only) | Store.elm:1662, 1794; qCensus default off |
| Compiler.Monomorphize.Solver.Store | QAcc.direct | int-sparse-key,small,read-write,unordered | per item, classes in the log | transient | 0 | keep | none (qCensus only) | Store.elm:1671, 1736; qCensus default off |
| Compiler.Monomorphize.Solver.Store | QAcc.edgeDsts | int-sparse-key,small,read-write,unordered | per item, edge destinations | transient | 0 | keep | none (qCensus only) | Store.elm:1709, 1800; qCensus default off |
| Compiler.Monomorphize.Solver.Store | QAcc.allMembers | int-sparse-key,small,read-write,unordered | per item, member ids in the log | transient | 0 | keep | none (qCensus only) | Store.elm:1654-1689, read in qScore (1908); qCensus default off |
| Compiler.Monomorphize.Solver.Store | ZonkCtx.arrowOf | int-sparse-key,small,build-read,unordered | tens, empty unless report | transient (one zonk) | 0 | keep | same as Engine ItemAux.arrowOfSlot (census only) | read-only copy of ItemAux.arrowOfSlot (Store.elm:2261); read by census noteMultiSet/noteArrowReadback (2710, 2751) |
| Compiler.Monomorphize.Solver.Store | LssZonkAcc.hist | int-sparse-key,small,read-write,ordered-keys | ~10-50 sizes | transient (one zonk, report only) | 0 | keep | none (report only) | Just only under lss.enabled && report (Store.elm:2256); merged into LssStats.sizeHist (2405), printed in size order |
| Compiler.Monomorphize.Solver.Store | LssZonkAcc.widenedHist | int-sparse-key,small,read-write,ordered-keys | ~1-20 sizes | transient (report only) | 0 | keep | none (report only) | Store.elm:3070; merged into widenedSizeHist (2406) |
| Compiler.Monomorphize.Solver.Store | LssZonkAcc.multiSets | int-sparse-key,small,read-write,ordered-keys | per zonk, few arrows | transient (report only) | 0 | keep | none (report only) | Store.elm:2726; merged into multiSetsByArrow (2426), printed by arrow order |
| Compiler.Monomorphize.Solver.Store | LssZonkAcc.varArrows | int-sparse-key,small,read-write,unordered | per zonk, few arrows | transient (report only) | 0 | keep | none (report only) | Store.elm:2770; merged into SettledStats.varArrows (2359) |
| Compiler.Monomorphize.Solver.Store | LssZonkAcc.setArrows | int-sparse-key,small,read-write,unordered | per zonk, few arrows | transient (report only) | 0 | keep | none (report only) | Store.elm:2767; merged into SettledStats.setArrows (2364) |
| Compiler.Monomorphize.State | Substitution.(type alias) | int-sparse-key,small,read-write,unordered | a few bindings (one per type parameter or scheme var) | per substitution (transient) | 2 | keep | none: tiny maps; the subst engine's hot core is cold by default, and on the default path Analysis builds one … | State.elm Substitution = Dict Int MonoType; Analysis.elm:412-450,605-616 (applySubstPure); Solver/Translate.elm:5574-5606 instantiateCtorField |
| Compiler.Monomorphize.State | MVarEnv.superVars | int-sparse-key,small,read-mostly,unordered | same Dict as AssignMVarIds.superVars / solver superTable: ~1,085 (census #14 superTable) | whole run | 1 | keep | none here: on the default path this record only carries the table into Prune.isNumberVar (closing residual va… | State.elm:freshMVar/isNumberVar/taintNumber; solver builds it via State.initMVarEnv (Solver/Monomorphize.elm:4565 for Prune, Solver/Translate.elm:4314 for KernelAbi with… |
| Compiler.Monomorphize.State | SchemeInfo.numberVarKeys | int-sparse-key,small,build-read,unordered | number-constrained vars of one scheme, 0-3 | per scheme instance | 0 | keep | none: subst engine only (cold in a default solver self-compile) | built in TypeSubst.buildSchemeRenaming (TypeSubst.elm:1294), remapped in refreshSchemeInfo (1229); only Subst/Specialize.elm:159,182 call these |
| Compiler.Monomorphize.State | SpecAccum.nodes | int-dense-key,large,read-write,ordered-keys | one slot per SpecId, ~49,938 (census #8) under the subst engine | whole run | 0 | keep | none: already an Array by dense SpecId (right structure); subst engine only, cold in default self-compile (so… | Subst/Monomorphize.elm:430,454,495 arraySetGrowing; 226-232 padded and becomes the graph's nodes array (indexed by SpecId) |
| Compiler.Monomorphize.State | SpecAccum.scheduled | int-dense-key,large,read-write,unordered | one bit per SpecId, ~5x10^4 | whole run | 0 | keep | none: already a BitSet on dense SpecIds; subst engine only (cold) | Subst/Specialize.elm:332 member, 341 insertGrowing; Subst/Monomorphize.elm:135,193 |
| Compiler.Monomorphize.State | SpecAccum.schemeCache | structure-key,large,read-write,unordered | one SchemeInfo per callee global instantiated, est. ~10^4 | whole run | 0 | keep | none: would be Kv TOpt.Global (~2x, no toComparableGlobal String per lookup) but subst engine only, cold in a… | Subst/Specialize.elm:153 Data.Map.get toComparableGlobal, 185 insert; no iteration |
| Compiler.Monomorphize.State | SpecContext.toptNodes | structure-key,large,build-read,unordered | 13,980 (census #10) | whole run | 0 | keep | none: subst engine only (cold); the solver converts the same Data.Map into a Data.HashMap of its own (Solver/… | Subst/Monomorphize.elm:445, Subst/Specialize.elm:787,1678,2719,2757,2795 Data.Map.get toComparableGlobal (String built per lookup) |
| Compiler.Monomorphize.State | SpecContext.currentFreeVars | string-key,small,build-read,unordered | type variables of one annotation, 0-5 | per work item | 0 | keep | none: tiny, subst engine only (cold) | set at Subst/Monomorphize.elm:413; Can.FreeVars = Dict Name () |
| Compiler.Monomorphize.State | SpecContext.globalTypeEnv | string-key,small,build-read,unordered | one entry per module, 285 modules | whole run | 0 | keep | none for this field (subst engine only); the shared GlobalTypeEnv is read on the default path through Analysi… | TypeEnv.elm:81 Data.Map.Dict String ModuleName.Canonical ModuleTypeEnv; Analysis.elm:366-369; Solver/Translate.elm:5389-5606,7164,7188 call lookupUnion |
| Compiler.Monomorphize.State | SpecContext.annotations | structure-key,large,build-read,unordered | one annotation per global, ~1.4x10^4 | whole run | 0 | keep | none for this field (subst engine only, cold); the solver holds the same Data.Map in env.annotations (Solver … | Subst/Monomorphize.elm:395, Subst/Specialize.elm:174,221,2915 Data.Map.get toComparableGlobal |
| Compiler.Monomorphize.State | VarEnv.VarEnv | string-key,small,read-write,unordered | stack of per-scope frames, a few names each | per scope | 0 | keep | none: scope frames (~1.2x), subst engine only (cold) | State.elm lookupVar/insertVar/pushFrame/popFrame; varEnvKeys only feeds a crash message (Subst/Specialize.elm:4702) |
| Compiler.Monomorphize.State | LocalInstanceInfo.subst | int-sparse-key,small,build-read,unordered | bindings of one let-bound function's vars, 1-5 | per local instance | 0 | keep | none: tiny, subst engine only (cold) | built in Subst/Specialize.elm around 410-433; State.Substitution = Dict Int MonoType |
| Compiler.Monomorphize.State | LocalMultiState.instances | structure-key,small,read-write,ordered-insert,hash-consed | copies of one let-bound polymorphic function, 1-3 | per let scope | 0 | keep | none: tiny, subst engine only (cold); Data.HashMap already keeps insertion order | Subst/Specialize.elm:410 specMapGet, 417 specMapSize (used as the fresh-name counter), 433 insert; emission order follows insertion (specMapValues, 3326,3443) |
| Compiler.Monomorphize.State | ValueInstanceInfo.subst | int-sparse-key,small,read-write,unordered | 1-5 bindings | per value instance | 0 | keep | none: tiny, subst engine only (cold) | refined after creation (State.elm doc); Subst/Specialize.elm:1245-1282 |
| Compiler.Monomorphize.State | ValueInstanceInfo.derivedDestructorNames | string-key,small,read-write,unordered | destructured names of one copy, 0-5 | per value instance | 0 | keep | none: tiny, subst engine only (cold) | Subst/Specialize.elm:1325 insert, 1408 member |
| Compiler.Monomorphize.State | ValueMultiState.instances | structure-key,small,read-write,ordered-insert,hash-consed | copies of one let-bound value, 1-3 | per let scope | 0 | keep | none: tiny, subst engine only (cold); insertion order is used | Subst/Specialize.elm:1036 specMapValues -> instancesToEmit (the destructors are emitted in insertion order), 1245-1282 get/insert/size, 3573 specMapRemove |
| Compiler.Monomorphize.State | SchemeInfoCache.(type alias) | structure-key,large,read-write,unordered | same as SpecAccum.schemeCache | whole run | 0 | keep | none: same as SpecAccum.schemeCache (subst engine only, cold) | State.elm SchemeInfoCache = DataMap.Dict String TOpt.Global SchemeInfo |
| Compiler.Monomorphize.Subst.Monomorphize | Substitution.(type alias) | int-sparse-key,small,read-write,unordered | same as State.Substitution | transient | 0 | keep | none: alias of State.Substitution, used only by the subst engine here (cold) | Subst/Monomorphize.elm alias = State.Substitution |
| Compiler.Monomorphize.Subst.Specialize | ProcessedArg.PendingExpr | int-sparse-key,small,build-read,unordered | the caller's substitution at one argument, a few entries | transient (per call argument) | 0 | keep | none: carries an existing Substitution, no table of its own; subst engine only (cold) | Subst/Specialize.elm:126,4151,4179 built, 4283 consumed |
| Compiler.Monomorphize.TypeSubst | SchemeRenamingAcc.renameMap | int-sparse-key,small,build-read,unordered | variables of one scheme, 1-6 | per scheme instantiation | 0 | keep | none: tiny, and only buildSchemeInfo/refreshSchemeInfo build it, which only the subst engine calls (cold) | TypeSubst.elm:1260-1307 build, 1244 get in applyRenameToId, renameMVarIdsInCanType; callers Subst/Specialize.elm:159,182,199 |
| Compiler.Monomorphize.TypeSubst | SchemeRenamingAcc.numberVarKeys | int-sparse-key,small,build-read,unordered | 0-3 | per scheme instantiation | 0 | keep | none: same as SchemeInfo.numberVarKeys (subst engine only) | TypeSubst.elm:1294 insert, copied into SchemeInfo at 1189 |
| Compiler.Parse.Kernel | Enums.(type alias) | int-sparse-key,small,read-write,unordered | enum kinds of one kernel JS file, <10 outer, <100 inner | per kernel file parse | 0 | keep | kernel JS parsing only, cold | Parse/Kernel.elm:205,275 chompTag numbers __1_X enums |
| Compiler.Parse.Kernel | Fields.(type alias) | string-key,small,read-write,unordered | field names of one kernel JS file, <100 | per kernel file parse | 0 | keep | cold | Parse/Kernel.elm:211 |
| Compiler.Parse.Kernel | VarTable.(type alias) | string-key,small,build-read,unordered | imported kernel/elm names of one kernel JS file, <200 | per kernel file parse | 0 | keep | cold | Parse/Kernel.elm:86 toVarTable; Dict.get per __Mod_name reference |
| Compiler.PreMono.AliasForward | Ctx.aliases | string-key,small,build-read,unordered | one per alias definition (f = g or kernel alias), est. 10^2-2x10^3 | whole run (one pass over every node) | 2 | Kv | ~2.2x per lookup (Dict String -> Kv) plus no toComparableGlobal String concat per VarGlobal: key it by TOpt.G… | built by aliasMap (AliasForward.elm:329), read per VarGlobal/Call callee in every body (397,521,565 CoreDict.get (TOpt.toComparableGlobal f)); only folds are counts and … |
| Compiler.PreMono.AliasForward | Metrics.byTarget | string-key,small,read-write,ordered-keys | one per distinct forward target, est. 10^2-10^3 | whole run (one pass) | 1 | keep | none worth chasing: report-only, but tallied on every forwarded reference even when inline.report is off (a t… | AliasForward.elm:852,872,890 tally; read only in Builder/Generate.elm:1114 Dict.toList for the report (key order breaks count ties) |
| Compiler.PreMono.AssignMVarIds | GlobalMVarState.rootEnv | structure-key,large,read-write,unordered | one per (module, solver root) of a bound type variable across the program, est. 10^4-10^5 | whole assign pass (emptied on return) | 3 | Kv | key is (moduleKey String, rootIdx): every Dict.get compares the long module String at each tree level; Kv on … | ensureMVarIdForRoot (AssignMVarIds.elm:352 get, 362 insert) reached from ensureBinder per TVar occurrence in every walked type (1268), useSolverRoots on in the default s… |
| Compiler.PreMono.AssignMVarIds | GlobalMVarState.arrowRootEnv | structure-key,large,read-write,unordered | one per (module, solver root) of a stamped arrow, est. 10^4-10^5 | whole assign pass (emptied on return) | 3 | Kv | same as rootEnv: (String, Int) Dict keys compare the module String per level; Kv ~2x, or a per-module Int tab… | ensureArrowIdForRoot (AssignMVarIds.elm:208 get, 220 insert) per stamped arrow occurrence in every walked type (1279); cleared at 279, never iterated |
| Compiler.PreMono.AssignMVarIds | Ctx.schemeRootsForDef | string-key,small,build-read,unordered | rooted type variables of one global, 1-5 | per global | 3 | keep | none: tiny per-definition map (~1.2x), though it is consulted on every TVar occurrence | SolverRoots.SchemeRootsForDef = Dict Name RootedVar; looked up per global in allSchemeRoots (AssignMVarIds.elm:402,477), read in ensureBinder (374) per TVar occurrence |
| Compiler.PreMono.AssignMVarIds | GlobalMVarState.superVars | int-sparse-key,small,read-mostly,unordered | ~1,085 (census #14 superTable, which is this table plus solver number marks) | whole run (assign, then solver superSta… | 2 | Kv | Dict Int ~1k -> Int-keyed Kv ~2x per lookup (C.2: Dict Int 89-176 vs Int Kv 28-85 ns); small absolute: read o… | written per fresh MVarId with a super (AssignMVarIds.elm:300); becomes superStatic and superTable (Solver/Monomorphize.elm:3504,3524), read in Solver/Store.elm:560 loadV… |
| Compiler.PreMono.AssignMVarIds | GlobalMVarState.lamLabels | int-dense-key,large,read-write,unordered | one per source lambda minted, est. 10^4-10^5 | whole run | 2 | remove | write-only except one Dict.size in the LSS report; every value is "" and ids are consecutive, so the size is … | AssignMVarIds.elm:147,167 insert; only reader Solver/Monomorphize.elm:1392 Dict.size in renderLssReport (copied into env at 3526) |
| Compiler.PreMono.AssignMVarIds | Ctx.env | string-key,small,read-write,unordered | type variable names of one scope, 1-5 | per scope (per global) | 2 | keep | none: per-scope map, ~1.2x | same as SchemeEnv row; AssignMVarIds.elm:320 get, 329 insert, reset per scope (230,438,482) |
| Compiler.PreMono.AssignMVarIds | Ctx.varSupers | string-key,small,build-read,unordered | constrained type-variable names in the program (number, comparable1, ...), est. 10-100 | whole assign pass | 2 | keep | none: small, read only when a scope meets a new name (ensureMVarId miss) | TOpt.GlobalGraph varSupers (Optimized.elm:550); read AssignMVarIds.elm:326 |
| Compiler.PreMono.AssignMVarIds | SchemeEnv.(type alias) | string-key,small,read-write,unordered | type variable names of one scope, 1-5 | per scope | 2 | keep | none: same as Ctx.env (scope map) | AssignMVarIds.elm:109 |
| Compiler.PreMono.EtaExpand | Gate.arity | string-key,large,build-read,unordered | one per Define/TrackedDefine/Ctor/cycle function, ~1.4x10^4 (cf. toptNodes 13,980) | whole run (one pass) | 2 | Kv | ~2.2x per lookup (Dict String -> Kv) and no toComparableGlobal String built per call site: Kv TOpt.Global now… | built by CoreDict.map over buildIndex then buildPostArity (EtaExpand.elm:226,235); read per call/reference in calleeArity (1929) and cheapGlobalCall (1334); default-on p… |
| Compiler.PreMono.EtaExpand | Gate.cost | string-key,large,build-read,unordered | ~1.4x10^4 (same keys as arity) | whole run (one pass) | 2 | Kv | same as arity (merge the two into one table) | EtaExpand.elm:227 built, 1352 read on saturated calls in cheapGlobalCall |
| Compiler.PreMono.EtaExpand | Gate.ctors | string-key,large,build-read,unordered | one per constructor global, est. 2-4x10^3 | whole run (one pass) | 2 | KvSet | ~2.2x per member test and no String built per VarGlobal; or a ctor flag in the merged Callee table | EtaExpand.elm:229 buildCtorSet, 577 CoreDict.member (TOpt.toComparableGlobal g) in the cheapness test |
| Compiler.PreMono.EtaExpand | Metrics.byName | string-key,small,read-write,ordered-keys | one per expanded definition, est. 10^2-10^3 | whole run (one pass) | 1 | keep | none worth chasing: report-only but tallied even with report off (gate on inline.report) | tally at EtaExpand.elm:544,978; read only in Builder/Generate.elm:1169 Dict.toList then sortBy count (key order breaks ties in the report) |
| Compiler.PreMono.EtaExpand | Metrics.notCheapByName | string-key,small,read-write,ordered-keys | one per declined name, est. 10^2-10^3 | whole run (one pass) | 1 | keep | none worth chasing: same as byName | tally at EtaExpand.elm:479,954; read only in Builder/Generate.elm:1176 (sorted report) |
| Compiler.PreMono.EtaExpand | Gate.aliasCost | string-key,small,build-read,unordered | kernel-alias globals only, est. 10^2 | whole run (one pass) | 1 | keep | none: small, read only for arity-0 callees (fold it into the merged Callee table if arity/cost move) | EtaExpand.elm:228 buildAliasCost, 1341 read |
| Compiler.PreMono.Fresh | Env.subst | int-sparse-key,small,build-read,unordered | bindings passed to one copy, 0-5 | per copy (mintNewNode/freshenType) | 1 | keep | none: tiny per-copy map | Fresh.elm:117,138 built by callers, 150 get per TVar; callers EtaExpand (default on) and TypedDebugValues |
| Compiler.PreMono.Fresh | Env.renamed | int-sparse-key,small,read-write,unordered | variables re-minted in one copy, 0-10 | per copy | 1 | keep | none: tiny per-copy map | Fresh.elm:155 get, 169,296 insert; starts empty per copy |
| Compiler.PreMono.Fresh | Subst.(type alias) | int-sparse-key,small,build-read,unordered | bindings for one copy, 0-5 | per copy | 1 | keep | none: tiny per-copy map; same as Fresh.Env.subst | Fresh.elm:74 Dict Int (Can.Type MVarId); used by EtaExpand/TypedDebugValues copies |
| Compiler.PreMono.Fresh | Seen.lams | int-dense-key,large,read-write,unordered | every source lambda id, est. 10^4-10^5 | one validator run | 0 | keep | none: only Fresh.assertMinted uses it, under mono.validate (default False) and in tests; a BitSet would fit i… | Fresh.elm:1465,1508 member, 1512 insert; Steps.elm:252 checkMinted gated by ecoConfig.mono.validate |
| Compiler.PreMono.Fresh | Seen.arrows | int-dense-key,large,read-write,unordered | every ArrowId, est. 10^4-10^5 | one validator run | 0 | keep | none: validator-only (mono.validate off by default); BitSet if needed | Fresh.elm:1466,1524 member, 1528 insert |
| Compiler.PreMono.InlineSimplify | Metrics.inlinedByCallee | string-key,small,read-write,ordered-keys | one per inlined callee | one pass | 0 | keep | none: the pre-mono inliner is off by default (inline.preMono = False, Config.elm:586); report-only | read only in Builder/Generate.elm:1289 Dict.toList then sortBy count (key order breaks ties) |
| Compiler.PreMono.InlineSimplify | Metrics.undeterminedByCallee | string-key,small,read-write,ordered-keys | one per callee | one pass | 0 | keep | none: pass off by default; report-only | InlineSimplify.elm:1685 bumpDict; Builder/Generate.elm:1335 top 40 (sorted report) |
| Compiler.PreMono.InlineSimplify | Metrics.undCallerPolyByCallee | string-key,small,read-write,ordered-keys | one per callee | one pass | 0 | keep | none: pass off by default; report-only | InlineSimplify.elm:1694; Builder/Generate.elm:1337 |
| Compiler.PreMono.InlineSimplify | Metrics.undLocalByCallee | string-key,small,read-write,ordered-keys | one per callee | one pass | 0 | keep | none: pass off by default; report-only | Builder/Generate.elm:1339 |
| Compiler.PreMono.InlineSimplify | Metrics.undBodyOnlyByCallee | string-key,small,read-write,ordered-keys | one per callee | one pass | 0 | keep | none: pass off by default; report-only | Builder/Generate.elm:1341 |
| Compiler.PreMono.InlineSimplify | Ctx.candidates | string-key,small,build-read,unordered | admitted inline candidates, est. 10^2-10^3 | one pass | 0 | keep | none: pass off by default (inline.preMono = False); would be Kv TOpt.Global if turned on | InlineSimplify.elm:230 from cands.index, 1562 get (TOpt.toComparableGlobal g) per call |
| Compiler.PreMono.InlineSimplify | Ctx.callerBinders | int-sparse-key,small,build-read,unordered | annotation vars of the node being walked, 0-5 | per node | 0 | keep | none: tiny, pass off by default | InlineSimplify.elm:1195 set, 1665 member |
| Compiler.PreMono.InlineSimplify | Ctx.hofDeclined | string-key,small,build-read,unordered | hofParam-refused globals, filled only with the census on | one pass | 0 | keep | none: pass off by default, census-only | InlineSimplify.elm:253,297,392-399 |
| Compiler.PreMono.InlineSimplify | Subst.(type alias) | int-sparse-key,small,build-read,unordered | same as Fresh.Subst | per copy | 0 | keep | none: alias of Fresh.Subst inside a pass that is off by default | InlineSimplify.elm:579 |
| Compiler.PreMono.LiftClosedArgs | Metrics.byCallee | string-key,small,read-write,ordered-keys | one per callee with a liftable lambda | one census | 0 | keep | none: report-only census (no transform), run only to write the pre-lift report | LiftClosedArgs.elm:340 bump; Builder/Generate.elm:888 census, 1277 topBy (sorted report) |
| Compiler.PreMono.LiftClosedArgs | Metrics.byCalleeLoopifiable | string-key,small,read-write,ordered-keys | one per loopifiable callee | one census | 0 | keep | none: report-only | LiftClosedArgs.elm:331; Builder/Generate.elm:1279 |
| Compiler.PreMono.LiftClosedArgs | Ctx.loopifiable | string-key,small,build-read,unordered | loopifiable globals, est. 10^2 | one census | 0 | keep | none: report-only census | LiftClosedArgs.elm:178-189 built, 326 member |
| Compiler.Reporting.Render.Type.Localizer | Localizer.Localizer | string-key,small,build-read,unordered | one entry per import, ~10-40 | per error report | 0 | keep | error rendering only | Reporting/Render/Type/Localizer.elm; Dict.get per qualified type name printed |
| Compiler.Reporting.Render.Type.Localizer | Exposing.Only | string-key,small,build-read,unordered | exposed names of one import, <50 | per error report | 0 | keep | error rendering only | Localizer.elm Only: membership test per printed name |
| Compiler.Type.Constrain.Common | State.State | string-key,small,read-write,ordered-keys | names bound by one pattern, ~1-10 | per pattern | 2 | keep | per-pattern map; small | Header built Constrain/Common.elm:111 addToHeaders; becomes CLet header consumed in key order by Solve.elm traverseDictIO (Solve.elm:371,418) and occurs Dict.toList (379… |
| Compiler.Type.Constrain.Common | Header.(type alias) | string-key,small,read-write,ordered-keys | names bound by one pattern, ~1-10 | per pattern | 2 | keep | same as Constrain.Common State; small | Constrain/Common.elm:87,111; consumed in key order by Solve.elm:371 traverseDictIO |
| Compiler.Type.Constrain.Common | RigidTypeVar.(type alias) | string-key,small,read-write,unordered | rigid type variables of enclosing annotations, ~1-10 | per annotated definition scope | 2 | keep | tiny per-scope map | Constrain/Common.elm:260; Dict.get per TVar in nested annotations |
| Compiler.Type.Constrain.Common | Info.Info | string-key,small,build-read,ordered-keys | header of one recursive group, ~1-20 | per let / recursive group | 1 | keep | small | Constrain/Common.elm:272; header ends up in a CLet, traversed in key order by Solve.elm:371 |
| Compiler.Type.Constrain.Typed.NodeIds | NodeVarMap.(type alias) | int-dense-key,large,read-write,unordered | same as IO NodeIdState.mapping | per module | 2 | keep | same as NodeIdState.mapping: dense Array | Constrain/Typed/NodeIds.elm:86 |
| Compiler.Type.Constrain.Typed.NodeIds | SchemeBinderVars.(type alias) | string-key,small,build-read,unordered | same as IO NodeIdState.schemeBinderVars | per module | 1 | keep | same as Compiler.Type.State.IO NodeIdState.schemeBinderVars | Constrain/Typed/NodeIds.elm:74 |
| Compiler.Type.Error | Context.RecordUpdateKeys | string-key,small,build-read,unordered | fields of one record update, ~1-5 | per record update expression | 1 | keep | tiny; read only when reporting an error | Type/Error.elm Context RecordUpdateKeys; built in Constrain record-update, read by error rendering |
| Compiler.Type.ErrorType | Type.Record | string-key,small,build-read,ordered-keys | fields of a record in an error type, <30 | transient (error report) | 0 | keep | error path only | Type/ErrorType.elm; printed in field order |
| Compiler.Type.ErrorType | Status.Different | small,build-read,ordered-insert | problems of one type diff, <10 | transient (error report) | 0 | keep | error path only; Bag, not a key-value map | Type/ErrorType.elm Status Different (Data.Bag) |
| Compiler.Type.Instantiate | FreeVars.(type alias) | string-key,small,build-read,unordered | type variables of one annotation, ~1-5 | per instantiation | 2 | keep | tiny per-instantiation map | Type/Instantiate.elm: Dict.get per TVar while instantiating an annotation |
| Compiler.Type.KernelTypes | KernelTypeEnv.(type alias) | structure-key,small,read-write,unordered | kernel functions used by one module, ~0-100 | per module | 1 | keep | small, per kernel reference; (prefix, home, name) tuple of short Strings | insertFirstUsage Type/KernelTypes.elm:100-107 (PostSolve.elm:185); lookup KernelTypes.elm:73 from LocalOpt typed |
| Compiler.Type.PostSolve | NodeTypes.(type alias) | int-dense-key,large,read-write,unordered | one slot per node id of a module, ~10^3-10^5 | per module | 2 | keep | Array by dense node id: already right | Type/PostSolve.elm NodeTypes; filled from nodeVars, read by LocalOpt typed |
| Compiler.Type.PostSolve | Subst.(type alias) | string-key,small,read-write,unordered | type variables of one scheme, ~1-5 | transient (per unifySchemeToType) | 1 | keep | tiny | Type/PostSolve.elm:987-1143 unifySchemeToType / applySubst Dict.get |
| Compiler.Type.Solve | State.State | string-key,small,read-write,unordered | census #12: same Env, median 29, max 275 | per solve call | 3 | fix-access | same as Compiler.Type.Solve Env (type alias) row: CLet rebuilds env with Dict.union per scope (plan 2.2) | Solve.elm State Env Mark errors; env flows through solve; rebuild at Solve.elm:375,446 |
| Compiler.Type.Solve | Env.(type alias) | string-key,small,read-write,unordered | census #12: 52,957 rebuilds, median 29, max 275 | per scope | 3 | fix-access | CLet does Dict.union env (Dict.map locals): union folds over the whole scope per new name, ~2.4M inserts (pla… | Solve.elm:375 and 446; read Solve.elm CLocal/CForeign Dict.get per variable reference |
| Compiler.Type.SolverRoots | SchemeRootsForDef.(type alias) | string-key,small,build-read,unordered | type variables of one annotation, ~1-5 | per definition | 1 | keep | tiny | built SolverRoots.elm:178-205; read PreMono/AssignMVarIds.elm:374 Dict.get |
| Compiler.Type.SolverRoots | AllSchemeRoots.(type alias) | string-key,small,build-read,unordered | one entry per annotated definition, ~10-300 | per module | 1 | keep | small, read by Dict.get per definition | built SolverRoots.elm:147; read Builder/GraphAssembly.elm:200 Dict.get per node; re-keyed into the global Data.Map |
| Compiler.Type.SolverSnapshot | SolverState.cells | int-dense-key,large,build-read,unordered | one cell per point of a module: median 3,600, max 1.49M (census #3) | per module (post-solve) | 2 | keep | dense Array: already best (B.2 union-find) | Type/SolverSnapshot.elm: frozen copy of ioRefsPoint for post-solve reads (SolverRoots, PostSolve) |
| Compiler.Type.State.IO | State.ioRefsPoint | int-dense-key,large,read-write,unordered | census #3: per module median 3,600, p90 38.7k, max 1.49M | per module | 3 | keep | Array is best for dense union-find (B.2: 512 vs 1,050 IntHamt) | Type/State/IO.elm:127; push/read/path-compression writes in UnionFind.elm |
| Compiler.Type.State.IO | NameState.canMemo | int-sparse-key,small,read-write,unordered | distinct union-find roots converted in one naming scope: few per annotation, ~10^2-10^4 f… | per naming scope | 3 | Kv-by-id | Dict Int keyed by point index, get per variable converted (Type.elm:728) + insert per memoized root (748): In… | read Type/Type.elm:728, written 748 rememberCanType; reset per IO.withFreshNames scope; keys = union-find root indices (sparse subset of the dense point store) |
| Compiler.Type.State.IO | State.ioRefsMVector | int-dense-key,small,read-write,unordered | one vector per newIORefMVector (rank pools), ~10^1-10^3 per module, each inner Array inde… | per module | 2 | keep | dense Array by reference number and by rank: already right | Type/State/IO.elm:128; pools by rank in Solve.elm (CLet with rigids) |
| Compiler.Type.State.IO | NameState.taken | string-key,small,read-write,ordered-keys | type-variable names in use in one naming scope, ~1-50 | per naming scope (one annotation / modu… | 2 | keep | small per scope; key order reaches output | member tests in getFreshVarNameHelp (Type/Type.elm:1188-1199, 1264-1279); consumer Type.elm:498 addTypeVarNames tipe taken builds the Can.Forall free-var Dict that is se… |
| Compiler.Type.State.IO | NodeIdState.mapping | int-dense-key,large,read-write,unordered | one slot per node id of a module: ~10^3-10^5 | per module | 2 | keep | Array indexed by dense node id: already right | Constrain/Typed/NodeIds.elm:150 arraySetGrowing; read by Compile.elm:319 (nodeVars) and PostSolve |
| Compiler.Type.State.IO | NodeIdState.syntheticExprIds | int-dense-key,small,read-write,unordered | node ids given a placeholder variable, a fraction of a module's nodes (~10^1-10^3) | per module | 2 | remove | write-only in production: inserted per synthetic expression (NodeIds.elm:156), read only by tests (tests/Test… | if a test-only record is wanted, a BitSet over node ids would do; production pays an EverySet insert per placeholder |
| Compiler.Type.State.IO | NodeIdState.schemeBinderVars | string-key,small,build-read,unordered | one entry per annotated definition (~10-300), inner = its new type variables (~1-5) | per module | 1 | keep | read once by SolverRoots.normalizeAllSchemeRoots (Compile.elm:342, SolverRoots.elm:147 Dict.map) | written NodeIds.elm:170 recordSchemeBinders; result AllSchemeRoots read by Dict.get |
| Compiler.Type.Type | Constraint.CLet | string-key,small,build-read,ordered-keys | names bound by one let/pattern, ~1-10 | per let / pattern | 2 | keep | small per-scope map | CLet header: Solve.elm:371,418 traverseDictIO in key order creates the solver variables (point numbering), occurs check Dict.toList (379) |
| Compiler.Type.Type | Type.RecordN | string-key,small,build-read,ordered-keys | fields of one record type, ~1-30 | per record type in a constraint | 2 | keep | small; consumer depends on key order | Type/Type.elm:179; Solve.elm:869 converts fields to variables in Dict order (point numbering) |
| Compiler.Type.Unify | RecordStructure.RecordStructure | string-key,small,read-write,ordered-keys | fields of one record being unified, ~1-30 | transient (per record unification) | 2 | keep | small; Dict.merge/diff/union need sorted keys | built Unify.elm:1211-1225 gatherFields; consumed Unify.elm:1048-1123 Dict.merge/Dict.diff/Dict.union (sorted merge) |
| Data.Bag | Bag.Two | small,build-read,ordered-insert | not a key-value store: an append tree of values (errors / warnings) | per phase | 1 | keep | none: not a map; a concat tree flattened once | Data/Bag.elm; used by Compiler/Type/ErrorType.elm; Two joins two bags in O(1), flattened in order |
| Data.BitSet | BitSet.words | int-dense-key,small,read-write,unordered | one bit per element in 32-bit-ish words; per graph / per function | per use (transient) | 2 | keep | none: already the dense structure E.1 recommends | Data/BitSet.elm (Array Int of bit words); used by Data.Graph selfLoops/visited and others |
| Data.Graph | IntGraph.fwd | int-dense-key,small,build-read,unordered | one adjacency list per vertex; per SCC call (definitions of a module, ~10-1,000) | per SCC computation | 1 | keep | none: Array indexed by dense vertex id, already right | Data/Graph.elm IntGraph, read by stronglyConnCompInt (Kosaraju); callers Canonicalize/Module, MonoOpt/Borrow, Monomorphize/Prune, InlineSimplify, Build.checkForCycles |
| Data.Graph | IntGraph.trans | int-dense-key,small,build-read,unordered | same as fwd (reversed edges) | per SCC computation | 1 | keep | none: same as fwd | Data/Graph.elm; first DFS of Kosaraju reads it |
| Data.Graph | IntGraph.selfLoops | int-dense-key,small,build-read,unordered | one bit per vertex | per SCC computation | 1 | keep | none: already a BitSet | Data/Graph.elm; only membership tested to tell CyclicSCC from AcyclicSCC |
| Data.HashMap | HashMap.HashMap | structure-key,int-sparse-key,large,read-write,ordered-insert,hash-consed | library: census #1 381,542 (Intern), #2 median 295 per module, #8 49,938, #10 11,063/13,9… | whole run (#1, #8, #14) / per module (#… | 3 | Kv | per B.2 every Data.HashMap table is 1.5-2x off Kv (intern 623 -> ~411-438 ns, registry 400 -> 227, memos 157 … | HashMap count nextSeq (Dict Int (List (seq,k,v))): Dict Int buckets keyed by the caller's hash; foldl/toList go in insertion order via nextSeq (Data/HashMap.elm:277 orde… |
| Data.Map | Dict.D | structure-key,string-key,large,read-write,ordered-keys | library, 50+ importing modules; e.g. TOpt global graph nodes ~10^4, type envs ~600, depen… | varies by caller | 3 | Kv | each op runs the caller's projection (e.g. toComparableCanonical String concat, toComparableGlobal) and then … | Data/Map.elm: D (Dict.Dict c (k, v)); keys/values/toList/foldl go in projected-key order (doc Data/Map.elm header); ordered users include the binary encoders of d.dat/ar… |
| Data.Set | EverySet.EverySet | structure-key,string-key,small,read-write,ordered-keys | library, ~40 importing modules; mostly per-module/per-function name sets | varies by caller | 2 | KvSet | same as Data.Map: projection per op + Dict on the projected key; KvSet ~2x for unordered membership users; ke… | Data/Set.elm wraps Data.Map with (); ordered users e.g. Box.elm:652 (EverySet.fromList of listings), fingerprint sets Details.elm:1392/1733 |
| Terminal.Bump | VersionSuggestion.oldDocs | string-key,small,build-read,ordered-keys | one per module of the published package, ~5-50 | transient (eco bump) | 0 | keep | none: CLI | Docs.Documentation (Dict Name Module); Diff.diff suggestion.oldDocs newDocs Bump.elm:300; report lists in key order (Diff.elm:161) |
| Terminal.Init | InitDetails.details | string-key,small,build-read,ordered-keys | default deps, ~3-5 | transient (eco init) | 0 | keep | none: CLI | Utils.dictFind Init.elm:316; Dict.map to versions Init.elm:357 -> written to elm.json via E.stdDict (sorted) |
| Terminal.Init | InitDetails.testDetails | string-key,small,build-read,ordered-keys | default test deps, ~1-3 | transient (eco init) | 0 | keep | none: CLI | Init.elm:328/369; written to elm.json in key order |
| Terminal.Install | Changes.Changes | string-key,small,build-read,ordered-keys | one per changed package, ~1-30 | transient (eco install) | 0 | keep | none: CLI | Dict.foldr widen / addChange Install.elm:283/287 build the printed plan in key order |
| Terminal.Install | PkgOutlineInfo.deps | string-key,small,read-write,ordered-keys | package deps, ~0-15 | transient (eco install) | 0 | keep | none: CLI | copied Install.elm:631; ends up in elm.json via Outline encodeDeps (sorted) |
| Terminal.Install | PkgOutlineInfo.test | string-key,small,read-write,ordered-keys | package test deps, ~0-10 | transient (eco install) | 0 | keep | none: CLI | Dict.member/insert Install.elm:584/590/617; detectChanges Install.elm:620; written to elm.json testDeps Install.elm:632 |
| Terminal.Uninstall | Changes.Changes | string-key,small,build-read,ordered-keys | one per changed package, ~1-30 | transient (eco uninstall) | 0 | keep | none: CLI | Dict.foldr widen / addChange Uninstall.elm:185/189: printed plan in key order |
| the-sett/elm-mlir:Mlir.Bytecode.AttrType | Accum.attrKeys | string-key,large,read-write,unordered | A.1 #6: ~53k attr dicts; 0.9M ops | per module encode (whole MLIR output) | 3 | Kv | A.1 #6: 0.94 % of a self-compile; Dict String 322 -> Kv ~134-152 ns (2.2-2.4x); also the serialized key Strin… | insert-if-absent in collection (AttrType.elm:560-618), then Dict.get per attr/dict/loc during encoding; entry order kept in attrEntries list, never by key order |
| the-sett/elm-mlir:Mlir.Bytecode.AttrType | Accum.typeKeys | string-key,small,read-write,unordered | A.1 #6: 27 types | per module encode | 3 | Kv | small: only 27 keys, but probed per op type with a rebuilt typeToKey String (AttrType.elm:217,634); move with… | insert-if-absent at AttrType.elm:634-656, Dict.get per type ref (:217); order kept in typeEntries |
| the-sett/elm-mlir:Mlir.Bytecode.IrSection | ValueEnv.valueMap | string-key,small,read-write,unordered | SSA values per function: median 4, p90 21, p99 56, max 2,626 (A.1) | per isolated region (function) | 3 | keep | ~1.2x (B.2 small maps), within noise; a real win needs Int SSA ids in elm-mlir ops | registerValue insert (IrSection.elm:146) per result, lookupValue Dict.get (:155) per operand use; fresh emptyValueEnv per isolated op (:565,:608); names are "%N" from co… |
| the-sett/elm-mlir:Mlir.Bytecode.StringTable | StringTable.strings | string-key,large,read-write,unordered | A.1 #7: ~52k symbols | per module encode | 3 | Kv | A.1 #7: 0.42 %; Dict String 302 -> Kv ~129-141 ns (2.3x) | add-if-absent per string in collectOp (StringTable.elm:87-93), lookup at :108; encode writes in index order from nextIndex, not by key (doc :12-13) |
