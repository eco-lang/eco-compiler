# Three order-dependence blockers to incremental builds: research, 2026-12-21

Scope: string-literal globals (1), JIT unit plan, data slices and cache keys (2), AbiCloning representative and the other order-dependent
choices after mono (3), plus `__eco_init_globals` (a) and front-end emission order (b). Nothing under `/work` was changed. Scratch is in
`/tmp/stable-ids/research/` (`e1/`: probe, builds, dumps, JIT caches and reports; `selfplan/`: unit plan of the self-compile).

Paths: `R/` = `runtime/src/codegen/`, `J/` = `runtime/src/jit/`, `C/` = `compiler/src/Compiler/`.
Tags: **[RUN]** shown by running code in this session; **[RUN-prev]** shown by the earlier measurement (`meas/RESULTS.md` Part B);
**[V]** read in the code; **[I]** inferred.

## Summary

| Issue | Verdict | Verified how | Fix | Size |
|---|---|---|---|---|
| 1. `__eco_str_N`, `__eco_str_case_<id>_<i>` | blocker; the only counter-named native globals left (plus `__eco_typestr_N` in table mode) | RUN-prev (H1); V for producers/consumers; RUN for dedup numbers (6,945 distinct of 18,249) | content-hash names `__eco_str_<xxh3_128>`, shared by literals and case patterns, deduplicated; `linkonce_odr`+comdat later | ~60 lines |
| 2. JIT slices / unit plan | blocker (slices); degrades (plan: cap eviction, first claimer, module-order digest) | RUN-prev (H2); **RUN** cap eviction and module-order digest miss in the E1 probe; RUN self-compile plan: 94 % singleton units | hash-bucket slices; canonical (name-sorted) unit modules; one function per unit (existing knob) or sole-caller trees | ~60 + 10 + 1 |
| 3. AbiCloning rep | **confirmed by running**: a new user, and also a pure reorder of two calls in one function, flips `_fast_evaluator` in 2 untouched HOF specs | RUN | least (owner symbol, ordinal); then a member-named alias so sites never change | ~25 / ~60 |
| 3. sweep | 18 rows; 6 new (N1–N6) from the sub-agent, none triggered by running | V / I | see 3.4 | |
| (a) `__eco_init_globals` | unit 0 declares `__eco_type_roots` as `[N x ptr]` | V + RUN-prev | declare arrays as `[0 x T]` in unit modules | ~6 |
| (b) emission order | still SpecId; feeds module-order consumers; not purely cosmetic (RUN: `useC1` miss) | V + RUN | sort nodes by symbol (~15) after the backend is order-free | ~15 |

Compiler: `eco-sid-t3` with `--config` type descriptors on (plus an inline whitelist for the E1 probe, see 3.3). Backend: `ecoc`, `eco-run`
from `/work/build/runtime/src/codegen/`.

---------------------------------------------------------------------------------------------------------------------------------------

## 1. String-literal globals `__eco_str_N` and `__eco_str_case_<id>_<i>`

### 1.1 Mechanism

| What | Where |
|---|---|
| Counter, advanced once per non-empty `eco.string_literal` op, in demand order (functions in module order, ops in post-order) | `R/Passes/EcoToLLVMTypes.cpp:241-303` (`preMaterializeStringLiterals`; `index = runtime.stringLiteralCounter++` at :251); counter field `R/Passes/EcoToLLVMInternal.h:716`, op→N map `:771` |
| Demand order | `R/Passes/EcoToLLVM.cpp:153-173` (`collectPreMatDemand`: one post-order walk per function, functions in module order), driven at `:503-530` |
| Use site: `llvm.mlir.addressof @__eco_str_N` + call `eco_alloc_string_literal[_utf8](addr, len)` | `R/Passes/EcoToLLVMTypes.cpp:161-219` (`StringLiteralOpLowering`, name built at :196) |
| String-case pattern globals, a SECOND counter (`caseCounter`, local to the function, per string `eco.case` in demand order), one global per non-empty pattern | `R/Passes/EcoToLLVMControlFlow.cpp:1338-1408`; use site `:590-640` (name built at :616) |
| Literal cache slot `__eco_strlit$<global name>` (mutable i64, zero) per global whose name starts with `__eco_str_` — this INCLUDES the case globals (`__eco_str_case_…` has the prefix) | `R/Passes/EcoToLLVMGlobals.cpp:1437-1489` (`materializeStringLiteralSlots`, called `R/Passes/EcoToLLVM.cpp:738`) |
| Call-site rewrite to load-slot / `eco_string_literal[_utf8]_fill` | `R/Passes/EcoToLLVMGlobals.cpp:1491-1550` (called `EcoToLLVM.cpp:774`) |
| Rooting: slots are excluded from `__eco_init_globals` (they only ever hold PermanentSpace words) | `R/Passes/EcoToLLVMGlobals.cpp:610-617` |
| JIT: every global definition lives in the data unit; code units get `external hidden` declarations (type kept) | `R/EcoSplit.cpp:637-655` (role 3), `R/EcoUnitLowering.cpp:224-291` |
| AOT: a literal global goes to the partition of its first referrer in module order, internal → external hidden in partitions | `R/EcoSplit.cpp:768-784`, `R/EcoBackend.cpp:871-893, 5737-5747` |
| JVM: no global; per-class static fields `$s<k>`, deduplicated by text, numbered in first use order within the class | `R/jvm/EcoToJvmFunction.h:66-79`, `R/jvm/EcoToJvmHeap.cpp:90-148` |

