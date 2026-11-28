---
status: partial
updated: 2026-11-28
remaining: "All phases settled: 1, 2, 4, 6 done and tested; G1 passed; 3 skipped (no client); 5 implemented, measured +3.2 % wall and reverted by its own rule; 4.2 (slotted short Strings) implemented, measured FLAT, Phase 5 re-measured on it +2.4 % and reverted again; 4.2 then moved to a trailing 4-byte slot (allocation -21 MB vs no short slots, wall flat); whether 4.2 stays is open. Owed: E2E for 4.2, the full gate, with the validate build (the GC changed)"
---

# Self-hashing objects: a `Hashed` is the object itself, marked on the reference

Reviewed adversarially and lowered 2026-11-27 (§0). Sibling: `plans/hashed-unboxed-pair.md` (an unboxed two-word
`Hashed`). Benchmark: `local-dev/hashed-bench` (README there); C' experiment patches beside it.

## 0. Adversarial review (2026-11-27)

The outline was checked against the runtime, the codegen and eco/system. Findings, and what each changed:

| # | Finding | Verdict | Change |
|---|---|---|---|
| R1 | `Header.refcount` is not free on live objects: the constructor census stores ids in it on `Tag_Custom` (`GCStats.hpp:77-101`, `RuntimeExports.cpp:1357`; ids up to `CtorCensus.maxId` = 32767, all 15 bits). | **Outline wrong** | The slot flag is `refcount` bit 14; census ids shrink to 14 bits (`kCtorCensusIds = 1 << 14`, `maxId = 16383`; the census already sends overflow to "unattributed"). Step 1.1. |
| R2 | Every collector writes a moved object's word back through `retarget` (`Heap.hpp:354`), which keeps only `WORD_TAG_MASK` (bits 43-52). A view bit at 53 would be dropped by the first GC that moves the object. | **Outline wrong** | A preserved-bits mask `WORD_KEEP_MASK = WORD_TAG_MASK \| VIEW_BIT` replaces `WORD_TAG_MASK` in `retarget` and at every site that re-forms a word after moving (§0.1 audit list). Step 1.2. |
| R3 | The object behind a view can itself be a tagged-union word: in `Can.Type`'s `Node` every boxed constructor except index 0 carries its index in bits 43-52 (HEAP_086). | Missed | The view bit coexists with bits 43-52; `Hash.value` clears bit 53 only. |
| R4 | `getObjectSizeFromHeader` (`AllocatorCommon.hpp:460`) is a function of the header alone, and tracing, `eqHelp` and `Debug.toString` loop over `header.size` fields. A trailing slot after the K extension kind words is therefore invisible to them as long as `header.size` keeps counting fields. | Simplifies | Only the size function (+8 when flagged) and the readers of the slot change; "`eqHelp` and `Debug.toString` skip the slot" was unnecessary. |
| R5 | A String's HEAP_088 slot holds the raw CRC of its units, not its value hash, and may be unfilled (0). | **Outline wrong** | A String view derives its hash from the slot (`finish` of `kString`, `hashFromRaw(raw, n)`) and `Hash.hashed` fills the slot first. Phase 4. |
| R6 | A list's head may be a `ConsChunk` (a run of a `ListBacking`), not a `Cons`, and both have a fixed size per tag that kernels allocate directly. | Missed | Lists are out of this plan's core (§7). |
| R7 | Bare tagged-union constructors (`TVar`: the field word, tagged), nullary constructors (null-cons constant words: `TUnit`), erased wrappers and constants have no object to carry a slot. | Missed | They take the `Tag_Hashed` wrapper. In `Can.Type`, `TVar` and `TUnit` are common leaves: measured in Phase 5. |
| R8 | "Hide `Hash.hash`": the compiler has no direct call (only a comment in `Expr.elm`), but eco/system's `Kv`, `SeqDict`, `SeqSet`, `HashedDict` and `HashedSet` call it, and so do benchmarks, examples and tests. | Under-scoped | Its own step (Phase 6): eco/system modules call `Eco.Kernel.FNV.hash` directly (the `eco.hash` intrinsic keys on the kernel, so it still fires); external users migrate; it is an API break. |
| R9 | The inline reads of a `Hashed` (`eco.hashed.value`, `eco.hash` of a `Hashed`, `eco.hash.mix` kind `hashed`) load fixed wrapper offsets 8 and 16 through `inlineResolvedBase` (`EcoToLLVMArith.cpp:1011-1026`). A view's slot offset depends on its header (16 + 8 × (size + K)). | Missed | Those lowerings branch on the view bit and, for a view, read the header. Step 2.3. |
| R10 | The walker hashes a `Dict` in key order through its tree (`ValueHash.cpp:344`); an inline loop would have to replicate that traversal. | Scope | Dict fields keep `eco.hash.walk`; only List fields get an inline loop. `Can.Type` has a Dict only in `TRecord`. |
| R11 | `Hash.Hashed` is a single-constructor wrapper type that EraseWrappers would erase, but it is registered as kernel-inspected (`Kernel/Visibility.elm:101,342`). | Confirms | No change; keep the registration. |
| R12 | `HashedSet.intern` and `HashedDict` keyed by `Hashed k` exist (`system-kernel-cpp/src/HashedSet.elm`, `HashedDict.elm`). | Confirms | Used as is for the client. |
| R13 | JS (Stage 1 and the JS back end) keeps the wrapper object; nothing in the plan changes it. | Confirms | The typing and API are the same on both back ends; hashes differ, as they may. |
| R14 | `Debug.toString` of a `Hashed` reads `ElmHashed.value` in two places (`RuntimeExports.cpp:3585`, typed printer `:4312`). | Missed | Both strip a view and print the object. Step 1.5. |