Deduplication today: **none** on the native side (one global and one slot per op; `stringLiteralIndexForOp` is keyed by `Operation*`).
At run time `eco_alloc_string_literal*` interns by the **address** of the global (`runtime/src/allocator/RuntimeExports.cpp:884-930`,
`RuntimeExports.h:444-473`), so two globals with equal text give two PermanentSpace Strings.

What the global holds: only the literal's bytes. ASCII → `[n x i8]` of the UTF-8 bytes; otherwise `[n x u16]` of `utf8ToUtf16` units.
The String object (header, length, hash slot, literal-slot mark, UTF-8 leaf vs UTF-16 per `utf8_strings_enabled`) is built at run time from
(bytes, length) by the allocator. So **the global's type and initializer are a pure function of the literal text**; nothing else (no header
bits, no hash, no config) is baked in. [V]

Front end: `C/GenerateMlir/Ops.elm:861-867` emits `eco.string_literal` with only a `value` attribute. No per-literal name or id exists, and
none is needed: the content is the identity.

Other backend-minted globals and helpers (every `GlobalOp::create`/`LLVMFuncOp::create`/`new GlobalVariable` in `R/Passes`, `R/EcoBackend.cpp`,
`R/EcoSplit.cpp`, plus every `"__eco_…" +` construction) [V]:

| Kind | Name | Order-dependent? |
|---|---|---|
| String literals / case patterns | `__eco_str_N`, `__eco_str_case_<id>_<i>`, slots `__eco_strlit$…` | **yes** (the only counters) |
| Type-table field strings (descriptors OFF only) | `__eco_typestr_<i>` (`EcoToLLVMGlobals.cpp:239`), index into the one table | yes, but only in table mode; gone with `names.typeDescs` on |
| Eval layouts | `__eco_eval_layout_r<k>_<kinds…>_<n>` or FNV of kinds (`EcoToLLVMClosures.cpp:2016-2034`) | no (content) |
| Closure wrappers, sat entries, evaluator descriptors | `__closure_wrapper_typed_<target>…`, `__closure_sat_<target>_n<k>…`, `__eco_evaldesc_<wrapper>` | no (target name) |
| List-append helpers | `__eco_list_append_k<kind>` (`EcoSpanTemplate.cpp:1997`) | no |
| CAF slots, type descriptors, roots | `__eco_caf$<sym>`, `__eco_type_<13hex>_<13hex>`, `__eco_type_roots` | no (but see item (a)) |
| Unit counters, slots, stubs | `__eco_count.<owned[0]>`, `__eco_slot.<name>` | no (owner) |
| Census tables (`__eco_census_counts`, private, census mode only) | `EcoBackend.cpp:362` | per-object, diagnostic |
| Float/Int constants, ctor constants, static closures/PAPs, jump/switch tables | none: immediates, embedded `HPointer` constants, `eco_alloc_closure` interned by function pointer at run time, LLVM-local `.LJTI` labels | n/a |
| JVM | `~n<index>`, `eq$<rank>`, `$s<k>`, `$lits<j>`, `~lt<n>` (audit G1/G2) | yes, per class; class membership positional |

So H1 is the only counter-named family left in native output with descriptors on.

### 1.2 Evidence and blast radius

| | |
|---|---|
| Confirmed | [RUN-prev] `meas/RESULTS.md` B1/B2(a)/(b1): one added literal renames every later literal; 51 of 57 literal-bearing functions in the probe change only in `__eco_str_N`; 51 JIT code-unit misses + every data slice. |
| Self-compile fan-in | [RUN] from `/tmp/stable-ids/bin/loc-s3-before.txt`: 17,667 non-empty literal ops in 2,495 functions (audit), only **6,880 distinct texts**; 105 string cases with 582 pattern globals over 270 distinct patterns, 205 of which are also literal texts. Distinct over both: **6,945**. |
| Today's cost of no dedup | 18,249 string globals + 18,249 slots, where 6,945 + 6,945 would do (−22.6k data symbols, of ~68k in the descs executable: `nm` of `meas/a2/descs.nm` has 68,037 data symbols). |
| Worst case per edit | A literal added in the first literal-bearing function renames all ~18k globals: up to 2,495 code units miss plus every data slice. |

### 1.3 Fix

**Name every string global by its content; deduplicate by that name; drop both counters.**

- Format: `__eco_str_<h>` where `<h>` = 32 lowercase hex digits of `llvm::xxh3_128bits` over the literal's UTF-8 `value` bytes
  (exactly what the op carries; the ASCII/UTF-16 choice is a function of those bytes, so it need not be hashed separately).
  Slot stays `__eco_strlit$__eco_str_<h>`. 128 bits makes a clash practically impossible (birthday bound ~10^-29 at 10^5 literals);
  still check: the creation map holds name → text, and a different text under an existing name is a hard error
  (`"string literal hash clash"`), like `StableNames.checkUnique`. Do not probe (`_1`, `_2`): a probe is order-dependent again.
  (Alternative to stay with one hash family: two 52-bit lanes as for type descriptors, `__eco_str_<13hex>_<13hex>`. Either is fine.)
- Case patterns use the **same** function and the same globals (`__eco_str_case_*` disappears). A pattern `"foo"` and a literal `"foo"`
  then share one global, one slot and one interned String. 205 of 270 patterns are also literals on the self-compile.
- Where computed: one helper `std::string stringGlobalName(StringRef utf8)` in `EcoToLLVMRuntime.cpp` (beside `utf8ToUtf16`), declared in
  `EcoToLLVMInternal.h`.
- Pre-materialization (still serial, still before the frozen Stage 2): `preMaterializeStringLiterals` and `preMaterializeStringCases` create the
  global only if `runtime.stringGlobals` (new `llvm::StringMap<StringRef>` name → text) lacks the name; the pattern code recomputes the name from
  the op's text (pure, safe in parallel), so `stringLiteralCounter`, `stringLiteralIndexForOp`, `caseIdForOp` and `caseCounter` are deleted.
  The globals are still pushed to the module front in first-demand order; position no longer matters once 2.5's canonical unit order lands.
- Linkage now: keep `Internal` (one module). For separately compiled units later: `linkonce_odr` + `comdat any` (ELF/COFF; weak on Mach-O),
  `hidden`, for both the bytes global and the slot. Equal names then mean equal content (ODR holds by construction), the linker keeps one, and
  the slot is shared, so the per-address interning keeps working. This needs the same EcoReachability amendment CGEN_115 already
  anticipates for descriptors (it internalizes/rejects hidden reached definitions today) and JITLink weak-definition handling in the engine
  (today exactly one data unit defines every global, so no duplicate ever reaches the linker).

| File / function | Change | Size |
|---|---|---|
| `R/Passes/EcoToLLVMRuntime.cpp` + `EcoToLLVMInternal.h` | `stringGlobalName`, `runtime.stringGlobals`; remove counter and op maps | ~25 lines |
| `R/Passes/EcoToLLVMTypes.cpp:161-303` | pattern: name from text; premat: create-if-absent | ~−15/+10 |
| `R/Passes/EcoToLLVMControlFlow.cpp:590-640, 1338-1408` | same for patterns; delete `caseCounter`/`caseIdForOp` | ~−25/+10 |
| `R/Passes/EcoToLLVMGlobals.cpp:1437-1489` | unchanged (prefix test still holds); comment only | 0 |
| JVM | nothing (per-class; fix belongs to G1) | 0 |
| Total | | **~60 lines net, one day** |

### 1.4 Tests

1. `test/codegen/string_literal_names.mlir` (FileCheck, `ecoc --emit=mlir-llvm`): two functions with literals `"a"`, `"héllo"`, `"a"` and a string
   `case` on `"a"`, `""`, `"zz"`: CHECK exactly one `@__eco_str_<32 hex>` per distinct text, both `"a"` uses (literal and pattern) address the same
   global, `[1 x i8]` vs `[5 x i16]` element types, one `__eco_strlit$` slot per global, no `__eco_str_case_`.
2. Locality (gtest beside `test/jit/EcoUnitDigestTest.cpp`): lower module M and M' = M plus one literal in the first function; assert
   `unitContentDigest` of every other code unit is equal.
3. Clash path: a unit test of the create-if-absent helper with an injected colliding name → error, not a probe.
4. Runtime: an E2E program comparing `==` of the same literal from two modules and a pattern/literal pair (identity is not observable in Elm,
   so this only guards the interning and slot path; ECO_STRLIT_CACHE=0 and =1).

### 1.5 Invariant (new row, e.g. `CGEN_116`)

> STRING GLOBALS ARE NAMED BY CONTENT. Every non-empty string literal and string-case pattern lowers to the global `__eco_str_<h>`, `<h>` the
> 128-bit xxh3 of its UTF-8 bytes in 32 hex digits, `[n x i8]` for ASCII text and `[n x u16]` (utf8ToUtf16) otherwise, with the slot
> `__eco_strlit$__eco_str_<h>`. Equal texts share one global and one slot in a module; a different text under an existing name is a lowering
> error. No string global name depends on the order of ops, functions or modules (NAME_001 extended to backend-minted data).

### 1.6 Effect on the JIT unit key and risks

- A code unit's digest prints `addressof @__eco_str_<h>` and its hidden declaration `[n x i8]`: both depend only on its own literals. Adding a
  literal elsewhere changes no other code unit, and adds a global to **one** data slice once 2.5 lands (none if the text already exists).
- Risks: (i) ~16 more bytes per name in symbol tables (offset by −22.6k symbols); (ii) `ConstantMerge`/`unnamed_addr` are not involved (globals
  are not `unnamed_addr`); (iii) cross-module dedup changes which address interns a text: harmless, String identity is unobservable;
  (iv) `__eco_str_` prefix tests in `materializeStringLiteralSlots`/`rewriteStringLiteralCallSitesFast` keep working.

---------------------------------------------------------------------------------------------------------------------------------------

## 2. JIT unit plan, data slices, cache keys; AOT partitions

### 2.1 What a cache entry's key covers [V]

`key = BLAKE3(engine digest, kind, content digest, request lines)` (`J/EcoRunCache.cpp:1438-1453`, `J/EcoLazyEngine.cpp:706-750`):

| Part | Covers | Where |
|---|---|---|
| engine digest | build ID + keyed settings/env | `J/EcoRunCache.cpp`, `J/EcoRunCacheEnv.def` |
| kind | code unit vs data unit | |
| content digest | the **whole unit module** printed in generic form, debug info on, never elided: owned bodies, import copies, every declaration with all its attributes and types, module flags, **in module order** | `J/EcoUnitDigest.cpp:110-127` |
| request lines | `moduleName` (`eco-unit-<head>` / `eco-data.<k>`), `owned` **in member order**, body prefix, counting, `optLevel`, `flavour`, `unitMaxOps`, `functionSections`, `dataSliceGlobals`, `jitInlineTls` | `J/EcoUnitLoweringKey.cpp:110-160` |