### 0.1 View-bit audit list (from `grep WORD_TAG_MASK\|wordTag(\|retarget(`)

`runtime/src/allocator/`: `Heap.hpp` (4), `NurseryTenure.cpp` (7), `NurserySpace.cpp` (5), `NurseryRegion.cpp` (5),
`NurseryParallel.cpp` (4), `RuntimeExports.cpp` (3), `ValueHash.cpp` (3), `PermanentSpace.cpp` (2), `OldGenSpace.cpp`
(1); kernels: `elm-kernel-cpp/src/core/Utils.cpp` (3), `UtilsExports.cpp` (3), `SeqDict.hpp` (2),
`ExportHelpers.hpp` (1), `system-kernel-cpp/src/eco-system/SeqDictTrie/SeqDictTrieExports.cpp` (3); codegen:
`EcoBackend.cpp` (3), `Passes/EcoToLLVMControlFlow.cpp` (5). Each site is classified in step 1.2 as
"re-forms a word" (must keep the view bit), "reads the tag" (unaffected: bit 53 is outside bits 43-52), or
"strips tags before dereferencing" (`hpToAddr` already masks to 43 bits, so a dereference is safe).

## 0.2 Progress (2026-11-27)

- **Phase 1 done.** `kHashSlotFlag` (refcount bit 14, census ids 14 bits), `hashSlotPtr`, size +8;
  `VIEW_BIT`/`WORD_KEEP_MASK` in `retarget` (every collector path goes through it; the §0.1 sites
  classified: the `retarget` callers re-form words and now keep the bit; `ExportHelpers::toPtr` and
  `assertUntaggedHeapWord` widened to `WORD_KEEP_MASK`; the others only read tags or dereference);
  `eco_alloc_custom_hash_slot`; walker, `eco_hash_value`, `eqHelp` (`unwrapHashedViews`), the FNV
  kernels, typed `Debug.toString`. Tests: `test/allocator/HashSlotViewTest.cpp` (12; the GC scenarios
  fail with bit 53 dropped from `retarget`: negative control run).