Unit module construction: `cloneUnitModule` (`R/EcoSplit.cpp:1078-1140`): owned members, import closure (`$cap` bodies when the prepass runs,
leaf bodies ≤ `leafMaxOps` above -O0), declarations of everything they name, then `members` **sorted by node index = source module order**
(`:1125`) and built by `buildModuleFromRoles` (`:580-704`), which copies attributes into declarations and keeps the global's type on a global
declaration (`:648-652`).

### 2.2 How code units are cut [V]

`buildUnitPlan` (`R/EcoUnitPlan.cpp:335-452`, header `EcoUnitPlan.h:1-24`):
1. Heads: DFS pre-order over all direct calls from `__eco_init_globals`, then `eco_main`, then every other function by name.
2. For each unplaced head in that order: a unit = head + certain callees (post-dominating blocks, Julia's rule) taken **breadth first, first come**,
   while `ops ≤ maxOps` (`kDefaultUnitMaxOps = 1024`, `EcoUnitPlan.h:85`; `ECO_JIT_UNIT_MAX_OPS`, 0/1 = one function per unit).
3. Unit 0 = `__eco_init_globals`, unit 1 = `main`.

Shared closure wrappers/sat entries are ordinary functions here: they become members of whichever head's BFS reaches them first, or their own head.

Self-compile plan [RUN] (`selfplan/plan.txt`, `ecoc --emit=unit-plan sid-t3-td.mlir`, 20 s, 2.5 GB): **74,349 units for 82,722 functions;
70,079 (94 %) are singletons**; 2,600 have 2 members, 862 have 3, 82 have ≥10; 751 units sit at ≥900 ops (near the cap).

What an unrelated edit does to membership:

| Cause | Effect | Evidence |
|---|---|---|
| Cap eviction: a member grows (or the head's unit takes a new certain callee) | a later-in-BFS member no longer fits and becomes its own head; units of OTHER heads then claim what it used to hold | **[RUN]** E1 probe: `Main_report` grew; `__eco_list_append_k1` (807 ops, untouched) was evicted from unit 10 to its own unit and missed; `useB1`, `useB2` (untouched, own units before) were absorbed into unit 10 (`e1/out/plan-base.txt` vs `plan-edit.txt`) |
| First claimer: a new certain call from a head earlier in DFS order | steals a callee from its old unit; the old unit's key changes although its source did not | [V] mechanism |
| DFS head order | changes only who claims first; with the singleton majority the effect is small | [V] |
| Module order inside a unit (C1) | the digest prints declarations in source-module order; a SpecId reshuffle that moves a function relative to its callees changes the digest with identical content | **[RUN]** E1 probe at one function per unit: `UsersC_useC1` (text identical at FE and LL) missed because it moved from before to after `Lib_sumMap`/`Lib_applyAll` in module order; `UsersB_useB1`, same shape, did not move and hit |

### 2.3 Data slices [V], H2 [RUN-prev]

`buildDataUnitModuleFor` (`R/EcoUnitLowering.cpp:245-291`): clone all globals, then keep definitions with index in `[part*2000, part*2000+2000)`
in module order, the rest become hidden declarations. Slices only with JITLink (`J/EcoProgramLoader.cpp:81-86`, `J/EcoJITLink.h:68`,
default on Linux x86-64 only: `J/EcoJITLink.cpp:330-336`); with RuntimeDyld (macOS, Windows, aarch64) the data unit is **one** entry and any
global change misses all of it. Each slice is its own entry (`J/EcoLazyEngine.cpp:796-850`), keyed with `moduleName = eco-data.<k>`.
Global order in the LL module: eval layouts, string globals, CAFs, descriptors, roots, slots (`meas` B2), so one new literal or type shifts every
later boundary: [RUN-prev] b2, slice 1 missed with none of its globals changed. Self-compile: ~68k data definitions → ~34 slices, all of which
miss after an early insertion.

### 2.4 `__eco_init_globals` and the type roots: see item (a) below.

### 2.5 Proposed design: membership as a pure function of stable names

**Data slices: hash buckets.** Slice of a global definition = top `b` bits of `xxh3_64(symbol)`; `B = 2^b` chosen from a size class with
hysteresis, e.g. `b = max(0, ceil(log2(defs / 1000)))` recomputed only when `defs` leaves `[B*500, B*2000]`. Within a slice, sort by name.

| | position slices (today) | hash buckets |
|---|---|---|
| add/remove one global | every later slice | its one bucket |
| slice size | exactly 2,000 | ~1,000 average, binomial spread (max ≈ 1.2× mean at B=64) |
| change of B | n/a | everything once, rare (factor-4 hysteresis) |
| cross-slice references | declarations | same |

Also slice under RuntimeDyld if its cross-object resolution allows (one object today; check why `dataSliceGlobals` needs JITLink, `EcoProgramLoader.cpp:81`).

**Code units: three options.**

| | A. one function per unit (`unitMaxOps = 1` default) | B. sole-caller trees | C. owner-module or hash buckets |
|---|---|---|---|
| Rule | unit = function | g joins f's unit iff f is g's only direct caller, the call is certain, g's address is not taken; trees cut under the cap by (ops desc, name) over each tree alone | unit = (owner module) or hash bucket |
| Units (self-compile) | 82,722 (+11 % over today's 74,349) | ≈ today's or fewer [I] | few |
| Depends on | the function alone | f's body and g's in-degree (like D1's solo stamp, which uses the same fact) | module / bucket contents |
| Unrelated edit moves members | never | only when a NEW caller of g appears (then g's tree changes: one unit) | any edit in the module/bucket recompiles all of it |
| Intra-unit direct calls | none (stubs or slots; leaf/`$cap` import copies still inline) | kept for sole callees | kept |
| Cache granularity | finest | fine | coarse (poor: library specs owned by library modules are created by user edits) |

Recommendation: **A now** (it is an existing knob, `CGEN_106` "0 or 1 = one function per unit"; only 8.4k more units), measure per-unit overhead
(not measured here: link time per object, slab fragmentation, stub calls on hot paths, which tiering re-lowers anyway), and move to **B** if
the overhead matters. Not C.

Whatever the plan: **canonical unit module order** (fixes C1): in `cloneUnitModule` sort `members` by symbol name (owned first by name, then
copies, then declarations) instead of node index (`R/EcoSplit.cpp:1125`), or print the digest from a name-sorted copy. ~10 lines. The
object then also stops depending on module order. Also sort `owned` in the request key by name, or define member order as name order.

**AOT partitions (B2; there is no AOT object cache yet, so not urgent).** Today: LPT bin packing over all functions with SOLO_BIG
(`R/EcoSplit.cpp:733-767`), N = `min(4*cores, defined/128)` (`R/EcoBackend.cpp:1077-1110`, machine-dependent), globals to the partition of the
first referrer in module order (`:768-784`), descriptors pinned to 0. Any edit reshuffles nearly every partition. For stability: N from a
size class only (no core count), partition = hash bucket of the JIT unit's head symbol, SOLO_BIG functions alone in a partition keyed by name,
globals by the same hash as their data slice. Then a partition's object is a function of its members and the cache key is its module digest.
Cross-function IPO inside a partition (D6) stays: the key covers the whole partition.

| File / function | Change | Size |
|---|---|---|
| `R/EcoUnitLowering.cpp:245-291` (`buildDataUnitModuleFor`) | bucket by hash; sort | ~30 |
| `J/EcoLazyEngine.cpp:796-850` (`produceDataSlices`) | slice count = B; skip empty buckets | ~15 |
| `J/EcoUnitLoweringKey.cpp:110-120` | key `dataSliceBuckets` instead of `dataSliceGlobals` | ~5 |
| `R/EcoSplit.cpp:1124-1128` (`cloneUnitModule`) | name order | ~10 |
| `R/EcoUnitPlan.cpp:335-452` | option A: default cap 1 (or B: ~80 lines) | 1 / ~80 |
| `R/EcoSplit.cpp:723-784`, `R/EcoBackend.cpp:1077-1110` | AOT hash partitions (later) | ~60 |

### 2.6 Tests

1. `test/jit`: a module with 5,000 generated globals; add one global; assert exactly one data-slice digest changes (and all slices hit with
   `ECO_RUN_CACHE_REPORT`).
2. `test/codegen/unit_plan_*.mlir`: for option B, a callee gaining a second caller leaves only its old and new units changed; a callee
   growing past the cap changes only its own tree's unit.
3. Digest canonical order: build two modules that differ only in function order; every unit digest is equal (the E1 `useC1` case).
4. Regression: the E1 probe in `research/e1` as an E2E script: after the edit, misses = edited/new units + data slice(s) only.

### 2.7 Invariant wording

Amend CGEN_106: "… A unit's members and its unit module depend only on the stable symbols and bodies of the functions it holds and of the
symbols they reference, never on module order or on the order in which heads are visited: members and declarations are in symbol order
… Data definitions are in `2^b` slices by the top bits of xxh3_64 of the symbol, `b` from the definition count's size class …"

### 2.8 Risks

Per-object overhead with 82k units (A) is unmeasured; hash slices are less even than 2,000-per-slice (JITLink cost is superlinear in
defined symbols with assertions, the reason for slicing); option B reintroduces a count-based fact (in-degree 1) shared with D1.

---------------------------------------------------------------------------------------------------------------------------------------

## 3. AbiCloning representative and other order-dependent choices

### 3.1 When a representative is shared, and how it reaches names [V]

- `collectInstances` walks `nodes` in SpecId order (`C/MonoOpt/AbiCloning.elm:310-327`); every closure is filed under its member
  (`lssMember`, else source lambda id) and its signature bucket (`insertInstance` :550-573); `joinGroup` (:575-633) appends a later instance
  to the first group with the same layout, so `rep` = **the first instance in SpecId order**.
- A group has ≥2 instances when the same member's code exists in several places in the graph after mono: inlined copies (post-mono
  `InlineSimplify` copies a callee's body with fresh lambda ids but the same `lssMember`, `C/MonoOpt/InlineSimplify.elm` module doc) of any
  inline candidate containing a lambda (within `postMonoThreshold` 10, hof-admitted ≤25, or whitelisted: the default whitelist includes
  `Bytes.Decode.map/map2…/andThen`, `Bytes.Encode.sequence`, …, `InlineSimplify.elm:1078-1120`), plus the original if its spec survives.
- Stamping: `Stamp g.rep` etc. (`:2899-2913, 2942-2950, 3035-3044, 3081-3090`) write `fastEvaluator = Just rep.lambdaId` and
  `fastEvaluatorSpec = rep.topLevelSpec` (:2058-2152). Code generation maps the uid to `<ownerSym>_lambda_<k>` (NAME_001 (3)) or the spec
  symbol and emits `_fast_evaluator = @…` on the site; `R/Passes/EcoToLLVMClosures.cpp` lowers it to a direct call/addressof of that symbol.
  So every singleton site of the member, in every function, names the rep's owner.
- The rep flips when (i) a new instance lands at a smaller SpecId, or (ii) **existing instances change relative SpecId order** (SpecIds are
  discovery order), or (iii) the rep's owner disappears.

### 3.2 Experiment [RUN]

Probe (`research/e1/gen/gen.py`): `Lib.runAll n xs = applyAll (\x -> x * n + 77) xs`, `Lib.sumAll` likewise with `sumMap` (two
non-tail-recursive HOFs, so no loopification); users `UsersB.useB1/useB2`, `UsersC.useC1` call `Lib.runAll`/`Lib.sumAll`; `Main.report`
concatenates `UsersB.run ++ UsersC.run`. `runAll`/`sumAll` are inlined via `inline.whitelist` (`e1/cfg-wl.json`, the mechanism the default
whitelist uses for `Bytes.Decode.*`; without it the cost model kept them as calls and there was one instance). Type descriptors on.

| Run | Edit | Rep at `Lib_applyAll`/`Lib_sumMap` | FE funcs changed (of 94) | LL funcs changed (of 83) | JIT code misses (default plan) | JIT misses (`ECO_JIT_UNIT_MAX_OPS=1`) |
|---|---|---|---|---|---|---|
| base | — | `UsersC_useC1_$_…_lambda_0/1$cap` | — | — | — | — |
| edit | new module `UsersA.useA0` (same `Lib.runAll` use), referenced **last** in `report` (the worklist gives it the smallest SpecId among the holders) | **`UsersA_useA0_$_…_lambda_0/1$cap`** | 3: `Main_report` (edited) + **`Lib_applyAll`, `Lib_sumMap`** (only the `_fast_evaluator` symbol differs) + 3 new | 3 + 7 new (same two Lib bodies: `addressof @UsersA_useA0_…$cap`) | 10/70: 6 new, unit of `Main_report`, **`Lib_applyAll`, `Lib_sumMap`**, `__eco_list_append_k1` (cap eviction, 2.2) | 11/90: 7 new, `Main_report`, **`Lib_applyAll`, `Lib_sumMap`**, `UsersC_useC1` (module-order digest, 2.2) |
| edit2 | **no new code**: only swap `UsersB.run 3 ++ UsersC.run 3` to `UsersC.run 3 ++ UsersB.run 3` in `report` | **`UsersB_useB1_$_…_lambda_0/1$cap`** | `Main_report` + **`Lib_applyAll`, `Lib_sumMap`** | (not run) | (not run) | (not run) |

So E1 is real, and stronger than the audit stated: a pure reordering in one function, adding no instance, flips the rep. Here the blast is
the 2 HOF specs holding singleton sites of the member; on the self-compile the fan-in per rep is up to 82 sites for one lambda rep
(`audit-scratch/fe.txt`: `KernelAbi_kernelInstanceSymbol…lambda_0$cap` 82, `Prune_pruneUnreachableSpecs…lambda_4$cap` 40, …), 36,888 stamps
over 15,535 targets in 16,193 functions in total. Why the measurement's edit (c) did not trigger: its lambda was written inline at the call of
`List.map`, so each holder had its own member (no copy), and `List.map` was specialized per lambda; no group had two instances.

### 3.3 Fix for E1

1. **Order-free election** (small): `rep` = the instance with the least key `(symbolOf registry ownerSpec, closure ordinal within the owner in
   the same fold order Backend uses)`; `topLevelSpec` instances key by their spec symbol. `collectNode` already knows `specId`; pass
   `StableNames.symbolOf registry` into `collectInstances` and compute the ordinal in `collectGo` per node. `joinGroup` keeps the minimum
   instead of the first and recomputes `repFp` when the rep changes (fingerprint equality is an equivalence, so unanimity is unaffected).
   ~25 lines in `AbiCloning.elm:310-633`. Edit2 no longer flips; edit flips only if `useA0`'s symbol is the least (probability 1/(k+1) for a
   new sharer among k).
2. **Member-named target** (removes the remaining flip from every site): stamp a symbol derived from the member and layout,
   `<memberToken>_fe<layoutHash>` (NAME_001 member token, `MemberNames.memberToken`), and emit it once as `llvm.mlir.alias` (or a tail-calling
   forwarder) to the elected rep, in the rep's owner unit. A rep change then changes one alias (two units: old and new owner), never the
   sites. ~60 lines across `AbiCloning` (stamp the token), `Expr`/`Functions` (emit alias), `EcoToLLVMClosures.cpp` (alias as a call target).
   Check JITLink/RuntimeDyld alias support before choosing alias over forwarder.
3. Key: with (1) only, a site's unit key must include the member's rep symbol (it is in the text already, so the digest covers it: the
   cost is misses, not wrong hits).

Tests: `compiler/tests/Compiler/MonoOpt/AbiCloningTest.elm` — build a graph with three instances of one member in nodes of SpecIds
2,5,7 whose owner symbols sort 7<2<5; assert the stamp names the owner of 7; permute the node array and assert identical stamps. E2E: the
`research/e1` probe (base vs edit2) with FE `_fast_evaluator` unchanged in `Lib_*`.

Invariant (amend NAME_001 or LSS_036's neighbour): "The representative a layout group stamps is the instance with the least (owner symbol,
in-owner closure ordinal); no stamp depends on SpecId order."

### 3.4 Sweep of other order-dependent choices

Pass order after mono (`C/Pipeline/Steps.elm`): representation passes → InlineSimplify (`:744`) → KnownCtorCase → `pruneAfterInline` (`:777`)
→ GlobalOptimize (wrapTopLevelCallables, Staging.regroup, LetGroup, **AbiCloning**, MemberArity, annotateCallStaging, Borrow;
`C/MonoOpt/GlobalOptimize.elm:201-230`) → Cse (HashOnly by default) → CafDedupe (off) → CafHoist (data-only, on) → Backend.
Sweep done by reading (a sub-agent read the listed directories; I re-checked the rows marked V*). None of rows 2–13 was triggered by running.

| # | Choice | Where | Order used | Default | Trigger | Blast radius | Order-free fix | Size |
|---|---|---|---|---|---|---|---|---|
| 1 | AbiCloning layout-group rep (E1) | `C/MonoOpt/AbiCloning.elm:310-327, 575-633` | first in SpecId order | on | new copy at a smaller SpecId, or any SpecId reorder of holders | every singleton site of the member (RUN: 2 HOF specs; self-compile up to 82 per lambda rep) | 3.3 (least owner symbol; member-named alias) | 25 / 60 |
| 2 | Kernel forwarder (E3) | `AbiCloning.elm:1807-1820` (`forwarderAt`), same pick in `postSettleKernel` `:3214-3236` | `List.minimum` SpecId | on | a new forwarder spec of the same kernel at the same layout discovered earlier | every PAP / local-variable site stamped through that kernel at that layout | least `symbolOf` of the candidates | ~10 |
| 3 | Unique-spec match (E4, PsAmbiguous) | `AbiCloning.elm:790-802, 1961, 2234, 3410-3450` | set count, order-free | on | a second spec of g at the same layout appears anywhere | all local-variable/PAP sites resolved to g | legitimate (count-based); key sites on g's spec-set digest | — |
| 4 | Group unanimity (E2) | `AbiCloning.elm:597-622` | set property | on | one instance with another capture layout/fingerprint | every site of the member | legitimate; key on the member's instance-set digest | — |
| 5 | `_closure_kind` fallback counter (N4, A4) | `AbiCloning.elm:3103-3116` (`kindIdFor`) | `nextKind` in first-stamp (SpecId) order for members without an `lssMemberHashes` entry | partly: un-interned holder-only members [I]; all members under the Subst engine or `names.stable` off | first-stamp order shifts | all `_closure_kind` values of hash-less members | hash of the member's holder token, probed against the hash set | ~15 |
| 6 | sret greatest fixpoint, 31-pass cap, then whole-program least-fixpoint fallback capped at 7 (E5) | `C/GenerateMlir/Backend.elm:749-760, 783-857` | Gauss-Seidel in SpecId order; caps | on (`Config.elm:817-820`) | an edit that makes the removal cascade need >31 passes in the new order | every `$sret` member program-wide (mode switch) | removal-only greatest fixpoint is order-free once complete: drop the caps (each pass removes ≥1, so ≤|table| passes) or use a worklist of callers of removed members | ~30 |
| 7 | psplit Jacobi cap 5 (E6) | `Backend.elm:1101-1111` | Jacobi (order-free) but capped | on | call chains longer than 5 | members on long chains | drop the cap / worklist | ~15 |
| 8 | CafHoist owner and ordinal (E7) | `C/MonoOpt/CafHoist.elm:348-455` (`hoistSymbols`) | owner = least-symbol referrer (order-free) but name `<owner>_hoist_<k>`, k = ordinal in the owner's first-reference order | on (data-only) | a new sharer with a smaller symbol, or a new hoist earlier in the owner | the hoist's slot `__eco_caf$`, all referrers, the k of the owner's other hoists | name by content: `hoist_<StableHash(zeroRegions body, type)>`; sharing is already keyed by that body (`:49-55`) | ~20 |
| 9 | CafHoist budget `maxHoists` 8192 (E8) | `CafHoist.elm:74-78, 889-898`; `Config.elm:811` | first come in SpecId order | on | only once the budget binds; [RUN] the self-compile has **254** hoists, so it does not bind there | everything after the binding point in SpecId order | per-owner budget, or none | tiny |
| 10 | CafDedupe canonical (E9) | `C/MonoOpt/CafDedupe.elm:196-210` | smallest SpecId | **off** (`dedupe = False`, `Config.elm:811`) | new equal CAF discovered earlier | all references to the class | least `symbolOf` | tiny |
| 11 | NullableMaybe first error (E10) | `C/MonoOpt/NullableMaybe.elm:154-210` | `LayoutMap` insertion (SpecId walk) | on | rare conflicts | every use of the type | sort candidates by stable type key | tiny |
| 12 | μ-tie smallest member id (E11) | `C/Monomorphize/Solver/Monomorphize.elm:4003-4012` | member-id mint order | on | recursive spirals | spec keys, hence symbols | compare by stable member key | small |
| 13 | Member-cycle tokens (N1) | `C/Monomorphize/Solver/MemberNames.elm:160-164, 232-264` | `Dict.foldl` in member-id order decides which cycle member is hashed in full and which is `^` | on; census `memberCycle` = 0 on the self-compile | a member cycle plus a renumbering edit | symbols of every spec whose type mentions a cycle member | SCC: hash sorted member keys of the cycle with in-cycle refs as `^`, combine | ~60 |
| 14 | Spec-symbol clash suffix (N2) | `C/IR/Mono/StableNames.elm:536-553`, `MemberNames.fullMemberString:476-500` | `(renderSpecKey, SpecId)`; render depth 8 then `#<member id>` | on; census `collisionGroups` = 0 | 52-bit hash collision with equal depth-8 renders | the clash group swaps names | use member tokens at the cutoff; crash on an exact tie | ~10 |
| 15 | Type-key probing (N3) | `C/GenerateMlir/Context.elm:820-836` | first registered (codegen = SpecId order) keeps the key | on with descriptors **off** only; census 0 | type-key collision | colliding types' ranks and every printer of them | descriptors on (crash, no probe) or assign in `(key, layout)` order | ~30 |
| 16 | `$hashed` template first-wins (N5) | `C/GenerateMlir/HashedSpine.elm:388-410, 467-491` | reverse node order, then DFS | on | adding/removing a hashed call site | `$hashed` workers; visible effect probably nil (region/callInfo look alike) [I] | build the template from the spec alone | ~10 |
| 17 | Converged-spec merge keeps the smallest SpecId body (N6) | `C/Monomorphize/Solver/Monomorphize.elm:206-300` (`mergeConvergedSpecs`) | smallest SpecId | on | demands whose set-differing types converge | the merged spec's body (inner closures' members, callees) [I] | keep the least content hash, or assert equal bodies | ~40 |
| 18 | Lambda SSA base continues the previous function's `nextVar` (A1); run-wide local-name counters `mono_inline_N`, `mono_cse_N`, `_h62ar…` (A2) | `C/GenerateMlir/Lambdas.elm:241-247`; `InlineSimplify.elm:2886`, `Cse.elm:476`, `InlineSimplify.elm:841` (arityRaise, off) | emission / run order | on | any earlier op | SSA/parameter names in text only (no bytecode, no object effect) | per-function reset / alpha-rename | 1 line / medium |

Checked order-free (sub-agent, V): `StableNames.assignSpecSymbols` (hash, sorted clash groups), `lambdaSymbols` (owner + ordinal, min on dup
uid), `cafSymbols`, `tailSymbol`/`lazySymbol`, `wrapTopLevelCallables`, MemberArity, InlineSimplify candidate set (Jacobi pre-pass, per-node
budget), Prune, TaggedUnions, EraseWrappers, KernelVisible, Backend `arity0BySpec`, kernel declarations (gc-leaf OR, crash on mismatch),
TypeTable (sorted), ConstThunks, HashedSpine `keep`, psplit candidate selection, `instanceFingerprint`, ListTemplate, KnownCtorCase, Cse
group picks, BytesFusion `varCounter`.

Priority: row 1 (shown, default, wide); rows 6 and 8 (default, cheap, order-free fix exists); row 2; rows 13–15 can be made hard failures
(their census counters are 0) as a cheap guard; row 17 needs an equal-body check before anything else.

---------------------------------------------------------------------------------------------------------------------------------------

## Item (a): why `__eco_init_globals` misses when a type is added (descriptors on)

[V] + [RUN-prev]. Its body does not change: the count is loaded, not written (`R/Passes/EcoToLLVMGlobals.cpp:651-658`), and `meas` B1 found
identical LL text. Its unit (unit 0, one member) declares `__eco_type_roots`, `__eco_type_root_count`, `eco_register_type_descs`. The global
declaration is made by `cloneWithoutRegions` and keeps the definition's type (`R/EcoSplit.cpp:648-652`), so the declaration prints
`!llvm.array<N x ptr>`, and N is the number of descriptors. The unit digest prints declarations (`J/EcoUnitDigest.cpp:110-127`), so one new
type changes N and misses unit 0. (Not dumped: there is no unit-module dump knob; this is the only input of unit 0 that differs. The root
count's declaration is `i32` with no value.) Also listed in unit 0: one `eco_gc_add_root` per rooted internal i64 global in module order
(`:610-617`, `:660-667`); adding such a global changes it legitimately.

Fix (pick one, both tiny):
- In `buildModuleFromRoles` role 3, when the declared global's type is an array, declare it as `[0 x elem]` (alignment unchanged; a
  declaration's size is not relied on). ~6 lines, `R/EcoSplit.cpp:648-652`. General: no declaration's type then carries a count.
- Or declare `__eco_type_roots` itself with an opaque type in the lowering. The first is better: it also covers any future array global.

With it, adding a type changes only the descriptor's slice and the roots/count definitions (data), no code unit.

## Item (b): front-end emission order

[V] Still SpecId order: `Array.toIndexedList nodes` in `streamMlirToWriter` and `streamMlirBytecode` (`C/GenerateMlir/Backend.elm:295-320,
380-405`), folded by `streamNodesList` (:332-351) through `generateNodeOps` (:197-208); lifted lambdas follow in reverse queue order, then main,
kernel declarations (a `Dict`, sorted), type ops (key order).

To emit in stable-symbol order: sort `nodesList` by `StableNames.symbolOf registry specId` in both entry points (~10 lines; 60k-element sort).
What carries across nodes in the context (`C/GenerateMlir/Context.elm:312-345`): `pendingLambdas` (trailer order follows node order: sort the
trailer by symbol too, ~5 lines), `typeRegistry` (dense `nextTypeId` handles that never reach output; with descriptors off, key probing on a
collision is first-come, expected 0), `kernelDecls` (sorted Dict), `nextVar` (A1, text only), `ecoSystemManagers` (Set), bytecode tables (B1:
first use order, so every later function's bytes shift anyway). Nothing semantic depends on the order [V for the fields above; I for the rest].

Does it matter? Only through backend consumers of module order: H1 numbering (demand order), H2 slices, C1 declaration order in unit digests,
AOT first-referrer placement of globals, `__eco_init_globals` root order, JIT stub/slot indices (not cached). [RUN] The E1 probe shows it is
not purely cosmetic today: the edit reassigned SpecIds so `UsersC_useC1` moved after `Lib_sumMap`/`Lib_applyAll`, and its unchanged unit
missed under one-function units. Fixing the backend consumers (1.3, 2.5) makes emission order irrelevant; sorting the emission is a cheap
belt-and-braces that also makes `.mlir` diffs readable.