- **Phase 2 done.** `eco.construct.custom` `hash_slot`, `eco.hashed.view`, view-aware reads
  (`eco.hashed.value` by select; the stored hash through the `__eco_hashed_hash_inline` marker, expanded
  in EcoBackend with a cold call for a String view); front end `generateHashedConstruct` /
  `ctorHashOps` / `hashListOps` (inline loop for lists of `Hashed`, String, tuples and records). Tests:
  `test/codegen/hashed_view_slot.mlir`, `hash_hashed_inline.mlir` (updated),
  `test/eco-system/src/HashedViewTest.elm` (native and JS). New invariants HEAP_090, HEAP_091, CGEN_097,
  FORBID_HEAP_006; HEAP_089 and CGEN_095 rewritten.
- **G1 passed** (`local-dev/hashed-bench/times-hv.txt`, 1000 x 3000 x 400, median of 3): B2 2.54 s,
  C 2.67 s (+4.7 %; build 1.11 vs 1.05 s); C was 3.09 s before. Two fixes on the way: tuple/record list
  elements inline (2.72 -> was 2.76) and the slot read inlined in `unwrapHashedViews` (-> 2.67). What is
  left is the `TVar` wrappers (R7) and the `Maybe` field walk.
- **Phase 3 skipped**: no client needs record views (`Can.Type` has none).
- **Phase 4 done** (4.1): `FNV.hashed` views a String with a HEAP_088 slot; `hashedViewHash` /
  `eco_hashed_view_hash`; tests in `HashSlotViewTest` (31, 32, 10,000 units, a rope) and
  `HashedViewTest` (`strings`).
- **4.2 implemented, measured flat** (fe-opt-loop `hv2s` / `hts`). A short flat String may have a hash slot,
  flagged by `kHashSlotFlag` in its header (HEAP_088 amended): `makeUtf8LeafFromBytes(..., slot)` gives one to
  `String.slice`'s short copies and to Bytes `read_string`'s short leaves, and every literal has one. The
  literal "only hashed Strings" cannot be done: a String is hashed long after it is built, cannot grow, and the
  hashed names live in the old generation and PermanentSpace, which never move, so the builder decides.
  Census of a Phase 5 self-compile: 216 M String hashes, 214 M repeats of one object, all short UTF-8 leaves;
  with 4.2, 99.8 % are served by a slot. Wall: HV2 68.49 / HV2S 69.63 s (the baseline, old / new runtime), HT
  70.99 / HTS 71.28 s (Phase 5): no gain, since the CRC of a ~6-unit name was never the cost; the call per
  String field, the field walk and view equality are. Phase 5 on 4.2 is +2.4 % over HV2S: reverted again
  (5.3). Tests: `StringHashSlotTest` (flagged leaves, short slices, short literals, a planted slot as the
  negative control, collections) and `HashSlotViewTest` (`strings`: a flagged 5-unit String is a view).
- **4.2 trailing slot (2026-11-28, fe-opt-loop `hv2t`).** A flat String's slot is now its last 4 bytes, in its
  padding when 4 bytes are left (`flatStringByteSize` = round8(8 + n·unit + 4)), not the low half of a whole
  extra word: at most 7 bytes of padding instead of 11, for every flat String with a slot (32+ units too). On
  the current compiler: allocation 30,281.8 (HV2) / 30,333.4 (HV2S, word slot) / 30,260.9 MB (HV2T), wall
  68.38 / 70.29 / 69.03 s: the short-String slots now cost nothing in allocation, and wall is flat. Tests:
  `StringHashSlotTest` (the slot is the last 4 bytes, does not overlap the units, at most 7 bytes of other
  padding; a poisoned slot is rejected), `AllocatorCommonTest` sizes (31, 32, 34, 35 units), the codegen
  static_asserts; unit 3,192 / 3,192, codegen 476 / 476.

- **Phase 5 implemented, measured, reverted** (fe-opt-loop `hv2` / `ht`). `type alias Type id = Hashed (Node id)`
  with smart constructors `tLambdaS`/`tVar`/`tType`/`tRecord`/`tUnit`/`tTuple`/`tAlias` (fused natively),
  ~630 compiler sites and the tests migrated by `local-dev/hashed-bench/phase5/hashmig*.py` plus about a
  dozen hand edits (tuple cases, a cons pattern, `Just (Can.TVar _)`), TypeTable bucketing by `Hash.hash`
  (the stored hash) and `hashT` deleted. elm-tests 22,187 / 0; output a fixed point. **3 cold self-compiles,
  same session: 71.33 s vs 69.15 s (+3.2 %), max RSS +5.6 %**; allocation +0.03 %, minor GC +0.16 s, 209 k
  wrappers (5 MiB, mostly `TVar`, R7). The cost is hashing at every `Can.Type` construction (the names are
  short Strings, so each is CRC'd) plus the view reads: the same cost that made can-type-interning Phase 2
  +2.0 %. By 5.3 it is reverted; the migrated tree is kept in
  `local-dev/hashed-bench/phase5/compiler-phase5-cantype-hashed.tgz`. TypeTable keeps `hashT` and its
  hashing-rule exception. What would change the verdict: a cheaper short-String hash (4.2 / R6 note), or a
  client whose values are built far less often than they are compared or interned.
- **Phase 6 done.** `Hash` exposes only `Hashed`, `hashed`, `value` (docs.json updated); eco/system already
  hashed through the internal `FNV` (R8 was over-scoped: only doc comments named `Hash.hash`). The eco/system
  tests read hashes through `test/eco-system/src/TestHash.elm` (`hash`: the stored hash of a one-element
  `SeqSet`'s entry, via `Debug.toString`, for small values; `sameHash`: membership, any size); every
  numeric CHECK line is unchanged. `HashTypedTest`'s `viaKernel` now reaches the walker
  (`TestHash.hash (hashed x)`), closing the old "viaKernel tautological" note. `local-dev/hashed-bench`
  needs the pre-Phase-6 eco/system (README).

## 1. Goal

Typed hash-consing at the cost of a hand-written hash field:

- **Strong typing enforces the build pattern.** `type alias Type id = Hashed (Node id)` with every child a `Type`:
  a node can only be built through `Hash.hashed`, and nothing can store a wrong hash.
- **User code never sees a hash** (Phase 6).
- **The `Int`-field cost:** one extra word per hashed instance, plain instances unchanged, no wrapper object for
  objects that can carry a slot, `Hash.value` one AND.

Why (benchmark, 3M type builds and interns): an `Int` field 2.48-2.53 s; `Hashed` with a wrapper 3.09 s (2.93 s with
an inline chain). The rolled-back `plans/can-type-interning.md` Phase 2 (a public `Int` field) cost +2.0 % on a
self-compile and could not enforce the pattern (fe-opt-loop `ct2`).

## 2. Design

### 2.1 Two representations of `Hashed a`, told apart by the reference

- **View:** the object itself, flagged (`refcount` bit 14) with a trailing hash slot (one Int-kind word after
  `values[size]` and the K extension kind words), referenced by a word with the **view bit** (bit 53) set. The slot
  holds the value hash v5 of the object as it would be walked (never 0).
- **Wrapper:** today's `Tag_Hashed` object (HEAP_089), referenced by a plain word.

`Hash.value h`: a view → clear bit 53; a wrapper → load its value. `Hash.hash h`: a view → load the slot; a wrapper
→ load its hash. One well-predicted branch on bit 53.

### 2.2 Consistency without a type-wide rule

The walker decides by the reference: a word with the view bit is a `Hashed` (`kHashed`, then the stored hash: what
v5 already defines for a `Hashed`); a word without it is walked as a plain value, and the trailing slot is never
read (R4). So an object that has a slot but is reached as a plain T hashes exactly like an equal object without one,
and the hash definition does not change. `eqHelp`: a `Hashed` against a `Hashed`, in any mix of the two
representations, compares the hashes first, then the values (a view's value is the stripped word). A plain T never
looks at slots.

`Hashed` is opaque: compiled code touches one only through `Hash.value`, `Hash.hash`, `Hash.hashed` and `==`, so the
view bit never reaches a field projection. Generic runtime readers see it (§0.1).

(Rejected alternative: per type, decided for the whole program. If `T` is ever `Hashed T`, every `T` is flagged.
Every plain instance then pays the slot and the hash, it needs a whole-program analysis, and it does not extend to
kinds kernels build without a compositional hash.)

### 2.3 Which `Hash.hashed` gets which representation

| call | representation |
|---|---|
| `Hash.hashed (Ctor ...)`, constructor known at the call, constructor stored as a heap object (not bare-tagged, not nullary, not erased) | **view**, fused: one allocation with the slot, filled by the inline chain |
| `Hash.hashed v`, `v` a heap object already flagged | **view** of `v`: no allocation (set the bit) |
| `Hash.hashed s`, `s` a String with a HEAP_088 slot (32+ units, slices, ropes, views) | **view** of `s` (Phase 4) |
| anything else (an unflagged object built elsewhere, a bare tagged word such as `TVar`, a null-cons word such as `TUnit`, a constant, a primitive, a short String) | **wrapper** |

### 2.4 The hash a fused construction stores

C' (`local-dev/hashed-bench/cprime-Expr.patch`) builds it inline, reproducing the walker: `kTag` and the index for a
tagged word, `kCustom`, the constructor index, then each field with the item budget. A `Hashed` child is `kHashed`
plus its stored hash (now: the slot of a view or the hash of a wrapper). This plan adds an inline loop for a
`List` field (`kList`, each element with the item budget, `kListEnd`); Dict and other fields keep `eco.hash.walk`.

## 3. Phases

### Phase 1: runtime representation (C++ only; no codegen produces views yet)

**1.1 The slot flag and its size**
- **Where:** `runtime/src/allocator/Heap.hpp` (Header comment, constants), `AllocatorCommon.hpp`
  (`getObjectSizeFromHeader`), `GCStats.hpp` (`kCtorCensusIds`), `compiler/src/Compiler/GenerateMlir/CtorCensus.elm`
  (`maxId`).
- **Change:** `constexpr u32 kHashSlotFlag = 1u << 14` in `refcount`; `hasHashSlot(const Header*)`; `hashSlotPtr(obj)`
  = `values + size + K` for `Tag_Custom` and `Tag_Record`; `getObjectSizeFromHeader` adds 8 for those two tags when
  flagged. Census ids to 14 bits.
- **Test:** unit tests (`test/unit` allocator suite): size of flagged and unflagged Custom/Record with K = 0 and K > 0;
  a flagged object survives minor and major GC with its slot intact (copied by size).
- **Size:** S.

**1.2 The view bit**
- **Where:** `Heap.hpp` (`VIEW_BIT = 1ULL << 53`, `WORD_KEEP_MASK`, `retarget`, `isViewBits`, `stripView`), every
  site of §0.1.
- **Change:** `retarget` keeps `WORD_KEEP_MASK`. Walk the §0.1 list; for each site record in the commit which class
  it is (re-forms / reads tag / strips), and change the re-forming ones to keep the view bit. Update the `HPointer`
  comment: `padding` is 0 except bit 53 on a `Hashed` view.
- **Test:** a unit test that stores a view word in a Custom field and on the shadow stack, forces minor, parallel
  minor, major and concurrent-mark collections (the `requestMinor` and mid-GC scanner tricks of the GC-safety tests),
  and checks the word still has bit 53 and points at the moved object; HPointerLayoutTest learns the bit.
- **Traps:** every collector path (serial and parallel tenure, region evacuation, permanent space). The validate
  build (`build-validate`) must accept the bit.
- **Size:** M.

**1.3 The walker**
- **Where:** `ValueHash.cpp` (`Hasher::boxed`, `eco_hash_value`, `eco_hash_walk`).
- **Change:** before the word-tag step, a view word mixes `kHashed` then the slot, and returns; `eco_hash_value` of a
  view returns the slot (as it does a wrapper's hash). A plain word to a flagged object is walked as now.
- **Test:** value-hash identity tests: for a flagged object `o` with its slot set to `Hash.hash` of `o`, (a) the hash of
  a view equals the hash of a wrapper of `o`; (b) a record holding `o` plainly hashes like one holding an unflagged
  copy; (c) a record holding a view hashes like one holding a wrapper.
- **Size:** S.

**1.4 Equality**
- **Where:** `elm-kernel-cpp/src/core/Utils.cpp` (`eqHelp`, the `Tag_Hashed` case at `:620`).
- **Change:** if either side is a view, take both sides' `(hash, value word)` (view: slot and stripped word;
  wrapper: its fields), compare hashes, then the values. Two views of one object are equal at once (same word).
- **Test:** view == wrapper of equal values; view /= view of unequal values with equal and unequal hashes; plain T
  equality ignores slots.
- **Size:** S.

**1.5 Kernels and printing**
- **Where:** `system-kernel-cpp/src/eco-system/FNV/FNVExports.cpp` (`Eco_Kernel_FNV_hashed`, `Eco_Kernel_FNV_value`),
  `RuntimeExports.cpp:3585` and `:4312` (`Debug.toString`).
- **Change:** `FNV_hashed v`: a flagged heap object → its view; otherwise the wrapper as now. `FNV_value`: strip a
  view, else load. `Debug.toString`: a view prints as its object.
- **Test:** `test/elm` E2E: `Debug.toString (Hash.hashed x)` prints as `x` for both representations.
- **Size:** S.

### Phase 2: codegen produces and reads views

**2.1 Fused construction**
- **Where:** `compiler/src/Compiler/GenerateMlir/Expr.elm` (the `( "FNV", "hashed", ... )` case and `inlineCtorHash`
  from C'); `runtime/src/codegen/EcoOps.cpp` / `Passes/EcoToLLVMHeap.cpp` (`eco.construct.custom`).
- **Change:** `eco.construct.custom` gains an optional `hash` operand: when present it allocates 8 more bytes, sets
  `kHashSlotFlag`, stores the hash after the kind words, and the result is followed by a new `eco.hashed.view` op
  (lowered like `eco.tag_word`: `getelementptr i8, v, 1 << 53`). `Hash.hashed (Ctor ...)` with a heap-object
  constructor emits the C' chain (extended by 2.2) and that construct; other `Hash.hashed` calls stay kernel calls.
- **Test:** codegen tests (`test/codegen`) for the op's lowering; E2E: a hashed constructor's hash equals
  `Hash.hash (Hash.value h)` (the benchmark's `C check` as a test), across tagged indexes 0 and non-0 and a constructor
  with unboxed Int fields.
- **Size:** M.

**2.2 Inline List loop in the chain**
- **Where:** `Expr.elm` (`inlineCtorHash`).
- **Change:** a `List (Hashed x)` or `List prim` field: an `scf.while` over the cons cells (and `ConsChunk` runs,
  through the existing list-cursor ops) mixing `kList`, each element with the item budget, `kListEnd`, exactly as
  `Hasher` does (`ValueHash.cpp:413-419`).
- **Test:** the identity test of 2.1 on constructors with 0, 1 and 300 list elements (past the item budget).
- **Size:** M.

**2.3 Reads**
- **Where:** `runtime/src/codegen/Passes/EcoToLLVMArith.cpp` (`loadHashedField`, `eco.hashed.value`, `eco.hash` and
  `eco.hash.mix` kind `hashed`).
- **Change:** branch on bit 53: a view strips the bit (`llvm.ptrmask`, as `eco.untag` does) for `value`, and for the
  hash reads the header and loads the slot at `16 + 8 × (size + K)` through the forwarding check; a wrapper keeps
  offsets 8 and 16.
- **Test:** codegen tests; E2E over both representations.
- **Size:** S-M.

**Gate G1 (benchmark):** `local-dev/hashed-bench` variant C built by the new compiler against B2 (the `Int` field
with `Hash.hash`). Go on if C is within ~5 % of B2; otherwise stop and record where the time goes.

### Phase 3: records (optional, same machinery)

`Hash.hashed { ... }` of a record literal: the same flag and slot (`Tag_Record`, R4 covers its size), the chain with
the `kRecord` marker. Size S. Skip unless a client needs it.

### Phase 4: Strings

- **4.1** `FNV_hashed s` for a String with a HEAP_088 slot: fill the slot if 0 (`rawFill`), return a view.
  `Hash.hash` of a String view: `finish(mix(mix(basis, kString), hashFromRaw(raw, n)))`, computed from the slot and
  the length (R5); the inline reader (2.3) gains that case.
- **4.2 (decision for later):** short Strings (< 32 units) have no slot; they take the wrapper unless a separate change
  gives every String a slot (+8 B per short String) or only hashed ones (a builder change in the String kernels).
- **Test:** identity and equality tests as in 1.3 and 1.4 for Strings of 31, 32 and 10,000 units and a rope.
- **Size:** S (4.1).

### Phase 5: client, `Can.Type`

- **5.1** `type alias Type id = Hashed (Node id)`; smart constructors are `Hash.hashed (Ctor ...)`; ~600 sites migrated
  by the stock `elm make --report=json` loop used for `can-type-interning` Phase 2 (`case Hash.value t of`).
- **5.2** TypeTable keys a `HashedDict (Type Name) Int` (or keeps `Data.HashMap` with `Hash.hash`), `hashT` and its
  hashing-rule exception deleted.
- **5.3 Measure** against fe-opt-loop `ct14`; count wrapper allocations from `TVar` and `TUnit` leaves (R7). Revert
  5.1-5.2 if not at least flat.
- **Size:** L (mechanical).

### Phase 6: hide `Hash.hash` (API change)

eco/system's `Kv`, `SeqDict`, `SeqSet`, `HashedDict`, `HashedSet` call `Eco.Kernel.FNV.hash` directly; `Hash` stops
exposing `hash`; migrate `examples/benchmarks`, the eco/system tests and `local-dev` users; update the docs. Size M.

## 4. Invariants

- **HEAP_089** rewritten: a `Hashed` is a view (flagged object, view bit) or a wrapper; who creates each; the slot
  holds the v5 hash of the object as walked; views exist only for heap objects that are not bare-tagged.
- **New heap rule:** `refcount` bit 14 on `Tag_Custom`/`Tag_Record` flags a trailing Int-kind hash slot after the
  extension kind words, counted by `getObjectSizeFromHeader`, written once before publication.
- **`HPointer`:** bit 53 is the view bit, only on a word referencing a flagged object through a `Hashed`; kept by
  every collector (`WORD_KEEP_MASK`); a FORBID row: no compiled code reads a field through a view word.
- The census note in `GCStats.hpp` and the constructor-census docs: 14-bit ids.

## 5. Measurement and gates

- Unit tests and targeted E2E per step; `--target full` after each phase; G1 after Phase 2; fe-opt-loop entries for
  Phase 5; the full gate (wipe, `full`, `elm-tests`, `bootstrap`, `run-aot-e2e`, `stress`, and the validate build's
  unit and GC-pressure suites, since the GC changes) at plan end.

## 6. Risks

- A missed §0.1 site that re-forms a word drops the view bit silently: the next `Hash.value` then treats a view as a
  wrapper and reads garbage. Step 1.2's GC test must cover every collector path; add a debug assertion in
  `Eco_Kernel_FNV_value`'s view branch that the object is flagged.
- If wrapper fallbacks dominate a client (`TVar`, `TUnit` in `Can.Type`), the saving shrinks; 5.3 counts them.
- Short-String hashing stays the largest single cost of building hashes (benchmark and Phase 2 profile); Phase 4.2
  or a cheaper short-String hash is the follow-up.

## 7. Out of scope

- Lists as views (R6: `Cons`/`ConsChunk` fixed sizes, kernel allocation); tuples and arrays.
- An inline Dict loop (R10).
- The unboxed two-word design (`plans/hashed-unboxed-pair.md`).
